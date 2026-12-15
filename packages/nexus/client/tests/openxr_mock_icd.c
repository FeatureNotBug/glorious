/*
 * Nexus Real OpenXR 1.1 Headless Mock Runtime ICD (`openxr_mock_icd.c`)
 *
 * Implements the official Khronos OpenXR 1.1 Loader-Runtime negotiation ABI
 * (`xrNegotiateLoaderRuntimeInterface` + `xrGetInstanceProcAddr`) so the REAL
 * system `/usr/lib/libopenxr_loader.so.1` loads this shared library via
 * `XR_RUNTIME_JSON=<path>/openxr_mock_runtime.json`.
 *
 * Provides:
 *   - `XR_KHR_opengl_enable` (real OpenGL 2D RGBA8/SRGB8_ALPHA8 swapchain
 *     textures allocated & deleted on the active GL context)
 *   - Full session lifecycle state machine (`IDLE -> READY -> SYNCHRONIZED ->
 *     VISIBLE -> FOCUSED -> STOPPING -> EXITING`)
 *   - Realistic binocular stereo `XrView` poses with exact 64mm IPD and
 *     asymmetric left/right FoV
 *   - Scripted 6DoF left/right controller aim poses + analog trigger clicks
 *   - Structured JSON telemetry flushed to `NEXUS_OXR_LOG` for E2E assertions
 *
 * Build:
 *   cc -std=c11 -Wall -Wextra -Werror -shared -fPIC \
 *      packages/nexus/client/tests/openxr_mock_icd.c -lGL -o openxr_mock_icd.so
 */

#define XR_USE_GRAPHICS_API_OPENGL
#define XR_USE_PLATFORM_XLIB

#include <X11/Xlib.h>
#include <GL/gl.h>
#include <GL/glx.h>

#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>
#include <openxr/openxr_loader_negotiation.h>

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef GL_SRGB8_ALPHA8
#define GL_SRGB8_ALPHA8 0x8C43
#endif
#ifndef GL_RGBA8
#define GL_RGBA8 0x8058
#endif
#ifndef GL_RGBA16F
#define GL_RGBA16F 0x881A
#endif
#ifndef GL_CLAMP_TO_EDGE
#define GL_CLAMP_TO_EDGE 0x812F
#endif

#define MOCK_EXPORT __attribute__((visibility("default")))

#define MOCK_MAX_PATHS            128
#define MOCK_MAX_ACTIONS          32
#define MOCK_MAX_SPACES           32
#define MOCK_MAX_SWAPCHAINS       4
#define MOCK_SWAPCHAIN_IMAGES     3
#define MOCK_MAX_EVENTS           32
#define MOCK_MAX_TRANSITIONS      64

typedef struct MockPathEntry {
    XrPath id;
    char   str[XR_MAX_PATH_LENGTH];
} MockPathEntry;

typedef enum MockActionKind {
    MOCK_ACT_UNKNOWN = 0,
    MOCK_ACT_POSE,
    MOCK_ACT_TRIGGER,
    MOCK_ACT_GRIP,
    MOCK_ACT_THUMB_X,
    MOCK_ACT_THUMB_Y,
    MOCK_ACT_PRIMARY_BTN
} MockActionKind;

typedef struct MockAction {
    bool           used;
    XrAction       handle;
    XrActionSet    set_handle;
    XrActionType   type;
    MockActionKind kind;
    char           name[XR_MAX_ACTION_NAME_SIZE];
} MockAction;

typedef enum MockSpaceKind {
    MOCK_SPACE_LOCAL = 1,
    MOCK_SPACE_STAGE,
    MOCK_SPACE_VIEW,
    MOCK_SPACE_HAND_LEFT,
    MOCK_SPACE_HAND_RIGHT
} MockSpaceKind;

typedef struct MockSpace {
    bool          used;
    XrSpace       handle;
    MockSpaceKind kind;
    XrPosef       pose_in_space;
} MockSpace;

typedef struct MockSwapchain {
    bool     used;
    XrSwapchain handle;
    uint32_t eye_index;
    uint32_t width;
    uint32_t height;
    int64_t  format;
    uint32_t image_count;
    GLuint   gl_textures[MOCK_SWAPCHAIN_IMAGES];
    uint32_t next_image;
    bool     acquired;
    bool     waited;
} MockSwapchain;

typedef struct MockQueuedEvent {
    XrStructureType type;
    XrSessionState  state;
    XrTime          time;
} MockQueuedEvent;

typedef struct MockRuntimeState {
    bool     negotiated;
    uint32_t loader_runtime_version;
    uint16_t api_major;
    uint16_t api_minor;

    int      extensions_enumerated;
    bool     opengl_ext_enabled;

    XrInstance instance;
    XrSystemId system_id;
    XrSession  session;
    XrActionSet action_set;
    uint64_t next_handle;

    int      instance_created;
    int      instance_destroyed;
    int      system_queried;
    int      gl_reqs_queried;
    int      session_created;
    int      session_destroyed;
    int      session_begun;
    int      session_ended;
    int      exit_requested;

    bool     glx_display_valid;
    bool     glx_context_valid;
    bool     glx_fbconfig_valid;
    uint32_t glx_visualid;

    XrSessionState session_state;
    XrSessionState transitions[MOCK_MAX_TRANSITIONS];
    uint32_t       transition_count;

    MockQueuedEvent events[MOCK_MAX_EVENTS];
    uint32_t        event_head;
    uint32_t        event_tail;

    MockPathEntry paths[MOCK_MAX_PATHS];
    uint32_t      path_count;
    XrPath        path_hand_left;
    XrPath        path_hand_right;

    MockAction    actions[MOCK_MAX_ACTIONS];
    MockSpace     spaces[MOCK_MAX_SPACES];
    MockSwapchain swapchains[MOCK_MAX_SWAPCHAINS];

    int      swapchains_created;
    int      swapchains_destroyed;
    int      swapchain_textures_allocated;
    int      swapchain_textures_deleted;
    uint32_t swapchain_widths[2];
    uint32_t swapchain_heights[2];
    int64_t  swapchain_format;
    int      swapchain_acquires[2];
    int      swapchain_waits[2];
    int      swapchain_releases[2];

    int      frames_waited;
    int      frames_begun;
    int      frames_ended;
    int      stereo_frames_submitted;
    uint32_t last_layer_count;
    uint32_t last_view_count;
    float    last_ipd_m;
    float    last_left_eye_pos[3];
    float    last_right_eye_pos[3];
    float    last_left_fov[4];
    float    last_right_fov[4];

    int      action_sets_created;
    int      action_sets_destroyed;
    int      actions_created;
    int      actions_destroyed;
    int      interaction_profiles_suggested;
    int      action_sets_attached;
    int      action_spaces_created;
    int      spaces_destroyed;
    int      action_syncs;
    int      hand_space_locates[2];
    int      trigger_reads;
    float    max_trigger_seen;
    int      trigger_press_events;
    bool     prev_right_trigger_down;

    XrTime   clock_ns;
    int      gl_errors;
    int      xr_errors;
} MockRuntimeState;

static MockRuntimeState g_rt;

static uint64_t mock_alloc_handle(void) {
    if (g_rt.next_handle < 0x1000u) g_rt.next_handle = 0x1000u;
    return g_rt.next_handle++;
}

static const char *mock_state_name(XrSessionState s) {
    switch (s) {
        case XR_SESSION_STATE_UNKNOWN:      return "UNKNOWN";
        case XR_SESSION_STATE_IDLE:         return "IDLE";
        case XR_SESSION_STATE_READY:        return "READY";
        case XR_SESSION_STATE_SYNCHRONIZED: return "SYNCHRONIZED";
        case XR_SESSION_STATE_VISIBLE:      return "VISIBLE";
        case XR_SESSION_STATE_FOCUSED:      return "FOCUSED";
        case XR_SESSION_STATE_STOPPING:     return "STOPPING";
        case XR_SESSION_STATE_LOSS_PENDING: return "LOSS_PENDING";
        case XR_SESSION_STATE_EXITING:      return "EXITING";
        default:                            return "OTHER";
    }
}

static void mock_check_gl_errors(void) {
    GLenum err;
    while ((err = glGetError()) != GL_NO_ERROR) {
        g_rt.gl_errors++;
    }
}

