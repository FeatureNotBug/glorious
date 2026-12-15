// Nexus Desktop OpenGL Optional OpenXR Bridge (`openxr_bridge.h`)
//
// Zero-overhead optional C header for stereoscopic Desktop VR via OpenXR.
//   - Standard builds (without `-DNEXUS_ENABLE_OPENXR`): compiles to clean no-op
//     stubs with zero external library dependency (`libopenxr_loader` not required).
//   - OpenXR builds (`-DNEXUS_ENABLE_OPENXR -lopenxr_loader`): wraps `XrInstance`,
//     `XrSession`, stereo `XrView` acquisition, OpenGL swapchain acquire/release,
//     and 6DoF left/right controller `XrAction` pose & input polling.
//
// Column-major 4x4 matrices (`view[16]`, `proj[16]`) match Glorious `covey_math::Mat4`,
// OpenGL, WebGPU, and `NexusApp::set_xr_eye_matrices` directly.

#ifndef NEXUS_OPENXR_BRIDGE_H
#define NEXUS_OPENXR_BRIDGE_H

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

// =========================================================================
// Shared OpenXR Frame & Controller Types (Identical With or Without OpenXR)
// =========================================================================

typedef struct NexusOpenXrHand {
    bool  active;
    float pos[3];
    float rot[4]; // xyzw quaternion
    float trigger;
    float grip;
    float thumbstick_x;
    float thumbstick_y;
    bool  primary_btn;
} NexusOpenXrHand;

typedef struct NexusOpenXrEye {
    float    view[16]; // column-major right-handed view matrix
    float    proj[16]; // column-major right-handed projection matrix ([0, 1] clip Z)
    float    eye_pos[3];
    int32_t  viewport_x;
    int32_t  viewport_y;
    int32_t  viewport_w;
    int32_t  viewport_h;
    uint32_t gl_swapchain_tex;
    uint32_t swapchain_image_idx;
} NexusOpenXrEye;

typedef struct NexusOpenXrFrame {
    bool            active;
    bool            should_render;
    int64_t         predicted_display_time;
    float           head_pos[3];
    float           head_rot[4]; // xyzw quaternion
    uint32_t        eye_count;
    NexusOpenXrEye  eyes[2];
    NexusOpenXrHand left_hand;
    NexusOpenXrHand right_hand;
} NexusOpenXrFrame;

// =========================================================================
// Pure-C Math Helpers: Pose -> View Matrix & Asymmetric OpenXR FOV -> Proj
// =========================================================================

static inline void nexus_openxr_mat4_identity(float out[16]) {
    memset(out, 0, sizeof(float) * 16);
    out[0] = 1.0f;
    out[5] = 1.0f;
    out[10] = 1.0f;
    out[15] = 1.0f;
}