static void mock_write_log(void) {
    const char *path = getenv("NEXUS_OXR_LOG");
    if (!path || !path[0]) return;
    char tmp_path[1024];
    snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", path);
    FILE *f = fopen(tmp_path, "w");
    if (!f) return;

    fprintf(f, "{\n");
    fprintf(f, "  \"negotiated\": %s,\n", g_rt.negotiated ? "true" : "false");
    fprintf(f, "  \"loader_runtime_version\": %u,\n", g_rt.loader_runtime_version);
    fprintf(f, "  \"api_version_major\": %u,\n", (unsigned)g_rt.api_major);
    fprintf(f, "  \"api_version_minor\": %u,\n", (unsigned)g_rt.api_minor);
    fprintf(f, "  \"extensions_enumerated\": %d,\n", g_rt.extensions_enumerated);
    fprintf(f, "  \"opengl_ext_enabled\": %s,\n", g_rt.opengl_ext_enabled ? "true" : "false");
    fprintf(f, "  \"instance_created\": %d,\n", g_rt.instance_created);
    fprintf(f, "  \"instance_destroyed\": %d,\n", g_rt.instance_destroyed);
    fprintf(f, "  \"system_queried\": %d,\n", g_rt.system_queried);
    fprintf(f, "  \"gl_reqs_queried\": %d,\n", g_rt.gl_reqs_queried);
    fprintf(f, "  \"session_created\": %d,\n", g_rt.session_created);
    fprintf(f, "  \"session_destroyed\": %d,\n", g_rt.session_destroyed);
    fprintf(f, "  \"session_begun\": %d,\n", g_rt.session_begun);
    fprintf(f, "  \"session_ended\": %d,\n", g_rt.session_ended);
    fprintf(f, "  \"exit_requested\": %d,\n", g_rt.exit_requested);
    fprintf(f, "  \"glx_display_valid\": %s,\n", g_rt.glx_display_valid ? "true" : "false");
    fprintf(f, "  \"glx_context_valid\": %s,\n", g_rt.glx_context_valid ? "true" : "false");
    fprintf(f, "  \"glx_fbconfig_valid\": %s,\n", g_rt.glx_fbconfig_valid ? "true" : "false");
    fprintf(f, "  \"glx_visualid\": %u,\n", g_rt.glx_visualid);
    fprintf(f, "  \"session_state\": \"%s\",\n", mock_state_name(g_rt.session_state));
    fprintf(f, "  \"state_transitions\": [");
    for (uint32_t i = 0; i < g_rt.transition_count; ++i) {
        fprintf(f, "%s\"%s\"", i > 0 ? "," : "", mock_state_name(g_rt.transitions[i]));
    }
    fprintf(f, "],\n");
    fprintf(f, "  \"swapchains_created\": %d,\n", g_rt.swapchains_created);
    fprintf(f, "  \"swapchains_destroyed\": %d,\n", g_rt.swapchains_destroyed);
    fprintf(f, "  \"swapchain_textures_allocated\": %d,\n", g_rt.swapchain_textures_allocated);
    fprintf(f, "  \"swapchain_textures_deleted\": %d,\n", g_rt.swapchain_textures_deleted);
    fprintf(f, "  \"swapchain_widths\": [%u, %u],\n", g_rt.swapchain_widths[0], g_rt.swapchain_widths[1]);
    fprintf(f, "  \"swapchain_heights\": [%u, %u],\n", g_rt.swapchain_heights[0], g_rt.swapchain_heights[1]);
    fprintf(f, "  \"swapchain_format\": %lld,\n", (long long)g_rt.swapchain_format);
    fprintf(f, "  \"swapchain_acquires\": [%d, %d],\n", g_rt.swapchain_acquires[0], g_rt.swapchain_acquires[1]);
    fprintf(f, "  \"swapchain_waits\": [%d, %d],\n", g_rt.swapchain_waits[0], g_rt.swapchain_waits[1]);
    fprintf(f, "  \"swapchain_releases\": [%d, %d],\n", g_rt.swapchain_releases[0], g_rt.swapchain_releases[1]);
    fprintf(f, "  \"frames_waited\": %d,\n", g_rt.frames_waited);
    fprintf(f, "  \"frames_begun\": %d,\n", g_rt.frames_begun);
    fprintf(f, "  \"frames_ended\": %d,\n", g_rt.frames_ended);
    fprintf(f, "  \"stereo_frames_submitted\": %d,\n", g_rt.stereo_frames_submitted);
    fprintf(f, "  \"last_layer_count\": %u,\n", g_rt.last_layer_count);
    fprintf(f, "  \"last_view_count\": %u,\n", g_rt.last_view_count);
    fprintf(f, "  \"last_ipd_m\": %.6f,\n", (double)g_rt.last_ipd_m);
    fprintf(f, "  \"last_left_eye_pos\": [%.5f, %.5f, %.5f],\n",
            (double)g_rt.last_left_eye_pos[0], (double)g_rt.last_left_eye_pos[1], (double)g_rt.last_left_eye_pos[2]);
    fprintf(f, "  \"last_right_eye_pos\": [%.5f, %.5f, %.5f],\n",
            (double)g_rt.last_right_eye_pos[0], (double)g_rt.last_right_eye_pos[1], (double)g_rt.last_right_eye_pos[2]);
    fprintf(f, "  \"last_left_fov\": [%.5f, %.5f, %.5f, %.5f],\n",
            (double)g_rt.last_left_fov[0], (double)g_rt.last_left_fov[1],
            (double)g_rt.last_left_fov[2], (double)g_rt.last_left_fov[3]);
    fprintf(f, "  \"last_right_fov\": [%.5f, %.5f, %.5f, %.5f],\n",
            (double)g_rt.last_right_fov[0], (double)g_rt.last_right_fov[1],
            (double)g_rt.last_right_fov[2], (double)g_rt.last_right_fov[3]);
    fprintf(f, "  \"action_sets_created\": %d,\n", g_rt.action_sets_created);
    fprintf(f, "  \"action_sets_destroyed\": %d,\n", g_rt.action_sets_destroyed);
    fprintf(f, "  \"actions_created\": %d,\n", g_rt.actions_created);
    fprintf(f, "  \"actions_destroyed\": %d,\n", g_rt.actions_destroyed);
    fprintf(f, "  \"interaction_profiles_suggested\": %d,\n", g_rt.interaction_profiles_suggested);
    fprintf(f, "  \"action_sets_attached\": %d,\n", g_rt.action_sets_attached);
    fprintf(f, "  \"action_spaces_created\": %d,\n", g_rt.action_spaces_created);
    fprintf(f, "  \"spaces_destroyed\": %d,\n", g_rt.spaces_destroyed);
    fprintf(f, "  \"action_syncs\": %d,\n", g_rt.action_syncs);
    fprintf(f, "  \"hand_space_locates\": [%d, %d],\n", g_rt.hand_space_locates[0], g_rt.hand_space_locates[1]);
    fprintf(f, "  \"trigger_reads\": %d,\n", g_rt.trigger_reads);
    fprintf(f, "  \"max_trigger_seen\": %.4f,\n", (double)g_rt.max_trigger_seen);
    fprintf(f, "  \"trigger_press_events\": %d,\n", g_rt.trigger_press_events);
    fprintf(f, "  \"gl_errors\": %d,\n", g_rt.gl_errors);
    fprintf(f, "  \"xr_errors\": %d\n", g_rt.xr_errors);
    fprintf(f, "}\n");

    fflush(f);
    fclose(f);
    (void)rename(tmp_path, path);
}

static void mock_queue_state_event(XrSessionState next_state) {
    uint32_t next_tail = (g_rt.event_tail + 1u) % MOCK_MAX_EVENTS;
    if (next_tail == g_rt.event_head) return;
    g_rt.clock_ns += 1000000LL;
    g_rt.events[g_rt.event_tail].type = XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED;
    g_rt.events[g_rt.event_tail].state = next_state;
    g_rt.events[g_rt.event_tail].time = g_rt.clock_ns;
    g_rt.event_tail = next_tail;
}

static void mock_queue_profile_event(void) {
    uint32_t next_tail = (g_rt.event_tail + 1u) % MOCK_MAX_EVENTS;
    if (next_tail == g_rt.event_head) return;
    g_rt.events[g_rt.event_tail].type = XR_TYPE_EVENT_DATA_INTERACTION_PROFILE_CHANGED;
    g_rt.events[g_rt.event_tail].state = g_rt.session_state;
    g_rt.events[g_rt.event_tail].time = g_rt.clock_ns;
    g_rt.event_tail = next_tail;
}

static MockSwapchain *mock_find_swapchain(XrSwapchain sc) {
    for (int i = 0; i < MOCK_MAX_SWAPCHAINS; ++i) {
        if (g_rt.swapchains[i].used && g_rt.swapchains[i].handle == sc) {
            return &g_rt.swapchains[i];
        }
    }
    return NULL;
}

static MockSpace *mock_find_space(XrSpace sp) {
    for (int i = 0; i < MOCK_MAX_SPACES; ++i) {
        if (g_rt.spaces[i].used && g_rt.spaces[i].handle == sp) {
            return &g_rt.spaces[i];
        }
    }
    return NULL;
}

static MockAction *mock_find_action(XrAction act) {
    for (int i = 0; i < MOCK_MAX_ACTIONS; ++i) {
        if (g_rt.actions[i].used && g_rt.actions[i].handle == act) {
            return &g_rt.actions[i];
        }
    }
    return NULL;
}

static uint32_t mock_env_u32(const char *name, uint32_t def_val) {
    const char *v = getenv(name);
    if (!v || !v[0]) return def_val;
    int parsed = atoi(v);
    if (parsed < 64 || parsed > 2048) return def_val;
    return (uint32_t)parsed;
}

/* =========================================================================
 * OpenXR 1.1 Runtime Entry Points
 * ========================================================================= */

static XrResult XRAPI_CALL mock_xrEnumerateApiLayerProperties(
    uint32_t propertyCapacityInput,
    uint32_t *propertyCountOutput,
    XrApiLayerProperties *properties
) {
    (void)propertyCapacityInput;
    (void)properties;
    if (!propertyCountOutput) return XR_ERROR_VALIDATION_FAILURE;
    *propertyCountOutput = 0;
    return XR_SUCCESS;
}

static XrResult XRAPI_CALL mock_xrEnumerateInstanceExtensionProperties(
    const char *layerName,
    uint32_t propertyCapacityInput,
    uint32_t *propertyCountOutput,
    XrExtensionProperties *properties
) {
    (void)layerName;
    if (!propertyCountOutput) return XR_ERROR_VALIDATION_FAILURE;
    g_rt.extensions_enumerated++;
    *propertyCountOutput = 1;
    if (propertyCapacityInput == 0) {
        mock_write_log();
        return XR_SUCCESS;
    }
    if (!properties) return XR_ERROR_VALIDATION_FAILURE;
    memset(&properties[0], 0, sizeof(properties[0]));
    properties[0].type = XR_TYPE_EXTENSION_PROPERTIES;
    snprintf(properties[0].extensionName, XR_MAX_EXTENSION_NAME_SIZE, "%s",
             XR_KHR_OPENGL_ENABLE_EXTENSION_NAME);
    properties[0].extensionVersion = XR_KHR_opengl_enable_SPEC_VERSION;
    mock_write_log();
    return XR_SUCCESS;
}

static XrResult XRAPI_CALL mock_xrCreateInstance(
    const XrInstanceCreateInfo *createInfo,
    XrInstance *instance
) {
    if (!createInfo || !instance || createInfo->type != XR_TYPE_INSTANCE_CREATE_INFO) {
        g_rt.xr_errors++;
        return XR_ERROR_VALIDATION_FAILURE;
    }
    bool gl_ext = false;
    for (uint32_t i = 0; i < createInfo->enabledExtensionCount; ++i) {
        if (createInfo->enabledExtensionNames && createInfo->enabledExtensionNames[i]) {
            if (strcmp(createInfo->enabledExtensionNames[i], XR_KHR_OPENGL_ENABLE_EXTENSION_NAME) == 0) {
                gl_ext = true;
            } else {
                g_rt.xr_errors++;
                return XR_ERROR_EXTENSION_NOT_PRESENT;
            }
        }
    }
    g_rt.api_major = XR_VERSION_MAJOR(createInfo->applicationInfo.apiVersion);
    g_rt.api_minor = XR_VERSION_MINOR(createInfo->applicationInfo.apiVersion);
    g_rt.opengl_ext_enabled = gl_ext;
    g_rt.instance = (XrInstance)(uintptr_t)mock_alloc_handle();
    g_rt.system_id = (XrSystemId)1;
    g_rt.clock_ns = 1000000000LL;
    g_rt.instance_created++;
    *instance = g_rt.instance;
    mock_write_log();
    return XR_SUCCESS;
}

static XrResult XRAPI_CALL mock_xrDestroyInstance(XrInstance instance) {
    if (instance == XR_NULL_HANDLE || instance != g_rt.instance) {
        g_rt.xr_errors++;
        return XR_ERROR_HANDLE_INVALID;
    }
    g_rt.instance = XR_NULL_HANDLE;
    g_rt.instance_destroyed++;
    mock_write_log();
    return XR_SUCCESS;
}

static XrResult XRAPI_CALL mock_xrGetInstanceProperties(
    XrInstance instance,
    XrInstanceProperties *instanceProperties
) {
    if (instance != g_rt.instance || !instanceProperties) return XR_ERROR_HANDLE_INVALID;
    instanceProperties->type = XR_TYPE_INSTANCE_PROPERTIES;
    instanceProperties->next = NULL;
    instanceProperties->runtimeVersion = XR_MAKE_VERSION(1, 1, 0);
    snprintf(instanceProperties->runtimeName, XR_MAX_RUNTIME_NAME_SIZE, "Nexus Headless Mock OpenXR 1.1 ICD");
    return XR_SUCCESS;
}

static XrResult XRAPI_CALL mock_xrGetSystem(
    XrInstance instance,
    const XrSystemGetInfo *getInfo,
    XrSystemId *systemId
) {
    if (instance != g_rt.instance || !getInfo || !systemId) {
        g_rt.xr_errors++;
        return XR_ERROR_VALIDATION_FAILURE;
    }
    if (getInfo->formFactor != XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY) {
        return XR_ERROR_FORM_FACTOR_UNSUPPORTED;
    }
    g_rt.system_queried++;
    *systemId = g_rt.system_id;
    mock_write_log();
    return XR_SUCCESS;
}

static XrResult XRAPI_CALL mock_xrGetSystemProperties(
    XrInstance instance,
    XrSystemId systemId,
    XrSystemProperties *properties
) {
    if (instance != g_rt.instance || systemId != g_rt.system_id || !properties) {
        return XR_ERROR_VALIDATION_FAILURE;
    }
    properties->type = XR_TYPE_SYSTEM_PROPERTIES;
    properties->systemId = systemId;
    properties->vendorId = 0x4E58;
    snprintf(properties->systemName, XR_MAX_SYSTEM_NAME_SIZE, "Nexus Virtual Stereo HMD (64mm IPD)");
    properties->graphicsProperties.maxSwapchainImageWidth = 2048;
    properties->graphicsProperties.maxSwapchainImageHeight = 2048;
    properties->graphicsProperties.maxLayerCount = 16;
    properties->trackingProperties.orientationTracking = XR_TRUE;
    properties->trackingProperties.positionTracking = XR_TRUE;
    return XR_SUCCESS;
}

static XrResult XRAPI_CALL mock_xrGetOpenGLGraphicsRequirementsKHR(
    XrInstance instance,
    XrSystemId systemId,
    XrGraphicsRequirementsOpenGLKHR *graphicsRequirements
) {
    if (instance != g_rt.instance || systemId != g_rt.system_id || !graphicsRequirements) {
        g_rt.xr_errors++;
        return XR_ERROR_VALIDATION_FAILURE;
    }
    graphicsRequirements->type = XR_TYPE_GRAPHICS_REQUIREMENTS_OPENGL_KHR;
    graphicsRequirements->minApiVersionSupported = XR_MAKE_VERSION(3, 3, 0);
    graphicsRequirements->maxApiVersionSupported = XR_MAKE_VERSION(4, 6, 0);
    g_rt.gl_reqs_queried++;
    mock_write_log();
    return XR_SUCCESS;
}

static XrResult XRAPI_CALL mock_xrEnumerateViewConfigurations(
    XrInstance instance,
    XrSystemId systemId,
    uint32_t viewConfigurationTypeCapacityInput,
    uint32_t *viewConfigurationTypeCountOutput,
    XrViewConfigurationType *viewConfigurationTypes
) {
    if (instance != g_rt.instance || systemId != g_rt.system_id || !viewConfigurationTypeCountOutput) {
        return XR_ERROR_VALIDATION_FAILURE;
    }
    *viewConfigurationTypeCountOutput = 1;
    if (viewConfigurationTypeCapacityInput > 0 && viewConfigurationTypes) {
        viewConfigurationTypes[0] = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
    }
    return XR_SUCCESS;
}

static XrResult XRAPI_CALL mock_xrGetViewConfigurationProperties(
    XrInstance instance,
    XrSystemId systemId,
    XrViewConfigurationType viewConfigurationType,
    XrViewConfigurationProperties *configurationProperties
) {
    if (instance != g_rt.instance || systemId != g_rt.system_id || !configurationProperties) {
        return XR_ERROR_VALIDATION_FAILURE;
    }
    configurationProperties->type = XR_TYPE_VIEW_CONFIGURATION_PROPERTIES;
    configurationProperties->viewConfigurationType = viewConfigurationType;
    configurationProperties->fovMutable = XR_FALSE;
    return XR_SUCCESS;
}

static XrResult XRAPI_CALL mock_xrEnumerateViewConfigurationViews(
    XrInstance instance,
    XrSystemId systemId,
    XrViewConfigurationType viewConfigurationType,
    uint32_t viewCapacityInput,
    uint32_t *viewCountOutput,
    XrViewConfigurationView *views
) {
    if (instance != g_rt.instance || systemId != g_rt.system_id || !viewCountOutput) {
        g_rt.xr_errors++;
        return XR_ERROR_VALIDATION_FAILURE;
    }
    if (viewConfigurationType != XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO) {
        return XR_ERROR_VIEW_CONFIGURATION_TYPE_UNSUPPORTED;
    }
    *viewCountOutput = 2;
    if (viewCapacityInput == 0) return XR_SUCCESS;
    if (viewCapacityInput < 2 || !views) return XR_ERROR_SIZE_INSUFFICIENT;

    uint32_t eye_w = mock_env_u32("NEXUS_OXR_EYE_W", 512u);
    uint32_t eye_h = mock_env_u32("NEXUS_OXR_EYE_H", 512u);
    for (uint32_t i = 0; i < 2; ++i) {
        views[i].type = XR_TYPE_VIEW_CONFIGURATION_VIEW;
        views[i].recommendedImageRectWidth = eye_w;
        views[i].maxImageRectWidth = 2048;
        views[i].recommendedImageRectHeight = eye_h;
        views[i].maxImageRectHeight = 2048;
        views[i].recommendedSwapchainSampleCount = 1;
        views[i].maxSwapchainSampleCount = 4;
    }
    return XR_SUCCESS;
}

static XrResult XRAPI_CALL mock_xrEnumerateEnvironmentBlendModes(
    XrInstance instance,
    XrSystemId systemId,
    XrViewConfigurationType viewConfigurationType,
    uint32_t environmentBlendModeCapacityInput,
    uint32_t *environmentBlendModeCountOutput,
    XrEnvironmentBlendMode *environmentBlendModes
) {
    (void)viewConfigurationType;
    if (instance != g_rt.instance || systemId != g_rt.system_id || !environmentBlendModeCountOutput) {
        return XR_ERROR_VALIDATION_FAILURE;
    }
    *environmentBlendModeCountOutput = 1;
    if (environmentBlendModeCapacityInput > 0 && environmentBlendModes) {
        environmentBlendModes[0] = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
    }
    return XR_SUCCESS;
}