// Invert a rigid pose `(pos, quat_xyzw)` into a column-major right-handed view matrix.
static inline void nexus_openxr_view_from_pose(
    const float pos[3],
    const float q[4],
    float out_view[16]
) {
    float len = sqrtf(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    float inv_len = (len > 1e-6f) ? (1.0f / len) : 1.0f;
    float x = q[0] * inv_len;
    float y = q[1] * inv_len;
    float z = q[2] * inv_len;
    float w = q[3] * inv_len;

    float x2 = x + x, y2 = y + y, z2 = z + z;
    float xx = x * x2, xy = x * y2, xz = x * z2;
    float yy = y * y2, yz = y * z2, zz = z * z2;
    float wx = w * x2, wy = w * y2, wz = w * z2;

    // Rotation basis columns of world-from-eye matrix R:
    float r00 = 1.0f - (yy + zz), r01 = xy - wz,          r02 = xz + wy;
    float r10 = xy + wz,          r11 = 1.0f - (xx + zz), r12 = yz - wx;
    float r20 = xz - wy,          r21 = yz + wx,          r22 = 1.0f - (xx + yy);

    // View = R^T with translation -R^T * pos (column-major):
    out_view[0]  = r00; out_view[1]  = r01; out_view[2]  = r02; out_view[3]  = 0.0f;
    out_view[4]  = r10; out_view[5]  = r11; out_view[6]  = r12; out_view[7]  = 0.0f;
    out_view[8]  = r20; out_view[9]  = r21; out_view[10] = r22; out_view[11] = 0.0f;
    out_view[12] = -(r00 * pos[0] + r10 * pos[1] + r20 * pos[2]);
    out_view[13] = -(r01 * pos[0] + r11 * pos[1] + r21 * pos[2]);
    out_view[14] = -(r02 * pos[0] + r12 * pos[1] + r22 * pos[2]);
    out_view[15] = 1.0f;
}

// Build a column-major asymmetric right-handed perspective matrix from OpenXR `XrFovf` angles
// with [0, 1] clip-space Z (matching `covey_math::Mat4::perspective_rh_zo`).
static inline void nexus_openxr_proj_from_fov(
    float angle_left,
    float angle_right,
    float angle_up,
    float angle_down,
    float z_near,
    float z_far,
    float out_proj[16]
) {
    float tan_l = tanf(angle_left);
    float tan_r = tanf(angle_right);
    float tan_u = tanf(angle_up);
    float tan_d = tanf(angle_down);
    float tan_w = tan_r - tan_l;
    float tan_h = tan_u - tan_d;
    if (fabsf(tan_w) < 1e-6f || fabsf(tan_h) < 1e-6f || z_far <= z_near) {
        nexus_openxr_mat4_identity(out_proj);
        return;
    }
    memset(out_proj, 0, sizeof(float) * 16);
    float r = z_far / (z_near - z_far);
    out_proj[0]  = 2.0f / tan_w;
    out_proj[5]  = 2.0f / tan_h;
    out_proj[8]  = (tan_r + tan_l) / tan_w;
    out_proj[9]  = (tan_u + tan_d) / tan_h;
    out_proj[10] = r;
    out_proj[11] = -1.0f;
    out_proj[14] = r * z_near;
}

static inline void nexus_openxr_frame_reset(NexusOpenXrFrame *frame) {
    if (!frame) return;
    memset(frame, 0, sizeof(*frame));
    frame->head_rot[3] = 1.0f;
    frame->left_hand.rot[3] = 1.0f;
    frame->right_hand.rot[3] = 1.0f;
    nexus_openxr_mat4_identity(frame->eyes[0].view);
    nexus_openxr_mat4_identity(frame->eyes[0].proj);
    nexus_openxr_mat4_identity(frame->eyes[1].view);
    nexus_openxr_mat4_identity(frame->eyes[1].proj);
}

// =========================================================================
// OpenXR Backend (`-DNEXUS_ENABLE_OPENXR -lopenxr_loader`)
// =========================================================================

#ifdef NEXUS_ENABLE_OPENXR

#define XR_USE_GRAPHICS_API_OPENGL
#if defined(_WIN32)
  #define XR_USE_PLATFORM_WIN32
#else
  #ifndef XR_USE_PLATFORM_XLIB
    #define XR_USE_PLATFORM_XLIB
  #endif
  #include <X11/Xlib.h>
  #include <GL/glx.h>
#endif
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>

#define NEXUS_OPENXR_MAX_SWAPCHAIN_IMAGES 8

typedef struct NexusOpenXrContext {
    bool               initialized;
    bool               session_running;
    bool               exit_requested;
    bool               frame_begun;
    XrInstance         instance;
    XrSystemId         system_id;
    XrSession          session;
    XrSessionState     session_state;
    XrSpace            local_space;
    XrSpace            view_space;
    XrActionSet        action_set;
    XrAction           act_hand_pose;
    XrAction           act_trigger;
    XrAction           act_grip;
    XrAction           act_thumb_x;
    XrAction           act_thumb_y;
    XrAction           act_primary_btn;
    XrPath             hand_paths[2];
    XrSpace            hand_spaces[2];
    XrSwapchain        swapchains[2];
    uint32_t           swapchain_lengths[2];
    uint32_t           eye_w[2];
    uint32_t           eye_h[2];
    int64_t            swapchain_format;
    XrTime             last_display_time;
    XrSwapchainImageOpenGLKHR swapchain_images[2][NEXUS_OPENXR_MAX_SWAPCHAIN_IMAGES];
    XrView             xr_views[2];
    bool               acquired[2];
} NexusOpenXrContext;

static inline bool nexus_openxr_is_compiled(void) { return true; }

static inline bool nexus_openxr_poll_events(NexusOpenXrContext *ctx);
static inline void nexus_openxr_end_frame(NexusOpenXrContext *ctx, const NexusOpenXrFrame *frame);

static inline void nexus_openxr_destroy_handles(NexusOpenXrContext *ctx) {
    if (!ctx) return;
    if (ctx->frame_begun) {
        nexus_openxr_end_frame(ctx, NULL);
    }
    if (ctx->session_running && ctx->session != XR_NULL_HANDLE) {
        (void)xrRequestExitSession(ctx->session);
        for (int tries = 0; tries < 16 && ctx->session_running; ++tries) {
            nexus_openxr_poll_events(ctx);
        }
        if (ctx->session_running) {
            (void)xrEndSession(ctx->session);
            ctx->session_running = false;
        }
    }
    for (int i = 0; i < 2; ++i) {
        if (ctx->acquired[i] && ctx->swapchains[i] != XR_NULL_HANDLE) {
            XrSwapchainImageReleaseInfo ri;
            memset(&ri, 0, sizeof(ri));
            ri.type = XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO;
            (void)xrReleaseSwapchainImage(ctx->swapchains[i], &ri);
            ctx->acquired[i] = false;
        }
        if (ctx->hand_spaces[i] != XR_NULL_HANDLE) {
            (void)xrDestroySpace(ctx->hand_spaces[i]);
            ctx->hand_spaces[i] = XR_NULL_HANDLE;
        }
        if (ctx->swapchains[i] != XR_NULL_HANDLE) {
            (void)xrDestroySwapchain(ctx->swapchains[i]);
            ctx->swapchains[i] = XR_NULL_HANDLE;
        }
    }
    if (ctx->act_hand_pose != XR_NULL_HANDLE) { (void)xrDestroyAction(ctx->act_hand_pose); ctx->act_hand_pose = XR_NULL_HANDLE; }
    if (ctx->act_trigger != XR_NULL_HANDLE) { (void)xrDestroyAction(ctx->act_trigger); ctx->act_trigger = XR_NULL_HANDLE; }
    if (ctx->act_grip != XR_NULL_HANDLE) { (void)xrDestroyAction(ctx->act_grip); ctx->act_grip = XR_NULL_HANDLE; }
    if (ctx->act_thumb_x != XR_NULL_HANDLE) { (void)xrDestroyAction(ctx->act_thumb_x); ctx->act_thumb_x = XR_NULL_HANDLE; }
    if (ctx->act_thumb_y != XR_NULL_HANDLE) { (void)xrDestroyAction(ctx->act_thumb_y); ctx->act_thumb_y = XR_NULL_HANDLE; }
    if (ctx->act_primary_btn != XR_NULL_HANDLE) { (void)xrDestroyAction(ctx->act_primary_btn); ctx->act_primary_btn = XR_NULL_HANDLE; }
    if (ctx->action_set != XR_NULL_HANDLE) {
        (void)xrDestroyActionSet(ctx->action_set);
        ctx->action_set = XR_NULL_HANDLE;
    }
    if (ctx->view_space != XR_NULL_HANDLE) {
        (void)xrDestroySpace(ctx->view_space);
        ctx->view_space = XR_NULL_HANDLE;
    }
    if (ctx->local_space != XR_NULL_HANDLE) {
        (void)xrDestroySpace(ctx->local_space);
        ctx->local_space = XR_NULL_HANDLE;
    }
    if (ctx->session != XR_NULL_HANDLE) {
        (void)xrDestroySession(ctx->session);
        ctx->session = XR_NULL_HANDLE;
    }
    if (ctx->instance != XR_NULL_HANDLE) {
        (void)xrDestroyInstance(ctx->instance);
        ctx->instance = XR_NULL_HANDLE;
    }
    memset(ctx, 0, sizeof(*ctx));
}

static inline int64_t nexus_openxr_choose_swapchain_format(XrSession session) {
    const int64_t preferred[] = {
        0x8C43, // GL_SRGB8_ALPHA8
        0x8058, // GL_RGBA8
        0x881A, // GL_RGBA16F
        0x8C41  // GL_SRGB8
    };
    uint32_t fmt_count = 0;
    if (XR_FAILED(xrEnumerateSwapchainFormats(session, 0, &fmt_count, NULL)) || fmt_count == 0) {
        return 0x8C43; // GL_SRGB8_ALPHA8 fallback
    }
    int64_t fmts[64];
    uint32_t cap = fmt_count < 64u ? fmt_count : 64u;
    if (XR_FAILED(xrEnumerateSwapchainFormats(session, cap, &fmt_count, fmts)) || fmt_count == 0) {
        return 0x8C43;
    }
    if (fmt_count > cap) fmt_count = cap;
    for (size_t p = 0; p < sizeof(preferred) / sizeof(preferred[0]); ++p) {
        for (uint32_t i = 0; i < fmt_count; ++i) {
            if (fmts[i] == preferred[p]) return preferred[p];
        }
    }
    return fmts[0];
}

static inline void nexus_openxr_suggest_bindings(NexusOpenXrContext *ctx) {
    if (!ctx || ctx->instance == XR_NULL_HANDLE || ctx->action_set == XR_NULL_HANDLE) return;

    // 1. Oculus Touch Controller (full 6DoF pose + analog trigger/grip + thumbstick + primary buttons)
    XrPath touch_profile = XR_NULL_PATH;
    if (XR_SUCCEEDED(xrStringToPath(ctx->instance, "/interaction_profiles/oculus/touch_controller", &touch_profile))) {
        XrActionSuggestedBinding bindings[12];
        uint32_t bcnt = 0;
        const struct { XrAction act; const char *path; } touch_map[] = {
            { ctx->act_hand_pose,   "/user/hand/left/input/aim/pose" },
            { ctx->act_hand_pose,   "/user/hand/right/input/aim/pose" },
            { ctx->act_trigger,     "/user/hand/left/input/trigger/value" },
            { ctx->act_trigger,     "/user/hand/right/input/trigger/value" },
            { ctx->act_grip,        "/user/hand/left/input/squeeze/value" },
            { ctx->act_grip,        "/user/hand/right/input/squeeze/value" },
            { ctx->act_thumb_x,     "/user/hand/left/input/thumbstick/x" },
            { ctx->act_thumb_x,     "/user/hand/right/input/thumbstick/x" },
            { ctx->act_thumb_y,     "/user/hand/left/input/thumbstick/y" },
            { ctx->act_thumb_y,     "/user/hand/right/input/thumbstick/y" },
            { ctx->act_primary_btn, "/user/hand/left/input/x/click" },
            { ctx->act_primary_btn, "/user/hand/right/input/a/click" }
        };
        for (size_t i = 0; i < sizeof(touch_map) / sizeof(touch_map[0]); ++i) {
            if (touch_map[i].act == XR_NULL_HANDLE) continue;
            XrPath p = XR_NULL_PATH;
            if (XR_SUCCEEDED(xrStringToPath(ctx->instance, touch_map[i].path, &p)) && p != XR_NULL_PATH) {
                bindings[bcnt].action = touch_map[i].act;
                bindings[bcnt].binding = p;
                bcnt++;
            }
        }
        if (bcnt > 0) {
            XrInteractionProfileSuggestedBinding sb;
            memset(&sb, 0, sizeof(sb));
            sb.type = XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING;
            sb.interactionProfile = touch_profile;
            sb.countSuggestedBindings = bcnt;
            sb.suggestedBindings = bindings;
            (void)xrSuggestInteractionProfileBindings(ctx->instance, &sb);
        }
    }

    // 2. KHR Simple Controller fallback (universally supported by all OpenXR 1.0/1.1 runtimes)
    XrPath simple_profile = XR_NULL_PATH;
    if (XR_SUCCEEDED(xrStringToPath(ctx->instance, "/interaction_profiles/khr/simple_controller", &simple_profile))) {
        XrActionSuggestedBinding bindings[6];
        uint32_t bcnt = 0;
        const struct { XrAction act; const char *path; } simple_map[] = {
            { ctx->act_hand_pose,   "/user/hand/left/input/aim/pose" },
            { ctx->act_hand_pose,   "/user/hand/right/input/aim/pose" },
            { ctx->act_trigger,     "/user/hand/left/input/select/click" },
            { ctx->act_trigger,     "/user/hand/right/input/select/click" },
            { ctx->act_primary_btn, "/user/hand/left/input/menu/click" },
            { ctx->act_primary_btn, "/user/hand/right/input/menu/click" }
        };
        for (size_t i = 0; i < sizeof(simple_map) / sizeof(simple_map[0]); ++i) {
            if (simple_map[i].act == XR_NULL_HANDLE) continue;
            XrPath p = XR_NULL_PATH;
            if (XR_SUCCEEDED(xrStringToPath(ctx->instance, simple_map[i].path, &p)) && p != XR_NULL_PATH) {
                bindings[bcnt].action = simple_map[i].act;
                bindings[bcnt].binding = p;
                bcnt++;
            }
        }
        if (bcnt > 0) {
            XrInteractionProfileSuggestedBinding sb;
            memset(&sb, 0, sizeof(sb));
            sb.type = XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING;
            sb.interactionProfile = simple_profile;
            sb.countSuggestedBindings = bcnt;
            sb.suggestedBindings = bindings;
            (void)xrSuggestInteractionProfileBindings(ctx->instance, &sb);
        }
    }
}

static inline bool nexus_openxr_init(
    NexusOpenXrContext *ctx,
    const char *app_name,
    void *gl_display,
    void *gl_drawable,
    void *gl_context
) {
    if (!ctx) return false;
    memset(ctx, 0, sizeof(*ctx));
    ctx->system_id = XR_NULL_SYSTEM_ID;
    ctx->session_state = XR_SESSION_STATE_UNKNOWN;

    // Query runtime instance extensions and verify XR_KHR_opengl_enable is available.
    uint32_t ext_count = 0;
    if (XR_FAILED(xrEnumerateInstanceExtensionProperties(NULL, 0, &ext_count, NULL)) || ext_count == 0) {
        return false;
    }
    bool has_opengl_ext = false;
    if (ext_count <= 128u) {
        XrExtensionProperties ext_props[128];
        memset(ext_props, 0, sizeof(ext_props));
        for (uint32_t i = 0; i < ext_count; ++i) {
            ext_props[i].type = XR_TYPE_EXTENSION_PROPERTIES;
        }
        if (XR_SUCCEEDED(xrEnumerateInstanceExtensionProperties(NULL, ext_count, &ext_count, ext_props))) {
            for (uint32_t i = 0; i < ext_count; ++i) {
                if (strcmp(ext_props[i].extensionName, XR_KHR_OPENGL_ENABLE_EXTENSION_NAME) == 0) {
                    has_opengl_ext = true;
                    break;
                }
            }
        }
    } else {
        has_opengl_ext = true;
    }
    if (!has_opengl_ext) {
        return false;
    }

    const char *exts[] = { XR_KHR_OPENGL_ENABLE_EXTENSION_NAME };
    XrInstanceCreateInfo ici;
    memset(&ici, 0, sizeof(ici));
    ici.type = XR_TYPE_INSTANCE_CREATE_INFO;
    snprintf(ici.applicationInfo.applicationName, XR_MAX_APPLICATION_NAME_SIZE, "%s",
             app_name ? app_name : "Nexus Desktop XR");
    ici.applicationInfo.applicationVersion = 1;
    snprintf(ici.applicationInfo.engineName, XR_MAX_ENGINE_NAME_SIZE, "Nexus Glorious");
    ici.applicationInfo.engineVersion = 1;
    ici.applicationInfo.apiVersion = XR_CURRENT_API_VERSION;
    ici.enabledExtensionCount = 1;
    ici.enabledExtensionNames = exts;

    XrResult inst_res = xrCreateInstance(&ici, &ctx->instance);
    if (inst_res == XR_ERROR_API_VERSION_UNSUPPORTED) {
        // Fallback cleanly to OpenXR 1.0 for 1.0-only runtimes.
        ici.applicationInfo.apiVersion = XR_API_VERSION_1_0;
        inst_res = xrCreateInstance(&ici, &ctx->instance);
    }
    if (XR_FAILED(inst_res)) {
        return false;
    }

    XrSystemGetInfo sgi;
    memset(&sgi, 0, sizeof(sgi));
    sgi.type = XR_TYPE_SYSTEM_GET_INFO;
    sgi.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
    if (XR_FAILED(xrGetSystem(ctx->instance, &sgi, &ctx->system_id))) {
        nexus_openxr_destroy_handles(ctx);
        return false;
    }

    // Query required OpenGL requirements prior to session creation (mandated by OpenXR spec).
    PFN_xrGetOpenGLGraphicsRequirementsKHR pfn_reqs = NULL;
    if (XR_FAILED(xrGetInstanceProcAddr(ctx->instance, "xrGetOpenGLGraphicsRequirementsKHR",
                                        (PFN_xrVoidFunction *)&pfn_reqs)) || !pfn_reqs) {
        nexus_openxr_destroy_handles(ctx);
        return false;
    }
    XrGraphicsRequirementsOpenGLKHR reqs;
    memset(&reqs, 0, sizeof(reqs));
    reqs.type = XR_TYPE_GRAPHICS_REQUIREMENTS_OPENGL_KHR;
    if (XR_FAILED(pfn_reqs(ctx->instance, ctx->system_id, &reqs))) {
        nexus_openxr_destroy_handles(ctx);
        return false;
    }

#if defined(_WIN32)
    XrGraphicsBindingOpenGLWin32KHR gl_bind;
    memset(&gl_bind, 0, sizeof(gl_bind));
    gl_bind.type = XR_TYPE_GRAPHICS_BINDING_OPENGL_WIN32_KHR;
    gl_bind.hDC = (HDC)gl_display;
    gl_bind.hGLRC = (HGLRC)gl_context;
    (void)gl_drawable;
    if (!gl_bind.hDC || !gl_bind.hGLRC) {
        nexus_openxr_destroy_handles(ctx);
        return false;
    }
#else
    XrGraphicsBindingOpenGLXlibKHR gl_bind;
    memset(&gl_bind, 0, sizeof(gl_bind));
    gl_bind.type = XR_TYPE_GRAPHICS_BINDING_OPENGL_XLIB_KHR;
    gl_bind.xDisplay = (Display *)gl_display;
    gl_bind.glxDrawable = (GLXDrawable)(uintptr_t)gl_drawable;
    gl_bind.glxContext = (GLXContext)gl_context;
    if (!gl_bind.xDisplay || !gl_bind.glxContext) {
        nexus_openxr_destroy_handles(ctx);
        return false;
    }
    {
        int fbconfig_id = 0;
        int screen_num = DefaultScreen(gl_bind.xDisplay);
        if (glXQueryContext(gl_bind.xDisplay, gl_bind.glxContext, GLX_FBCONFIG_ID, &fbconfig_id) == 0 &&
            fbconfig_id != 0) {
            int fb_attribs[] = { GLX_FBCONFIG_ID, fbconfig_id, None };
            int nconfigs = 0;
            GLXFBConfig *configs = glXChooseFBConfig(gl_bind.xDisplay, screen_num, fb_attribs, &nconfigs);
            if (configs && nconfigs > 0) {
                gl_bind.glxFBConfig = configs[0];
                XVisualInfo *vi = glXGetVisualFromFBConfig(gl_bind.xDisplay, configs[0]);
                if (vi) {
                    gl_bind.visualid = (uint32_t)vi->visualid;
                    XFree(vi);
                }
                XFree(configs);
            }
        }
    }
#endif

    XrSessionCreateInfo sci;
    memset(&sci, 0, sizeof(sci));
    sci.type = XR_TYPE_SESSION_CREATE_INFO;
    sci.next = &gl_bind;
    sci.systemId = ctx->system_id;
    if (XR_FAILED(xrCreateSession(ctx->instance, &sci, &ctx->session))) {
        nexus_openxr_destroy_handles(ctx);
        return false;
    }

    // Reference spaces: STAGE (fallback LOCAL) + VIEW for HMD pose.
    XrReferenceSpaceCreateInfo rsci;
    memset(&rsci, 0, sizeof(rsci));
    rsci.type = XR_TYPE_REFERENCE_SPACE_CREATE_INFO;
    rsci.poseInReferenceSpace.orientation.w = 1.0f;
    rsci.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_STAGE;
    if (XR_FAILED(xrCreateReferenceSpace(ctx->session, &rsci, &ctx->local_space))) {
        rsci.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
        if (XR_FAILED(xrCreateReferenceSpace(ctx->session, &rsci, &ctx->local_space))) {
            nexus_openxr_destroy_handles(ctx);
            return false;
        }
    }
    rsci.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
    (void)xrCreateReferenceSpace(ctx->session, &rsci, &ctx->view_space);

    // Stereo view configuration + per-eye OpenGL swapchains with negotiated format.
    uint32_t view_count = 0;
    if (XR_FAILED(xrEnumerateViewConfigurationViews(ctx->instance, ctx->system_id,
                                                    XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO,
                                                    0, &view_count, NULL)) || view_count == 0) {
        nexus_openxr_destroy_handles(ctx);
        return false;
    }
    if (view_count > 2u) view_count = 2u;
    XrViewConfigurationView vcvs[2];
    memset(vcvs, 0, sizeof(vcvs));
    vcvs[0].type = XR_TYPE_VIEW_CONFIGURATION_VIEW;
    vcvs[1].type = XR_TYPE_VIEW_CONFIGURATION_VIEW;
    if (XR_FAILED(xrEnumerateViewConfigurationViews(ctx->instance, ctx->system_id,
                                                    XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO,
                                                    view_count, &view_count, vcvs)) || view_count == 0) {
        nexus_openxr_destroy_handles(ctx);
        return false;
    }
    if (view_count > 2u) view_count = 2u;

    ctx->swapchain_format = nexus_openxr_choose_swapchain_format(ctx->session);

    for (uint32_t i = 0; i < view_count; ++i) {
        ctx->eye_w[i] = vcvs[i].recommendedImageRectWidth;
        ctx->eye_h[i] = vcvs[i].recommendedImageRectHeight;
        XrSwapchainCreateInfo swci;
        memset(&swci, 0, sizeof(swci));
        swci.type = XR_TYPE_SWAPCHAIN_CREATE_INFO;
        swci.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_SAMPLED_BIT;
        swci.format = ctx->swapchain_format;
        swci.sampleCount = 1;
        swci.width = ctx->eye_w[i];
        swci.height = ctx->eye_h[i];
        swci.faceCount = 1;
        swci.arraySize = 1;
        swci.mipCount = 1;
        if (XR_FAILED(xrCreateSwapchain(ctx->session, &swci, &ctx->swapchains[i]))) {
            nexus_openxr_destroy_handles(ctx);
            return false;
        }
        uint32_t img_cnt = 0;
        for (uint32_t k = 0; k < NEXUS_OPENXR_MAX_SWAPCHAIN_IMAGES; ++k) {
            memset(&ctx->swapchain_images[i][k], 0, sizeof(ctx->swapchain_images[i][k]));
            ctx->swapchain_images[i][k].type = XR_TYPE_SWAPCHAIN_IMAGE_OPENGL_KHR;
        }
        if (XR_FAILED(xrEnumerateSwapchainImages(ctx->swapchains[i], NEXUS_OPENXR_MAX_SWAPCHAIN_IMAGES,
                                                 &img_cnt, (XrSwapchainImageBaseHeader *)ctx->swapchain_images[i])) ||
            img_cnt == 0) {
            nexus_openxr_destroy_handles(ctx);
            return false;
        }
        ctx->swapchain_lengths[i] = img_cnt;
    }

    // 6DoF left/right controller action set, interaction profile bindings & aim pose spaces.
    (void)xrStringToPath(ctx->instance, "/user/hand/left", &ctx->hand_paths[0]);
    (void)xrStringToPath(ctx->instance, "/user/hand/right", &ctx->hand_paths[1]);

    XrActionSetCreateInfo asci;
    memset(&asci, 0, sizeof(asci));
    asci.type = XR_TYPE_ACTION_SET_CREATE_INFO;
    snprintf(asci.actionSetName, XR_MAX_ACTION_SET_NAME_SIZE, "nexus_xr");
    snprintf(asci.localizedActionSetName, XR_MAX_LOCALIZED_ACTION_SET_NAME_SIZE, "Nexus XR");
    if (XR_SUCCEEDED(xrCreateActionSet(ctx->instance, &asci, &ctx->action_set))) {
        XrActionCreateInfo aci;
        memset(&aci, 0, sizeof(aci));
        aci.type = XR_TYPE_ACTION_CREATE_INFO;
        aci.countSubactionPaths = 2;
        aci.subactionPaths = ctx->hand_paths;

        aci.actionType = XR_ACTION_TYPE_POSE_INPUT;
        snprintf(aci.actionName, XR_MAX_ACTION_NAME_SIZE, "hand_aim_pose");
        snprintf(aci.localizedActionName, XR_MAX_LOCALIZED_ACTION_NAME_SIZE, "Hand Aim Pose");
        (void)xrCreateAction(ctx->action_set, &aci, &ctx->act_hand_pose);

        aci.actionType = XR_ACTION_TYPE_FLOAT_INPUT;
        snprintf(aci.actionName, XR_MAX_ACTION_NAME_SIZE, "trigger");
        snprintf(aci.localizedActionName, XR_MAX_LOCALIZED_ACTION_NAME_SIZE, "Trigger");
        (void)xrCreateAction(ctx->action_set, &aci, &ctx->act_trigger);

        snprintf(aci.actionName, XR_MAX_ACTION_NAME_SIZE, "grip");
        snprintf(aci.localizedActionName, XR_MAX_LOCALIZED_ACTION_NAME_SIZE, "Grip");
        (void)xrCreateAction(ctx->action_set, &aci, &ctx->act_grip);

        snprintf(aci.actionName, XR_MAX_ACTION_NAME_SIZE, "thumb_x");
        snprintf(aci.localizedActionName, XR_MAX_LOCALIZED_ACTION_NAME_SIZE, "Thumbstick X");
        (void)xrCreateAction(ctx->action_set, &aci, &ctx->act_thumb_x);

        snprintf(aci.actionName, XR_MAX_ACTION_NAME_SIZE, "thumb_y");
        snprintf(aci.localizedActionName, XR_MAX_LOCALIZED_ACTION_NAME_SIZE, "Thumbstick Y");
        (void)xrCreateAction(ctx->action_set, &aci, &ctx->act_thumb_y);

        aci.actionType = XR_ACTION_TYPE_BOOLEAN_INPUT;
        snprintf(aci.actionName, XR_MAX_ACTION_NAME_SIZE, "primary_btn");
        snprintf(aci.localizedActionName, XR_MAX_LOCALIZED_ACTION_NAME_SIZE, "Primary Button");
        (void)xrCreateAction(ctx->action_set, &aci, &ctx->act_primary_btn);

        // Suggest hardware interaction profile bindings BEFORE attaching action sets (OpenXR spec).
        nexus_openxr_suggest_bindings(ctx);

        XrSessionActionSetsAttachInfo attach;
        memset(&attach, 0, sizeof(attach));
        attach.type = XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO;
        attach.countActionSets = 1;
        attach.actionSets = &ctx->action_set;
        (void)xrAttachSessionActionSets(ctx->session, &attach);

        for (int h = 0; h < 2; ++h) {
            if (ctx->act_hand_pose == XR_NULL_HANDLE) continue;
            XrActionSpaceCreateInfo spci;
            memset(&spci, 0, sizeof(spci));
            spci.type = XR_TYPE_ACTION_SPACE_CREATE_INFO;
            spci.action = ctx->act_hand_pose;
            spci.subactionPath = ctx->hand_paths[h];
            spci.poseInActionSpace.orientation.w = 1.0f;
            (void)xrCreateActionSpace(ctx->session, &spci, &ctx->hand_spaces[h]);
        }
    }

    ctx->initialized = true;
    return true;
}

static inline void nexus_openxr_shutdown(NexusOpenXrContext *ctx) {
    if (!ctx || !ctx->initialized) return;
    nexus_openxr_destroy_handles(ctx);
}

static inline bool nexus_openxr_poll_events(NexusOpenXrContext *ctx) {
    if (!ctx || ctx->instance == XR_NULL_HANDLE) return false;
    XrEventDataBuffer ev;
    for (;;) {
        memset(&ev, 0, sizeof(ev));
        ev.type = XR_TYPE_EVENT_DATA_BUFFER;
        if (xrPollEvent(ctx->instance, &ev) != XR_SUCCESS) break;
        if (ev.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) {
            const XrEventDataSessionStateChanged *sc = (const XrEventDataSessionStateChanged *)&ev;
            ctx->session_state = sc->state;
            if (sc->state == XR_SESSION_STATE_READY) {
                XrSessionBeginInfo sbi;
                memset(&sbi, 0, sizeof(sbi));
                sbi.type = XR_TYPE_SESSION_BEGIN_INFO;
                sbi.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
                if (XR_SUCCEEDED(xrBeginSession(ctx->session, &sbi))) {
                    ctx->session_running = true;
                }
            } else if (sc->state == XR_SESSION_STATE_STOPPING) {
                if (ctx->session_running) {
                    (void)xrEndSession(ctx->session);
                    ctx->session_running = false;
                }
            } else if (sc->state == XR_SESSION_STATE_EXITING ||
                       sc->state == XR_SESSION_STATE_LOSS_PENDING) {
                ctx->session_running = false;
                ctx->exit_requested = true;
            }
        }
    }
    return ctx->session_running;
}

static inline void nexus_openxr_poll_hand(
    NexusOpenXrContext *ctx,
    int hand_idx,
    XrTime display_time,
    NexusOpenXrHand *out
) {
    memset(out, 0, sizeof(*out));
    out->rot[3] = 1.0f;
    if (!ctx->hand_spaces[hand_idx]) return;

    XrSpaceLocation loc;
    memset(&loc, 0, sizeof(loc));
    loc.type = XR_TYPE_SPACE_LOCATION;
    if (XR_SUCCEEDED(xrLocateSpace(ctx->hand_spaces[hand_idx], ctx->local_space, display_time, &loc))) {
        XrSpaceLocationFlags req = XR_SPACE_LOCATION_POSITION_VALID_BIT |
                                   XR_SPACE_LOCATION_ORIENTATION_VALID_BIT;
        if ((loc.locationFlags & req) == req) {
            out->active = true;
            out->pos[0] = loc.pose.position.x;
            out->pos[1] = loc.pose.position.y;
            out->pos[2] = loc.pose.position.z;
            out->rot[0] = loc.pose.orientation.x;
            out->rot[1] = loc.pose.orientation.y;
            out->rot[2] = loc.pose.orientation.z;
            out->rot[3] = loc.pose.orientation.w;
        }
    }

    XrActionStateGetInfo gi;
    memset(&gi, 0, sizeof(gi));
    gi.type = XR_TYPE_ACTION_STATE_GET_INFO;
    gi.subactionPath = ctx->hand_paths[hand_idx];

    XrActionStateFloat fs;
    memset(&fs, 0, sizeof(fs));
    fs.type = XR_TYPE_ACTION_STATE_FLOAT;

    if (ctx->act_trigger != XR_NULL_HANDLE) {
        gi.action = ctx->act_trigger;
        if (XR_SUCCEEDED(xrGetActionStateFloat(ctx->session, &gi, &fs)) && fs.isActive) {
            out->trigger = fs.currentState;
        }
    }
    if (ctx->act_grip != XR_NULL_HANDLE) {
        gi.action = ctx->act_grip;
        if (XR_SUCCEEDED(xrGetActionStateFloat(ctx->session, &gi, &fs)) && fs.isActive) {
            out->grip = fs.currentState;
        }
    }
    if (ctx->act_thumb_x != XR_NULL_HANDLE) {
        gi.action = ctx->act_thumb_x;
        if (XR_SUCCEEDED(xrGetActionStateFloat(ctx->session, &gi, &fs)) && fs.isActive) {
            out->thumbstick_x = fs.currentState;
        }
    }
    if (ctx->act_thumb_y != XR_NULL_HANDLE) {
        gi.action = ctx->act_thumb_y;
        if (XR_SUCCEEDED(xrGetActionStateFloat(ctx->session, &gi, &fs)) && fs.isActive) {
            out->thumbstick_y = fs.currentState;
        }
    }

    if (ctx->act_primary_btn != XR_NULL_HANDLE) {
        XrActionStateBoolean bs;
        memset(&bs, 0, sizeof(bs));
        bs.type = XR_TYPE_ACTION_STATE_BOOLEAN;
        gi.action = ctx->act_primary_btn;
        if (XR_SUCCEEDED(xrGetActionStateBoolean(ctx->session, &gi, &bs)) && bs.isActive) {
            out->primary_btn = bs.currentState != XR_FALSE;
        }
    }
}

static inline bool nexus_openxr_begin_frame(
    NexusOpenXrContext *ctx,
    float z_near,
    float z_far,
    NexusOpenXrFrame *out_frame
) {
    nexus_openxr_frame_reset(out_frame);
    if (!ctx || !ctx->initialized || !ctx->session_running) return false;

    XrFrameWaitInfo fwi;
    memset(&fwi, 0, sizeof(fwi));
    fwi.type = XR_TYPE_FRAME_WAIT_INFO;
    XrFrameState fst;
    memset(&fst, 0, sizeof(fst));
    fst.type = XR_TYPE_FRAME_STATE;
    if (XR_FAILED(xrWaitFrame(ctx->session, &fwi, &fst))) return false;

    XrFrameBeginInfo fbi;
    memset(&fbi, 0, sizeof(fbi));
    fbi.type = XR_TYPE_FRAME_BEGIN_INFO;
    if (XR_FAILED(xrBeginFrame(ctx->session, &fbi))) return false;

    ctx->frame_begun = true;
    ctx->last_display_time = fst.predictedDisplayTime;
    out_frame->active = true;
    out_frame->should_render = fst.shouldRender != XR_FALSE;
    out_frame->predicted_display_time = fst.predictedDisplayTime;

    // Sync controller actions only when session is FOCUSED (per OpenXR 1.1 spec).
    if (ctx->action_set != XR_NULL_HANDLE && ctx->session_state == XR_SESSION_STATE_FOCUSED) {
        XrActiveActionSet active_set;
        memset(&active_set, 0, sizeof(active_set));
        active_set.actionSet = ctx->action_set;
        XrActionsSyncInfo sync;
        memset(&sync, 0, sizeof(sync));
        sync.type = XR_TYPE_ACTIONS_SYNC_INFO;
        sync.countActiveActionSets = 1;
        sync.activeActionSets = &active_set;
        if (xrSyncActions(ctx->session, &sync) == XR_SUCCESS) {
            nexus_openxr_poll_hand(ctx, 0, fst.predictedDisplayTime, &out_frame->left_hand);
            nexus_openxr_poll_hand(ctx, 1, fst.predictedDisplayTime, &out_frame->right_hand);
        }
    }

    // Locate HMD head pose in local/stage space (verify valid flags before copying!).
    if (ctx->view_space != XR_NULL_HANDLE && ctx->local_space != XR_NULL_HANDLE) {
        XrSpaceLocation hmd_loc;
        memset(&hmd_loc, 0, sizeof(hmd_loc));
        hmd_loc.type = XR_TYPE_SPACE_LOCATION;
        if (XR_SUCCEEDED(xrLocateSpace(ctx->view_space, ctx->local_space, fst.predictedDisplayTime, &hmd_loc))) {
            XrSpaceLocationFlags req = XR_SPACE_LOCATION_POSITION_VALID_BIT |
                                       XR_SPACE_LOCATION_ORIENTATION_VALID_BIT;
            if ((hmd_loc.locationFlags & req) == req) {
                out_frame->head_pos[0] = hmd_loc.pose.position.x;
                out_frame->head_pos[1] = hmd_loc.pose.position.y;
                out_frame->head_pos[2] = hmd_loc.pose.position.z;
                out_frame->head_rot[0] = hmd_loc.pose.orientation.x;
                out_frame->head_rot[1] = hmd_loc.pose.orientation.y;
                out_frame->head_rot[2] = hmd_loc.pose.orientation.z;
                out_frame->head_rot[3] = hmd_loc.pose.orientation.w;
            }
        }
    }

    if (!out_frame->should_render) return true;

    // Locate stereo left & right XrView poses and acquire per-eye swapchain images.
    XrViewLocateInfo vli;
    memset(&vli, 0, sizeof(vli));
    vli.type = XR_TYPE_VIEW_LOCATE_INFO;
    vli.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
    vli.displayTime = fst.predictedDisplayTime;
    vli.space = ctx->local_space;
    XrViewState vstate;
    memset(&vstate, 0, sizeof(vstate));
    vstate.type = XR_TYPE_VIEW_STATE;
    memset(ctx->xr_views, 0, sizeof(ctx->xr_views));
    ctx->xr_views[0].type = XR_TYPE_VIEW;
    ctx->xr_views[1].type = XR_TYPE_VIEW;
    uint32_t vcnt = 0;
    if (XR_FAILED(xrLocateViews(ctx->session, &vli, &vstate, 2, &vcnt, ctx->xr_views))) {
        return true;
    }
    XrViewStateFlags vreq = XR_VIEW_STATE_POSITION_VALID_BIT | XR_VIEW_STATE_ORIENTATION_VALID_BIT;
    if ((vstate.viewStateFlags & vreq) != vreq) {
        return true;
    }
    if (vcnt > 2) vcnt = 2;
    out_frame->eye_count = vcnt;

    for (uint32_t i = 0; i < vcnt; ++i) {
        const XrView *v = &ctx->xr_views[i];
        NexusOpenXrEye *eye = &out_frame->eyes[i];
        eye->eye_pos[0] = v->pose.position.x;
        eye->eye_pos[1] = v->pose.position.y;
        eye->eye_pos[2] = v->pose.position.z;
        float q[4] = {
            v->pose.orientation.x, v->pose.orientation.y,
            v->pose.orientation.z, v->pose.orientation.w
        };
        nexus_openxr_view_from_pose(eye->eye_pos, q, eye->view);
        nexus_openxr_proj_from_fov(
            v->fov.angleLeft, v->fov.angleRight, v->fov.angleUp, v->fov.angleDown,
            z_near, z_far, eye->proj
        );
        eye->viewport_x = 0;
        eye->viewport_y = 0;
        eye->viewport_w = (int32_t)ctx->eye_w[i];
        eye->viewport_h = (int32_t)ctx->eye_h[i];

        ctx->acquired[i] = false;
        if (ctx->swapchains[i] != XR_NULL_HANDLE) {
            XrSwapchainImageAcquireInfo ai;
            memset(&ai, 0, sizeof(ai));
            ai.type = XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO;
            uint32_t img_idx = 0;
            if (XR_SUCCEEDED(xrAcquireSwapchainImage(ctx->swapchains[i], &ai, &img_idx))) {
                XrSwapchainImageWaitInfo wi;
                memset(&wi, 0, sizeof(wi));
                wi.type = XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO;
                wi.timeout = XR_INFINITE_DURATION;
                if (XR_SUCCEEDED(xrWaitSwapchainImage(ctx->swapchains[i], &wi))) {
                    ctx->acquired[i] = true;
                    eye->swapchain_image_idx = img_idx;
                    if (img_idx < ctx->swapchain_lengths[i]) {
                        eye->gl_swapchain_tex = ctx->swapchain_images[i][img_idx].image;
                    }
                } else {
                    XrSwapchainImageReleaseInfo ri;
                    memset(&ri, 0, sizeof(ri));
                    ri.type = XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO;
                    (void)xrReleaseSwapchainImage(ctx->swapchains[i], &ri);
                }
            }
        }
    }
    return true;
}

static inline void nexus_openxr_end_frame(
    NexusOpenXrContext *ctx,
    const NexusOpenXrFrame *frame
) {
    if (!ctx || !ctx->frame_begun) return;
    ctx->frame_begun = false;

    XrCompositionLayerProjectionView proj_views[2];
    memset(proj_views, 0, sizeof(proj_views));
    uint32_t submitted = 0;

    for (uint32_t i = 0; i < 2; ++i) {
        if (ctx->acquired[i] && ctx->swapchains[i] != XR_NULL_HANDLE) {
            XrSwapchainImageReleaseInfo ri;
            memset(&ri, 0, sizeof(ri));
            ri.type = XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO;
            (void)xrReleaseSwapchainImage(ctx->swapchains[i], &ri);
            ctx->acquired[i] = false;

            if (frame && frame->should_render && i < frame->eye_count) {
                proj_views[submitted].type = XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW;
                proj_views[submitted].pose = ctx->xr_views[i].pose;
                proj_views[submitted].fov = ctx->xr_views[i].fov;
                proj_views[submitted].subImage.swapchain = ctx->swapchains[i];
                proj_views[submitted].subImage.imageRect.offset.x = frame->eyes[i].viewport_x;
                proj_views[submitted].subImage.imageRect.offset.y = frame->eyes[i].viewport_y;
                proj_views[submitted].subImage.imageRect.extent.width = frame->eyes[i].viewport_w;
                proj_views[submitted].subImage.imageRect.extent.height = frame->eyes[i].viewport_h;
                submitted++;
            }
        }
    }

    XrCompositionLayerProjection layer;
    memset(&layer, 0, sizeof(layer));
    layer.type = XR_TYPE_COMPOSITION_LAYER_PROJECTION;
    layer.space = ctx->local_space;
    layer.viewCount = submitted;
    layer.views = proj_views;

    const XrCompositionLayerBaseHeader *layers[1] = {
        (const XrCompositionLayerBaseHeader *)&layer
    };
    XrFrameEndInfo fei;
    memset(&fei, 0, sizeof(fei));
    fei.type = XR_TYPE_FRAME_END_INFO;
    fei.displayTime = (frame && frame->predicted_display_time > 0)
        ? frame->predicted_display_time
        : ctx->last_display_time;
    fei.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
    fei.layerCount = (submitted == 2) ? 1 : 0;
    fei.layers = (submitted == 2) ? layers : NULL;
    (void)xrEndFrame(ctx->session, &fei);
}

#else // !NEXUS_ENABLE_OPENXR (Zero-dependency no-op fallback for standard Desktop GL builds)

typedef struct NexusOpenXrContext {
    bool initialized;
    bool session_running;
} NexusOpenXrContext;

static inline bool nexus_openxr_is_compiled(void) { return false; }

static inline bool nexus_openxr_init(
    NexusOpenXrContext *ctx,
    const char *app_name,
    void *gl_display,
    void *gl_drawable,
    void *gl_context
) {
    (void)app_name;
    (void)gl_display;
    (void)gl_drawable;
    (void)gl_context;
    if (ctx) {
        ctx->initialized = false;
        ctx->session_running = false;
    }
    return false;
}

static inline void nexus_openxr_shutdown(NexusOpenXrContext *ctx) {
    if (ctx) {
        ctx->initialized = false;
        ctx->session_running = false;
    }
}

static inline bool nexus_openxr_poll_events(NexusOpenXrContext *ctx) {
    (void)ctx;
    return false;
}

static inline bool nexus_openxr_begin_frame(
    NexusOpenXrContext *ctx,
    float z_near,
    float z_far,
    NexusOpenXrFrame *out_frame
) {
    (void)ctx;
    (void)z_near;
    (void)z_far;
    nexus_openxr_frame_reset(out_frame);
    return false;
}

static inline void nexus_openxr_end_frame(
    NexusOpenXrContext *ctx,
    const NexusOpenXrFrame *frame
) {
    (void)ctx;
    (void)frame;
}

#endif // NEXUS_ENABLE_OPENXR

#ifdef __cplusplus
}
#endif

#endif // NEXUS_OPENXR_BRIDGE_H