static XrResult XRAPI_CALL mock_xrCreateSession(
    XrInstance instance,
    const XrSessionCreateInfo *createInfo,
    XrSession *session
) {
    if (instance != g_rt.instance || !createInfo || !session ||
        createInfo->systemId != g_rt.system_id) {
        g_rt.xr_errors++;
        return XR_ERROR_VALIDATION_FAILURE;
    }
    if (g_rt.gl_reqs_queried == 0) {
        g_rt.xr_errors++;
        return XR_ERROR_GRAPHICS_REQUIREMENTS_CALL_MISSING;
    }
    /* Inspect XR_KHR_opengl_enable graphics binding in next chain. */
    const XrBaseInStructure *hdr = (const XrBaseInStructure *)createInfo->next;
    bool found_binding = false;
    while (hdr) {
        if (hdr->type == XR_TYPE_GRAPHICS_BINDING_OPENGL_XLIB_KHR) {
            const XrGraphicsBindingOpenGLXlibKHR *gb = (const XrGraphicsBindingOpenGLXlibKHR *)hdr;
            g_rt.glx_display_valid = (gb->xDisplay != NULL);
            g_rt.glx_context_valid = (gb->glxContext != NULL);
            g_rt.glx_fbconfig_valid = (gb->glxFBConfig != NULL);
            g_rt.glx_visualid = gb->visualid;
            found_binding = (gb->xDisplay != NULL && gb->glxContext != NULL);
            break;
        }
        hdr = hdr->next;
    }
    if (!found_binding) {
        g_rt.xr_errors++;
        return XR_ERROR_GRAPHICS_DEVICE_INVALID;
    }

    g_rt.session = (XrSession)(uintptr_t)mock_alloc_handle();
    g_rt.session_created++;
    g_rt.session_state = XR_SESSION_STATE_UNKNOWN;
    g_rt.event_head = 0;
    g_rt.event_tail = 0;
    mock_queue_state_event(XR_SESSION_STATE_IDLE);
    mock_queue_state_event(XR_SESSION_STATE_READY);

    *session = g_rt.session;
    mock_write_log();
    return XR_SUCCESS;
}

static XrResult XRAPI_CALL mock_xrDestroySession(XrSession session) {
    if (session == XR_NULL_HANDLE || session != g_rt.session) {
        g_rt.xr_errors++;
        return XR_ERROR_HANDLE_INVALID;
    }
    g_rt.session = XR_NULL_HANDLE;
    g_rt.session_destroyed++;
    mock_write_log();
    return XR_SUCCESS;
}

static XrResult XRAPI_CALL mock_xrEnumerateReferenceSpaces(
    XrSession session,
    uint32_t spaceCapacityInput,
    uint32_t *spaceCountOutput,
    XrReferenceSpaceType *spaces
) {
    if (session != g_rt.session || !spaceCountOutput) return XR_ERROR_VALIDATION_FAILURE;
    *spaceCountOutput = 3;
    if (spaceCapacityInput == 0) return XR_SUCCESS;
    if (spaceCapacityInput < 3 || !spaces) return XR_ERROR_SIZE_INSUFFICIENT;
    spaces[0] = XR_REFERENCE_SPACE_TYPE_VIEW;
    spaces[1] = XR_REFERENCE_SPACE_TYPE_LOCAL;
    spaces[2] = XR_REFERENCE_SPACE_TYPE_STAGE;
    return XR_SUCCESS;
}

static XrResult XRAPI_CALL mock_xrCreateReferenceSpace(
    XrSession session,
    const XrReferenceSpaceCreateInfo *createInfo,
    XrSpace *space
) {
    if (session != g_rt.session || !createInfo || !space) {
        g_rt.xr_errors++;
        return XR_ERROR_VALIDATION_FAILURE;
    }
    for (int i = 0; i < MOCK_MAX_SPACES; ++i) {
        if (!g_rt.spaces[i].used) {
            g_rt.spaces[i].used = true;
            g_rt.spaces[i].handle = (XrSpace)(uintptr_t)mock_alloc_handle();
            if (createInfo->referenceSpaceType == XR_REFERENCE_SPACE_TYPE_STAGE) {
                g_rt.spaces[i].kind = MOCK_SPACE_STAGE;
            } else if (createInfo->referenceSpaceType == XR_REFERENCE_SPACE_TYPE_VIEW) {
                g_rt.spaces[i].kind = MOCK_SPACE_VIEW;
            } else {
                g_rt.spaces[i].kind = MOCK_SPACE_LOCAL;
            }
            g_rt.spaces[i].pose_in_space = createInfo->poseInReferenceSpace;
            *space = g_rt.spaces[i].handle;
            return XR_SUCCESS;
        }
    }
    return XR_ERROR_LIMIT_REACHED;
}

static XrResult XRAPI_CALL mock_xrDestroySpace(XrSpace space) {
    MockSpace *sp = mock_find_space(space);
    if (!sp) {
        g_rt.xr_errors++;
        return XR_ERROR_HANDLE_INVALID;
    }
    sp->used = false;
    g_rt.spaces_destroyed++;
    mock_write_log();
    return XR_SUCCESS;
}

static XrResult XRAPI_CALL mock_xrEnumerateSwapchainFormats(
    XrSession session,
    uint32_t formatCapacityInput,
    uint32_t *formatCountOutput,
    int64_t *formats
) {
    if (session != g_rt.session || !formatCountOutput) {
        g_rt.xr_errors++;
        return XR_ERROR_VALIDATION_FAILURE;
    }
    static const int64_t k_formats[3] = {
        GL_SRGB8_ALPHA8,
        GL_RGBA8,
        GL_RGBA16F
    };
    *formatCountOutput = 3;
    if (formatCapacityInput == 0) return XR_SUCCESS;
    uint32_t n = formatCapacityInput < 3u ? formatCapacityInput : 3u;
    if (!formats) return XR_ERROR_VALIDATION_FAILURE;
    for (uint32_t i = 0; i < n; ++i) {
        formats[i] = k_formats[i];
    }
    return XR_SUCCESS;
}

static XrResult XRAPI_CALL mock_xrCreateSwapchain(
    XrSession session,
    const XrSwapchainCreateInfo *createInfo,
    XrSwapchain *swapchain
) {
    if (session != g_rt.session || !createInfo || !swapchain ||
        createInfo->width == 0 || createInfo->height == 0) {
        g_rt.xr_errors++;
        return XR_ERROR_VALIDATION_FAILURE;
    }
    GLint internal_fmt = GL_RGBA8;
    if (createInfo->format == GL_SRGB8_ALPHA8) internal_fmt = GL_SRGB8_ALPHA8;
    else if (createInfo->format == GL_RGBA8) internal_fmt = GL_RGBA8;
    else if (createInfo->format == GL_RGBA16F) internal_fmt = GL_RGBA16F;
    else {
        g_rt.xr_errors++;
        return XR_ERROR_SWAPCHAIN_FORMAT_UNSUPPORTED;
    }

    uint32_t active_sc = 0;
    for (int i = 0; i < MOCK_MAX_SWAPCHAINS; ++i) {
        if (g_rt.swapchains[i].used) active_sc++;
    }
    for (int i = 0; i < MOCK_MAX_SWAPCHAINS; ++i) {
        if (!g_rt.swapchains[i].used) {
            MockSwapchain *sw = &g_rt.swapchains[i];
            memset(sw, 0, sizeof(*sw));
            sw->used = true;
            sw->handle = (XrSwapchain)(uintptr_t)mock_alloc_handle();
            sw->eye_index = (active_sc < 2u) ? active_sc : 1u;
            sw->width = createInfo->width;
            sw->height = createInfo->height;
            sw->format = createInfo->format;
            sw->image_count = MOCK_SWAPCHAIN_IMAGES;

            /* Allocate real OpenGL 2D textures on the active GL context without clobbering state. */
            GLint prev_tex = 0;
            glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev_tex);
            glGenTextures(MOCK_SWAPCHAIN_IMAGES, sw->gl_textures);
            for (uint32_t k = 0; k < MOCK_SWAPCHAIN_IMAGES; ++k) {
                glBindTexture(GL_TEXTURE_2D, sw->gl_textures[k]);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
                glTexImage2D(GL_TEXTURE_2D, 0, internal_fmt,
                             (GLsizei)sw->width, (GLsizei)sw->height,
                             0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
            }
            glBindTexture(GL_TEXTURE_2D, (GLuint)prev_tex);
            mock_check_gl_errors();

            if (sw->eye_index < 2u) {
                g_rt.swapchain_widths[sw->eye_index] = sw->width;
                g_rt.swapchain_heights[sw->eye_index] = sw->height;
            }
            g_rt.swapchain_format = sw->format;
            g_rt.swapchains_created++;
            g_rt.swapchain_textures_allocated += MOCK_SWAPCHAIN_IMAGES;

            *swapchain = sw->handle;
            mock_write_log();
            return XR_SUCCESS;
        }
    }
    return XR_ERROR_LIMIT_REACHED;
}

static XrResult XRAPI_CALL mock_xrDestroySwapchain(XrSwapchain swapchain) {
    MockSwapchain *sw = mock_find_swapchain(swapchain);
    if (!sw) {
        g_rt.xr_errors++;
        return XR_ERROR_HANDLE_INVALID;
    }
    if (sw->image_count > 0) {
        glDeleteTextures((GLsizei)sw->image_count, sw->gl_textures);
        mock_check_gl_errors();
        g_rt.swapchain_textures_deleted += (int)sw->image_count;
    }
    sw->used = false;
    g_rt.swapchains_destroyed++;
    mock_write_log();
    return XR_SUCCESS;
}

static XrResult XRAPI_CALL mock_xrEnumerateSwapchainImages(
    XrSwapchain swapchain,
    uint32_t imageCapacityInput,
    uint32_t *imageCountOutput,
    XrSwapchainImageBaseHeader *images
) {
    MockSwapchain *sw = mock_find_swapchain(swapchain);
    if (!sw || !imageCountOutput) {
        g_rt.xr_errors++;
        return XR_ERROR_HANDLE_INVALID;
    }
    *imageCountOutput = sw->image_count;
    if (imageCapacityInput == 0) return XR_SUCCESS;
    if (imageCapacityInput < sw->image_count || !images) return XR_ERROR_SIZE_INSUFFICIENT;

    XrSwapchainImageOpenGLKHR *gl_imgs = (XrSwapchainImageOpenGLKHR *)images;
    for (uint32_t i = 0; i < sw->image_count; ++i) {
        gl_imgs[i].type = XR_TYPE_SWAPCHAIN_IMAGE_OPENGL_KHR;
        gl_imgs[i].next = NULL;
        gl_imgs[i].image = sw->gl_textures[i];
    }
    return XR_SUCCESS;
}

static XrResult XRAPI_CALL mock_xrAcquireSwapchainImage(
    XrSwapchain swapchain,
    const XrSwapchainImageAcquireInfo *acquireInfo,
    uint32_t *index
) {
    (void)acquireInfo;
    MockSwapchain *sw = mock_find_swapchain(swapchain);
    if (!sw || !index) {
        g_rt.xr_errors++;
        return XR_ERROR_HANDLE_INVALID;
    }
    if (sw->acquired) {
        g_rt.xr_errors++;
        return XR_ERROR_CALL_ORDER_INVALID;
    }
    *index = sw->next_image % sw->image_count;
    sw->next_image = (sw->next_image + 1u) % sw->image_count;
    sw->acquired = true;
    sw->waited = false;
    if (sw->eye_index < 2u) g_rt.swapchain_acquires[sw->eye_index]++;
    return XR_SUCCESS;
}

static XrResult XRAPI_CALL mock_xrWaitSwapchainImage(
    XrSwapchain swapchain,
    const XrSwapchainImageWaitInfo *waitInfo
) {
    (void)waitInfo;
    MockSwapchain *sw = mock_find_swapchain(swapchain);
    if (!sw || !sw->acquired) {
        g_rt.xr_errors++;
        return XR_ERROR_CALL_ORDER_INVALID;
    }
    sw->waited = true;
    if (sw->eye_index < 2u) g_rt.swapchain_waits[sw->eye_index]++;
    return XR_SUCCESS;
}

static XrResult XRAPI_CALL mock_xrReleaseSwapchainImage(
    XrSwapchain swapchain,
    const XrSwapchainImageReleaseInfo *releaseInfo
) {
    (void)releaseInfo;
    MockSwapchain *sw = mock_find_swapchain(swapchain);
    if (!sw || !sw->acquired) {
        g_rt.xr_errors++;
        return XR_ERROR_CALL_ORDER_INVALID;
    }
    sw->acquired = false;
    sw->waited = false;
    if (sw->eye_index < 2u) g_rt.swapchain_releases[sw->eye_index]++;
    return XR_SUCCESS;
}

static XrResult XRAPI_CALL mock_xrPollEvent(
    XrInstance instance,
    XrEventDataBuffer *eventData
) {
    if (instance != g_rt.instance || !eventData) {
        g_rt.xr_errors++;
        return XR_ERROR_VALIDATION_FAILURE;
    }
    if (g_rt.event_head == g_rt.event_tail) {
        return XR_EVENT_UNAVAILABLE;
    }
    MockQueuedEvent q = g_rt.events[g_rt.event_head];
    g_rt.event_head = (g_rt.event_head + 1u) % MOCK_MAX_EVENTS;

    if (q.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) {
        XrEventDataSessionStateChanged *sc = (XrEventDataSessionStateChanged *)eventData;
        memset(sc, 0, sizeof(*sc));
        sc->type = XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED;
        sc->session = g_rt.session;
        sc->state = q.state;
        sc->time = q.time;
        g_rt.session_state = q.state;
        if (g_rt.transition_count < MOCK_MAX_TRANSITIONS) {
            g_rt.transitions[g_rt.transition_count++] = q.state;
        }
        mock_write_log();
        return XR_SUCCESS;
    }
    if (q.type == XR_TYPE_EVENT_DATA_INTERACTION_PROFILE_CHANGED) {
        XrEventDataInteractionProfileChanged *ip = (XrEventDataInteractionProfileChanged *)eventData;
        memset(ip, 0, sizeof(*ip));
        ip->type = XR_TYPE_EVENT_DATA_INTERACTION_PROFILE_CHANGED;
        ip->session = g_rt.session;
        return XR_SUCCESS;
    }
    return XR_EVENT_UNAVAILABLE;
}

static XrResult XRAPI_CALL mock_xrBeginSession(
    XrSession session,
    const XrSessionBeginInfo *beginInfo
) {
    if (session != g_rt.session || !beginInfo ||
        beginInfo->primaryViewConfigurationType != XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO) {
        g_rt.xr_errors++;
        return XR_ERROR_VALIDATION_FAILURE;
    }
    g_rt.session_begun++;
    mock_queue_state_event(XR_SESSION_STATE_SYNCHRONIZED);
    mock_queue_state_event(XR_SESSION_STATE_VISIBLE);
    mock_queue_state_event(XR_SESSION_STATE_FOCUSED);
    mock_queue_profile_event();
    mock_write_log();
    return XR_SUCCESS;
}

static XrResult XRAPI_CALL mock_xrRequestExitSession(XrSession session) {
    if (session != g_rt.session) {
        g_rt.xr_errors++;
        return XR_ERROR_HANDLE_INVALID;
    }
    g_rt.exit_requested++;
    mock_queue_state_event(XR_SESSION_STATE_VISIBLE);
    mock_queue_state_event(XR_SESSION_STATE_SYNCHRONIZED);
    mock_queue_state_event(XR_SESSION_STATE_STOPPING);
    mock_write_log();
    return XR_SUCCESS;
}

static XrResult XRAPI_CALL mock_xrEndSession(XrSession session) {
    if (session != g_rt.session) {
        g_rt.xr_errors++;
        return XR_ERROR_HANDLE_INVALID;
    }
    g_rt.session_ended++;
    mock_queue_state_event(XR_SESSION_STATE_IDLE);
    mock_queue_state_event(XR_SESSION_STATE_EXITING);
    mock_write_log();
    return XR_SUCCESS;
}

static XrResult XRAPI_CALL mock_xrWaitFrame(
    XrSession session,
    const XrFrameWaitInfo *frameWaitInfo,
    XrFrameState *frameState
) {
    (void)frameWaitInfo;
    if (session != g_rt.session || !frameState) {
        g_rt.xr_errors++;
        return XR_ERROR_VALIDATION_FAILURE;
    }
    g_rt.clock_ns += 11111111LL; /* 90 Hz stereo cadence */
    g_rt.frames_waited++;
    frameState->type = XR_TYPE_FRAME_STATE;
    frameState->next = NULL;
    frameState->predictedDisplayTime = g_rt.clock_ns;
    frameState->predictedDisplayPeriod = 11111111LL;
    frameState->shouldRender =
        (g_rt.session_state == XR_SESSION_STATE_VISIBLE ||
         g_rt.session_state == XR_SESSION_STATE_FOCUSED) ? XR_TRUE : XR_FALSE;
    return XR_SUCCESS;
}

static XrResult XRAPI_CALL mock_xrBeginFrame(
    XrSession session,
    const XrFrameBeginInfo *frameBeginInfo
) {
    (void)frameBeginInfo;
    if (session != g_rt.session) {
        g_rt.xr_errors++;
        return XR_ERROR_HANDLE_INVALID;
    }
    g_rt.frames_begun++;
    return XR_SUCCESS;
}

static XrResult XRAPI_CALL mock_xrEndFrame(
    XrSession session,
    const XrFrameEndInfo *frameEndInfo
) {
    if (session != g_rt.session || !frameEndInfo || frameEndInfo->displayTime <= 0) {
        g_rt.xr_errors++;
        return XR_ERROR_VALIDATION_FAILURE;
    }
    g_rt.frames_ended++;
    g_rt.last_layer_count = frameEndInfo->layerCount;
    g_rt.last_view_count = 0;

    if (frameEndInfo->layerCount > 0 && frameEndInfo->layers && frameEndInfo->layers[0]) {
        const XrCompositionLayerBaseHeader *base = frameEndInfo->layers[0];
        if (base->type == XR_TYPE_COMPOSITION_LAYER_PROJECTION) {
            const XrCompositionLayerProjection *proj = (const XrCompositionLayerProjection *)base;
            g_rt.last_view_count = proj->viewCount;
            if (proj->viewCount == 2 && proj->views) {
                const XrCompositionLayerProjectionView *lv = &proj->views[0];
                const XrCompositionLayerProjectionView *rv = &proj->views[1];
                float dx = rv->pose.position.x - lv->pose.position.x;
                float dy = rv->pose.position.y - lv->pose.position.y;
                float dz = rv->pose.position.z - lv->pose.position.z;
                g_rt.last_ipd_m = sqrtf(dx * dx + dy * dy + dz * dz);
                g_rt.last_left_eye_pos[0] = lv->pose.position.x;
                g_rt.last_left_eye_pos[1] = lv->pose.position.y;
                g_rt.last_left_eye_pos[2] = lv->pose.position.z;
                g_rt.last_right_eye_pos[0] = rv->pose.position.x;
                g_rt.last_right_eye_pos[1] = rv->pose.position.y;
                g_rt.last_right_eye_pos[2] = rv->pose.position.z;
                g_rt.last_left_fov[0] = lv->fov.angleLeft;
                g_rt.last_left_fov[1] = lv->fov.angleRight;
                g_rt.last_left_fov[2] = lv->fov.angleUp;
                g_rt.last_left_fov[3] = lv->fov.angleDown;
                g_rt.last_right_fov[0] = rv->fov.angleLeft;
                g_rt.last_right_fov[1] = rv->fov.angleRight;
                g_rt.last_right_fov[2] = rv->fov.angleUp;
                g_rt.last_right_fov[3] = rv->fov.angleDown;
                g_rt.stereo_frames_submitted++;
            }
        }
    }
    mock_check_gl_errors();
    mock_write_log();
    return XR_SUCCESS;
}

static XrResult XRAPI_CALL mock_xrLocateViews(
    XrSession session,
    const XrViewLocateInfo *viewLocateInfo,
    XrViewState *viewState,
    uint32_t viewCapacityInput,
    uint32_t *viewCountOutput,
    XrView *views
) {
    if (session != g_rt.session || !viewLocateInfo || !viewState || !viewCountOutput) {
        g_rt.xr_errors++;
        return XR_ERROR_VALIDATION_FAILURE;
    }
    viewState->type = XR_TYPE_VIEW_STATE;
    viewState->next = NULL;
    viewState->viewStateFlags =
        XR_VIEW_STATE_ORIENTATION_VALID_BIT |
        XR_VIEW_STATE_POSITION_VALID_BIT |
        XR_VIEW_STATE_ORIENTATION_TRACKED_BIT |
        XR_VIEW_STATE_POSITION_TRACKED_BIT;
    *viewCountOutput = 2;
    if (viewCapacityInput == 0) return XR_SUCCESS;
    if (viewCapacityInput < 2 || !views) return XR_ERROR_SIZE_INSUFFICIENT;

    /* Binocular 64mm IPD (+/- 0.032m) at standing eye height y=1.65m + asymmetric FoV */
    views[0].type = XR_TYPE_VIEW;
    views[0].next = NULL;
    views[0].pose.orientation.x = 0.0f;
    views[0].pose.orientation.y = 0.0f;
    views[0].pose.orientation.z = 0.0f;
    views[0].pose.orientation.w = 1.0f;
    views[0].pose.position.x = -0.032f;
    views[0].pose.position.y = 1.650f;
    views[0].pose.position.z = 0.0f;
    views[0].fov.angleLeft  = -0.82f;
    views[0].fov.angleRight =  0.72f;
    views[0].fov.angleUp    =  0.78f;
    views[0].fov.angleDown  = -0.80f;

    views[1].type = XR_TYPE_VIEW;
    views[1].next = NULL;
    views[1].pose.orientation.x = 0.0f;
    views[1].pose.orientation.y = 0.0f;
    views[1].pose.orientation.z = 0.0f;
    views[1].pose.orientation.w = 1.0f;
    views[1].pose.position.x =  0.032f;
    views[1].pose.position.y = 1.650f;
    views[1].pose.position.z = 0.0f;
    views[1].fov.angleLeft  = -0.72f;
    views[1].fov.angleRight =  0.82f;
    views[1].fov.angleUp    =  0.78f;
    views[1].fov.angleDown  = -0.80f;

    return XR_SUCCESS;
}

static XrResult XRAPI_CALL mock_xrLocateSpace(
    XrSpace space,
    XrSpace baseSpace,
    XrTime time,
    XrSpaceLocation *location
) {
    (void)time;
    MockSpace *sp = mock_find_space(space);
    MockSpace *base = mock_find_space(baseSpace);
    if (!sp || !base || !location) {
        g_rt.xr_errors++;
        return XR_ERROR_HANDLE_INVALID;
    }
    location->type = XR_TYPE_SPACE_LOCATION;
    location->next = NULL;
    location->locationFlags =
        XR_SPACE_LOCATION_ORIENTATION_VALID_BIT |
        XR_SPACE_LOCATION_POSITION_VALID_BIT |
        XR_SPACE_LOCATION_ORIENTATION_TRACKED_BIT |
        XR_SPACE_LOCATION_POSITION_TRACKED_BIT;
    location->pose.orientation.x = 0.0f;
    location->pose.orientation.y = 0.0f;
    location->pose.orientation.z = 0.0f;
    location->pose.orientation.w = 1.0f;

    if (sp->kind == MOCK_SPACE_VIEW) {
        location->pose.position.x = 0.0f;
        location->pose.position.y = 1.65f;
        location->pose.position.z = 0.0f;
    } else if (sp->kind == MOCK_SPACE_HAND_LEFT) {
        g_rt.hand_space_locates[0]++;
        location->pose.position.x = -0.22f;
        location->pose.position.y = 1.48f;
        location->pose.position.z = -0.35f;
    } else if (sp->kind == MOCK_SPACE_HAND_RIGHT) {
        g_rt.hand_space_locates[1]++;
        /* Scripted 6DoF aim pose aimed straight ahead at the 3D Dash panel (-Z)
         * with a gentle horizontal sweep across frames. */
        float phase = (float)(g_rt.action_syncs % 12) * 0.015f;
        float yaw = -0.06f + phase * 0.5f;
        location->pose.position.x = 0.12f;
        location->pose.position.y = 1.56f;
        location->pose.position.z = -0.32f;
        location->pose.orientation.x = 0.0f;
        location->pose.orientation.y = sinf(yaw * 0.5f);
        location->pose.orientation.z = 0.0f;
        location->pose.orientation.w = cosf(yaw * 0.5f);
    } else {
        location->pose.position.x = 0.0f;
        location->pose.position.y = 0.0f;
        location->pose.position.z = 0.0f;
    }
    return XR_SUCCESS;
}

static XrResult XRAPI_CALL mock_xrStringToPath(
    XrInstance instance,
    const char *pathString,
    XrPath *path
) {
    if (instance != g_rt.instance || !pathString || !path || pathString[0] != '/') {
        g_rt.xr_errors++;
        return XR_ERROR_PATH_FORMAT_INVALID;
    }
    for (uint32_t i = 0; i < g_rt.path_count; ++i) {
        if (strcmp(g_rt.paths[i].str, pathString) == 0) {
            *path = g_rt.paths[i].id;
            return XR_SUCCESS;
        }
    }
    if (g_rt.path_count >= MOCK_MAX_PATHS) return XR_ERROR_LIMIT_REACHED;
    XrPath pid = (XrPath)(g_rt.path_count + 1u);
    g_rt.paths[g_rt.path_count].id = pid;
    snprintf(g_rt.paths[g_rt.path_count].str, XR_MAX_PATH_LENGTH, "%s", pathString);
    g_rt.path_count++;
    if (strcmp(pathString, "/user/hand/left") == 0) g_rt.path_hand_left = pid;
    if (strcmp(pathString, "/user/hand/right") == 0) g_rt.path_hand_right = pid;
    *path = pid;
    return XR_SUCCESS;
}

static XrResult XRAPI_CALL mock_xrPathToString(
    XrInstance instance,
    XrPath path,
    uint32_t bufferCapacityInput,
    uint32_t *bufferCountOutput,
    char *buffer
) {
    if (instance != g_rt.instance || !bufferCountOutput) return XR_ERROR_VALIDATION_FAILURE;
    for (uint32_t i = 0; i < g_rt.path_count; ++i) {
        if (g_rt.paths[i].id == path) {
            uint32_t len = (uint32_t)strlen(g_rt.paths[i].str) + 1u;
            *bufferCountOutput = len;
            if (bufferCapacityInput == 0) return XR_SUCCESS;
            if (bufferCapacityInput < len || !buffer) return XR_ERROR_SIZE_INSUFFICIENT;
            memcpy(buffer, g_rt.paths[i].str, len);
            return XR_SUCCESS;
        }
    }
    return XR_ERROR_PATH_INVALID;
}

static XrResult XRAPI_CALL mock_xrCreateActionSet(
    XrInstance instance,
    const XrActionSetCreateInfo *createInfo,
    XrActionSet *actionSet
) {
    if (instance != g_rt.instance || !createInfo || !actionSet) {
        g_rt.xr_errors++;
        return XR_ERROR_VALIDATION_FAILURE;
    }
    g_rt.action_set = (XrActionSet)(uintptr_t)mock_alloc_handle();
    g_rt.action_sets_created++;
    *actionSet = g_rt.action_set;
    mock_write_log();
    return XR_SUCCESS;
}

static XrResult XRAPI_CALL mock_xrDestroyActionSet(XrActionSet actionSet) {
    if (actionSet == XR_NULL_HANDLE || actionSet != g_rt.action_set) {
        g_rt.xr_errors++;
        return XR_ERROR_HANDLE_INVALID;
    }
    g_rt.action_set = XR_NULL_HANDLE;
    g_rt.action_sets_destroyed++;
    mock_write_log();
    return XR_SUCCESS;
}

static XrResult XRAPI_CALL mock_xrCreateAction(
    XrActionSet actionSet,
    const XrActionCreateInfo *createInfo,
    XrAction *action
) {
    if (actionSet != g_rt.action_set || !createInfo || !action) {
        g_rt.xr_errors++;
        return XR_ERROR_VALIDATION_FAILURE;
    }
    for (int i = 0; i < MOCK_MAX_ACTIONS; ++i) {
        if (!g_rt.actions[i].used) {
            MockAction *a = &g_rt.actions[i];
            memset(a, 0, sizeof(*a));
            a->used = true;
            a->handle = (XrAction)(uintptr_t)mock_alloc_handle();
            a->set_handle = actionSet;
            a->type = createInfo->actionType;
            snprintf(a->name, XR_MAX_ACTION_NAME_SIZE, "%s", createInfo->actionName);
            if (createInfo->actionType == XR_ACTION_TYPE_POSE_INPUT) {
                a->kind = MOCK_ACT_POSE;
            } else if (strcmp(a->name, "trigger") == 0) {
                a->kind = MOCK_ACT_TRIGGER;
            } else if (strcmp(a->name, "grip") == 0) {
                a->kind = MOCK_ACT_GRIP;
            } else if (strcmp(a->name, "thumb_x") == 0) {
                a->kind = MOCK_ACT_THUMB_X;
            } else if (strcmp(a->name, "thumb_y") == 0) {
                a->kind = MOCK_ACT_THUMB_Y;
            } else if (createInfo->actionType == XR_ACTION_TYPE_BOOLEAN_INPUT) {
                a->kind = MOCK_ACT_PRIMARY_BTN;
            }
            g_rt.actions_created++;
            *action = a->handle;
            return XR_SUCCESS;
        }
    }
    return XR_ERROR_LIMIT_REACHED;
}

static XrResult XRAPI_CALL mock_xrDestroyAction(XrAction action) {
    MockAction *a = mock_find_action(action);
    if (!a) {
        g_rt.xr_errors++;
        return XR_ERROR_HANDLE_INVALID;
    }
    a->used = false;
    g_rt.actions_destroyed++;
    return XR_SUCCESS;
}

static XrResult XRAPI_CALL mock_xrSuggestInteractionProfileBindings(
    XrInstance instance,
    const XrInteractionProfileSuggestedBinding *suggestedBindings
) {
    if (instance != g_rt.instance || !suggestedBindings ||
        suggestedBindings->interactionProfile == XR_NULL_PATH) {
        g_rt.xr_errors++;
        return XR_ERROR_VALIDATION_FAILURE;
    }
    g_rt.interaction_profiles_suggested++;
    mock_write_log();
    return XR_SUCCESS;
}

static XrResult XRAPI_CALL mock_xrAttachSessionActionSets(
    XrSession session,
    const XrSessionActionSetsAttachInfo *attachInfo
) {
    if (session != g_rt.session || !attachInfo || attachInfo->countActionSets == 0) {
        g_rt.xr_errors++;
        return XR_ERROR_VALIDATION_FAILURE;
    }
    g_rt.action_sets_attached++;
    mock_write_log();
    return XR_SUCCESS;
}

static XrResult XRAPI_CALL mock_xrCreateActionSpace(
    XrSession session,
    const XrActionSpaceCreateInfo *createInfo,
    XrSpace *space
) {
    if (session != g_rt.session || !createInfo || !space) {
        g_rt.xr_errors++;
        return XR_ERROR_VALIDATION_FAILURE;
    }
    for (int i = 0; i < MOCK_MAX_SPACES; ++i) {
        if (!g_rt.spaces[i].used) {
            g_rt.spaces[i].used = true;
            g_rt.spaces[i].handle = (XrSpace)(uintptr_t)mock_alloc_handle();
            g_rt.spaces[i].kind =
                (createInfo->subactionPath == g_rt.path_hand_left)
                    ? MOCK_SPACE_HAND_LEFT
                    : MOCK_SPACE_HAND_RIGHT;
            g_rt.spaces[i].pose_in_space = createInfo->poseInActionSpace;
            g_rt.action_spaces_created++;
            *space = g_rt.spaces[i].handle;
            mock_write_log();
            return XR_SUCCESS;
        }
    }
    return XR_ERROR_LIMIT_REACHED;
}

static XrResult XRAPI_CALL mock_xrSyncActions(
    XrSession session,
    const XrActionsSyncInfo *syncInfo
) {
    if (session != g_rt.session || !syncInfo) {
        g_rt.xr_errors++;
        return XR_ERROR_VALIDATION_FAILURE;
    }
    if (g_rt.session_state != XR_SESSION_STATE_FOCUSED) {
        return XR_SESSION_NOT_FOCUSED;
    }
    g_rt.action_syncs++;
    return XR_SUCCESS;
}

static float mock_scripted_right_trigger(void) {
    /* Periodic scripted trigger click:
     * frames 1..2 hover (0.0), 3..4 click-hold (1.0), 5..6 release (0.0), repeating. */
    int phase = g_rt.action_syncs % 6;
    return (phase == 3 || phase == 4) ? 1.0f : 0.0f;
}

static XrResult XRAPI_CALL mock_xrGetActionStateBoolean(
    XrSession session,
    const XrActionStateGetInfo *getInfo,
    XrActionStateBoolean *state
) {
    if (session != g_rt.session || !getInfo || !state) {
        g_rt.xr_errors++;
        return XR_ERROR_VALIDATION_FAILURE;
    }
    MockAction *a = mock_find_action(getInfo->action);
    if (!a) return XR_ERROR_HANDLE_INVALID;
    bool is_right = (getInfo->subactionPath == g_rt.path_hand_right);
    bool pressed = is_right && ((g_rt.action_syncs % 8) == 5);
    state->type = XR_TYPE_ACTION_STATE_BOOLEAN;
    state->next = NULL;
    state->currentState = pressed ? XR_TRUE : XR_FALSE;
    state->changedSinceLastSync = XR_TRUE;
    state->lastChangeTime = g_rt.clock_ns;
    state->isActive = XR_TRUE;
    return XR_SUCCESS;
}

static XrResult XRAPI_CALL mock_xrGetActionStateFloat(
    XrSession session,
    const XrActionStateGetInfo *getInfo,
    XrActionStateFloat *state
) {
    if (session != g_rt.session || !getInfo || !state) {
        g_rt.xr_errors++;
        return XR_ERROR_VALIDATION_FAILURE;
    }
    MockAction *a = mock_find_action(getInfo->action);
    if (!a) return XR_ERROR_HANDLE_INVALID;

    bool is_right = (getInfo->subactionPath == g_rt.path_hand_right);
    float val = 0.0f;
    if (a->kind == MOCK_ACT_TRIGGER) {
        g_rt.trigger_reads++;
        if (is_right) {
            val = mock_scripted_right_trigger();
            if (val > g_rt.max_trigger_seen) g_rt.max_trigger_seen = val;
            bool down = val >= 0.55f;
            if (down && !g_rt.prev_right_trigger_down) {
                g_rt.trigger_press_events++;
            }
            g_rt.prev_right_trigger_down = down;
        }
    }

    state->type = XR_TYPE_ACTION_STATE_FLOAT;
    state->next = NULL;
    state->currentState = val;
    state->changedSinceLastSync = XR_TRUE;
    state->lastChangeTime = g_rt.clock_ns;
    state->isActive = XR_TRUE;
    return XR_SUCCESS;
}

static XrResult XRAPI_CALL mock_xrGetActionStateVector2f(
    XrSession session,
    const XrActionStateGetInfo *getInfo,
    XrActionStateVector2f *state
) {
    if (session != g_rt.session || !getInfo || !state) return XR_ERROR_VALIDATION_FAILURE;
    state->type = XR_TYPE_ACTION_STATE_VECTOR2F;
    state->next = NULL;
    state->currentState.x = 0.0f;
    state->currentState.y = 0.0f;
    state->changedSinceLastSync = XR_FALSE;
    state->lastChangeTime = g_rt.clock_ns;
    state->isActive = XR_TRUE;
    return XR_SUCCESS;
}

static XrResult XRAPI_CALL mock_xrGetActionStatePose(
    XrSession session,
    const XrActionStateGetInfo *getInfo,
    XrActionStatePose *state
) {
    if (session != g_rt.session || !getInfo || !state) return XR_ERROR_VALIDATION_FAILURE;
    state->type = XR_TYPE_ACTION_STATE_POSE;
    state->next = NULL;
    state->isActive = XR_TRUE;
    return XR_SUCCESS;
}

static XrResult XRAPI_CALL mock_xrGetCurrentInteractionProfile(
    XrSession session,
    XrPath topLevelUserPath,
    XrInteractionProfileState *interactionProfile
) {
    (void)topLevelUserPath;
    if (session != g_rt.session || !interactionProfile) return XR_ERROR_VALIDATION_FAILURE;
    XrPath p = XR_NULL_PATH;
    (void)mock_xrStringToPath(g_rt.instance, "/interaction_profiles/oculus/touch_controller", &p);
    interactionProfile->type = XR_TYPE_INTERACTION_PROFILE_STATE;
    interactionProfile->next = NULL;
    interactionProfile->interactionProfile = p;
    return XR_SUCCESS;
}

static XrResult XRAPI_CALL mock_xrResultToString(
    XrInstance instance,
    XrResult value,
    char buffer[XR_MAX_RESULT_STRING_SIZE]
) {
    (void)instance;
    if (!buffer) return XR_ERROR_VALIDATION_FAILURE;
    snprintf(buffer, XR_MAX_RESULT_STRING_SIZE, "XR_RESULT_%d", (int)value);
    return XR_SUCCESS;
}

static XrResult XRAPI_CALL mock_xrStructureTypeToString(
    XrInstance instance,
    XrStructureType value,
    char buffer[XR_MAX_STRUCTURE_NAME_SIZE]
) {
    (void)instance;
    if (!buffer) return XR_ERROR_VALIDATION_FAILURE;
    snprintf(buffer, XR_MAX_STRUCTURE_NAME_SIZE, "XR_TYPE_%d", (int)value);
    return XR_SUCCESS;
}

/* =========================================================================
 * OpenXR 1.1 Loader-Runtime Dispatch & Negotiation ABI
 * ========================================================================= */

static XrResult XRAPI_CALL mock_xrGetInstanceProcAddr(
    XrInstance instance,
    const char *name,
    PFN_xrVoidFunction *function
) {
    if (!name || !function) return XR_ERROR_VALIDATION_FAILURE;
    *function = NULL;

    /* Pre-instance functions allowed with XR_NULL_HANDLE */
    if (strcmp(name, "xrEnumerateApiLayerProperties") == 0) {
        *function = (PFN_xrVoidFunction)mock_xrEnumerateApiLayerProperties;
        return XR_SUCCESS;
    }
    if (strcmp(name, "xrEnumerateInstanceExtensionProperties") == 0) {
        *function = (PFN_xrVoidFunction)mock_xrEnumerateInstanceExtensionProperties;
        return XR_SUCCESS;
    }
    if (strcmp(name, "xrCreateInstance") == 0) {
        *function = (PFN_xrVoidFunction)mock_xrCreateInstance;
        return XR_SUCCESS;
    }
    if (strcmp(name, "xrGetInstanceProcAddr") == 0) {
        *function = (PFN_xrVoidFunction)mock_xrGetInstanceProcAddr;
        return XR_SUCCESS;
    }

    if (instance == XR_NULL_HANDLE) {
        return XR_ERROR_HANDLE_INVALID;
    }

    if (strcmp(name, "xrDestroyInstance") == 0) {
        *function = (PFN_xrVoidFunction)mock_xrDestroyInstance;
    } else if (strcmp(name, "xrGetInstanceProperties") == 0) {
        *function = (PFN_xrVoidFunction)mock_xrGetInstanceProperties;
    } else if (strcmp(name, "xrGetSystem") == 0) {
        *function = (PFN_xrVoidFunction)mock_xrGetSystem;
    } else if (strcmp(name, "xrGetSystemProperties") == 0) {
        *function = (PFN_xrVoidFunction)mock_xrGetSystemProperties;
    } else if (strcmp(name, "xrGetOpenGLGraphicsRequirementsKHR") == 0) {
        *function = (PFN_xrVoidFunction)mock_xrGetOpenGLGraphicsRequirementsKHR;
    } else if (strcmp(name, "xrEnumerateViewConfigurations") == 0) {
        *function = (PFN_xrVoidFunction)mock_xrEnumerateViewConfigurations;
    } else if (strcmp(name, "xrGetViewConfigurationProperties") == 0) {
        *function = (PFN_xrVoidFunction)mock_xrGetViewConfigurationProperties;
    } else if (strcmp(name, "xrEnumerateViewConfigurationViews") == 0) {
        *function = (PFN_xrVoidFunction)mock_xrEnumerateViewConfigurationViews;
    } else if (strcmp(name, "xrEnumerateEnvironmentBlendModes") == 0) {
        *function = (PFN_xrVoidFunction)mock_xrEnumerateEnvironmentBlendModes;
    } else if (strcmp(name, "xrCreateSession") == 0) {
        *function = (PFN_xrVoidFunction)mock_xrCreateSession;
    } else if (strcmp(name, "xrDestroySession") == 0) {
        *function = (PFN_xrVoidFunction)mock_xrDestroySession;
    } else if (strcmp(name, "xrEnumerateReferenceSpaces") == 0) {
        *function = (PFN_xrVoidFunction)mock_xrEnumerateReferenceSpaces;
    } else if (strcmp(name, "xrCreateReferenceSpace") == 0) {
        *function = (PFN_xrVoidFunction)mock_xrCreateReferenceSpace;
    } else if (strcmp(name, "xrDestroySpace") == 0) {
        *function = (PFN_xrVoidFunction)mock_xrDestroySpace;
    } else if (strcmp(name, "xrEnumerateSwapchainFormats") == 0) {
        *function = (PFN_xrVoidFunction)mock_xrEnumerateSwapchainFormats;
    } else if (strcmp(name, "xrCreateSwapchain") == 0) {
        *function = (PFN_xrVoidFunction)mock_xrCreateSwapchain;
    } else if (strcmp(name, "xrDestroySwapchain") == 0) {
        *function = (PFN_xrVoidFunction)mock_xrDestroySwapchain;
    } else if (strcmp(name, "xrEnumerateSwapchainImages") == 0) {
        *function = (PFN_xrVoidFunction)mock_xrEnumerateSwapchainImages;
    } else if (strcmp(name, "xrAcquireSwapchainImage") == 0) {
        *function = (PFN_xrVoidFunction)mock_xrAcquireSwapchainImage;
    } else if (strcmp(name, "xrWaitSwapchainImage") == 0) {
        *function = (PFN_xrVoidFunction)mock_xrWaitSwapchainImage;
    } else if (strcmp(name, "xrReleaseSwapchainImage") == 0) {
        *function = (PFN_xrVoidFunction)mock_xrReleaseSwapchainImage;
    } else if (strcmp(name, "xrPollEvent") == 0) {
        *function = (PFN_xrVoidFunction)mock_xrPollEvent;
    } else if (strcmp(name, "xrBeginSession") == 0) {
        *function = (PFN_xrVoidFunction)mock_xrBeginSession;
    } else if (strcmp(name, "xrRequestExitSession") == 0) {
        *function = (PFN_xrVoidFunction)mock_xrRequestExitSession;
    } else if (strcmp(name, "xrEndSession") == 0) {
        *function = (PFN_xrVoidFunction)mock_xrEndSession;
    } else if (strcmp(name, "xrWaitFrame") == 0) {
        *function = (PFN_xrVoidFunction)mock_xrWaitFrame;
    } else if (strcmp(name, "xrBeginFrame") == 0) {
        *function = (PFN_xrVoidFunction)mock_xrBeginFrame;
    } else if (strcmp(name, "xrEndFrame") == 0) {
        *function = (PFN_xrVoidFunction)mock_xrEndFrame;
    } else if (strcmp(name, "xrLocateViews") == 0) {
        *function = (PFN_xrVoidFunction)mock_xrLocateViews;
    } else if (strcmp(name, "xrLocateSpace") == 0) {
        *function = (PFN_xrVoidFunction)mock_xrLocateSpace;
    } else if (strcmp(name, "xrStringToPath") == 0) {
        *function = (PFN_xrVoidFunction)mock_xrStringToPath;
    } else if (strcmp(name, "xrPathToString") == 0) {
        *function = (PFN_xrVoidFunction)mock_xrPathToString;
    } else if (strcmp(name, "xrCreateActionSet") == 0) {
        *function = (PFN_xrVoidFunction)mock_xrCreateActionSet;
    } else if (strcmp(name, "xrDestroyActionSet") == 0) {
        *function = (PFN_xrVoidFunction)mock_xrDestroyActionSet;
    } else if (strcmp(name, "xrCreateAction") == 0) {
        *function = (PFN_xrVoidFunction)mock_xrCreateAction;
    } else if (strcmp(name, "xrDestroyAction") == 0) {
        *function = (PFN_xrVoidFunction)mock_xrDestroyAction;
    } else if (strcmp(name, "xrSuggestInteractionProfileBindings") == 0) {
        *function = (PFN_xrVoidFunction)mock_xrSuggestInteractionProfileBindings;
    } else if (strcmp(name, "xrAttachSessionActionSets") == 0) {
        *function = (PFN_xrVoidFunction)mock_xrAttachSessionActionSets;
    } else if (strcmp(name, "xrCreateActionSpace") == 0) {
        *function = (PFN_xrVoidFunction)mock_xrCreateActionSpace;
    } else if (strcmp(name, "xrSyncActions") == 0) {
        *function = (PFN_xrVoidFunction)mock_xrSyncActions;
    } else if (strcmp(name, "xrGetActionStateBoolean") == 0) {
        *function = (PFN_xrVoidFunction)mock_xrGetActionStateBoolean;
    } else if (strcmp(name, "xrGetActionStateFloat") == 0) {
        *function = (PFN_xrVoidFunction)mock_xrGetActionStateFloat;
    } else if (strcmp(name, "xrGetActionStateVector2f") == 0) {
        *function = (PFN_xrVoidFunction)mock_xrGetActionStateVector2f;
    } else if (strcmp(name, "xrGetActionStatePose") == 0) {
        *function = (PFN_xrVoidFunction)mock_xrGetActionStatePose;
    } else if (strcmp(name, "xrGetCurrentInteractionProfile") == 0) {
        *function = (PFN_xrVoidFunction)mock_xrGetCurrentInteractionProfile;
    } else if (strcmp(name, "xrResultToString") == 0) {
        *function = (PFN_xrVoidFunction)mock_xrResultToString;
    } else if (strcmp(name, "xrStructureTypeToString") == 0) {
        *function = (PFN_xrVoidFunction)mock_xrStructureTypeToString;
    } else {
        return XR_ERROR_FUNCTION_UNSUPPORTED;
    }

    return XR_SUCCESS;
}

MOCK_EXPORT XRAPI_ATTR XrResult XRAPI_CALL xrNegotiateLoaderRuntimeInterface(
    const XrNegotiateLoaderInfo *loaderInfo,
    XrNegotiateRuntimeRequest *runtimeRequest
) {
    if (!loaderInfo || !runtimeRequest) {
        return XR_ERROR_INITIALIZATION_FAILED;
    }
    if (loaderInfo->structType != XR_LOADER_INTERFACE_STRUCT_LOADER_INFO ||
        loaderInfo->structVersion != XR_LOADER_INFO_STRUCT_VERSION ||
        loaderInfo->structSize != sizeof(XrNegotiateLoaderInfo)) {
        return XR_ERROR_INITIALIZATION_FAILED;
    }
    if (runtimeRequest->structType != XR_LOADER_INTERFACE_STRUCT_RUNTIME_REQUEST ||
        runtimeRequest->structVersion != XR_RUNTIME_INFO_STRUCT_VERSION ||
        runtimeRequest->structSize != sizeof(XrNegotiateRuntimeRequest)) {
        return XR_ERROR_INITIALIZATION_FAILED;
    }
    if (loaderInfo->minInterfaceVersion > XR_CURRENT_LOADER_RUNTIME_VERSION ||
        loaderInfo->maxInterfaceVersion < XR_CURRENT_LOADER_RUNTIME_VERSION) {
        return XR_ERROR_INITIALIZATION_FAILED;
    }

    memset(&g_rt, 0, sizeof(g_rt));
    g_rt.negotiated = true;
    g_rt.loader_runtime_version = XR_CURRENT_LOADER_RUNTIME_VERSION;
    g_rt.next_handle = 0x1000u;

    runtimeRequest->runtimeInterfaceVersion = XR_CURRENT_LOADER_RUNTIME_VERSION;
    runtimeRequest->runtimeApiVersion = XR_CURRENT_API_VERSION;
    runtimeRequest->getInstanceProcAddr = mock_xrGetInstanceProcAddr;

    mock_write_log();
    return XR_SUCCESS;
}
