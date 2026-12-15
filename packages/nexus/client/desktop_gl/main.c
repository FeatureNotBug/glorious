// Nexus Native GPU Desktop Host (`desktop_gl/main.c`):
// Thin SDL2 + OpenGL 3.3 Core native window/GPU/input shim driving the 100% unified
// pure-Glorious `NexusApp` + `WorldspaceUi` + `NexusDb` + `GbcVm` + `DesktopMcpServer`
// via `libnexus_core.so` (`native_gl_api.glorious`).
//
// Zero gameplay or UI logic lives here: every 3D panel, radial menu, script graph,
// wire, physics prop, VRM avatar, and MCP tool runs in the shared Glorious codebase.

#include <SDL2/SDL.h>
#include <GL/gl.h>
#include <GL/glext.h>
#include <ctype.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <unistd.h>

#include "native_persist.h"
#include "native_audio.h"
#include "native_ws.h"
#include "native_screen.h"
#ifdef NEXUS_ENABLE_OPENXR
#include <SDL2/SDL_syswm.h>
#include "openxr_bridge.h"
#endif

// =========================================================================
// 64-bit C-ABI from `packages/nexus/client/native_gl_api.glorious`
// =========================================================================

extern uintptr_t nexus_native_init(uint32_t w, uint32_t h, uintptr_t vrm_ptr, size_t vrm_len,
                                   uintptr_t room_ptr, size_t room_len,
                                   uintptr_t exe_dir_ptr, size_t exe_dir_len, int32_t offline);
extern void      nexus_native_destroy(uintptr_t ctx);
extern void      nexus_native_resize(uintptr_t ctx, uint32_t w, uint32_t h);
extern uint32_t  nexus_native_step(uintptr_t ctx, float dt, uint32_t keys, float dx, float dy,
                                   float wheel, uint32_t actions);
extern uint32_t  nexus_native_asset_epoch(uintptr_t ctx);
extern uint32_t  nexus_native_reset_epoch(uintptr_t ctx);

extern uint32_t  nexus_native_mesh_count(uintptr_t ctx);
extern uintptr_t nexus_native_mesh_vb_ptr(uintptr_t ctx, uint32_t idx);
extern size_t    nexus_native_mesh_vb_len(uintptr_t ctx, uint32_t idx);
extern uintptr_t nexus_native_mesh_ib_ptr(uintptr_t ctx, uint32_t idx);
extern size_t    nexus_native_mesh_ib_len(uintptr_t ctx, uint32_t idx);
extern uint32_t  nexus_native_mesh_index_count(uintptr_t ctx, uint32_t idx);
extern uint32_t  nexus_native_dirty_mesh_count(uintptr_t ctx);
extern int32_t   nexus_native_dirty_mesh_id(uintptr_t ctx, uint32_t idx);
extern void      nexus_native_clear_dirty_meshes(uintptr_t ctx);

extern uint32_t  nexus_native_texture_count(uintptr_t ctx);
extern uint32_t  nexus_native_texture_width(uintptr_t ctx, uint32_t idx);
extern uint32_t  nexus_native_texture_height(uintptr_t ctx, uint32_t idx);
extern uintptr_t nexus_native_texture_ptr(uintptr_t ctx, uint32_t idx);
extern size_t    nexus_native_texture_len(uintptr_t ctx, uint32_t idx);
extern uint32_t  nexus_native_dirty_tex_count(uintptr_t ctx);
extern int32_t   nexus_native_dirty_tex_id(uintptr_t ctx, uint32_t idx);
extern void      nexus_native_clear_dirty_textures(uintptr_t ctx);

extern uintptr_t nexus_native_materials_ptr(uintptr_t ctx);
extern size_t    nexus_native_materials_len(uintptr_t ctx);
extern int32_t   nexus_native_materials_dirty(uintptr_t ctx);

extern uintptr_t nexus_native_camera_ptr(uintptr_t ctx);
extern size_t    nexus_native_camera_len(uintptr_t ctx);
extern uintptr_t nexus_native_sky_ptr(uintptr_t ctx);
extern size_t    nexus_native_sky_len(uintptr_t ctx);
extern uintptr_t nexus_native_shadow_ptr(uintptr_t ctx);
extern size_t    nexus_native_shadow_len(uintptr_t ctx);
extern int32_t   nexus_native_mirror_active(uintptr_t ctx);
extern uintptr_t nexus_native_mirror_camera_ptr(uintptr_t ctx);
extern size_t    nexus_native_mirror_camera_len(uintptr_t ctx);
extern uintptr_t nexus_native_mirror_sky_ptr(uintptr_t ctx);
extern size_t    nexus_native_mirror_sky_len(uintptr_t ctx);
extern uintptr_t nexus_native_lights_ptr(uintptr_t ctx);
extern size_t    nexus_native_lights_len(uintptr_t ctx);
extern uintptr_t nexus_native_bones_ptr(uintptr_t ctx);
extern size_t    nexus_native_bones_len(uintptr_t ctx);
extern uintptr_t nexus_native_draws_ptr(uintptr_t ctx);
extern size_t    nexus_native_draws_len(uintptr_t ctx);
extern uintptr_t nexus_native_packets_ptr(uintptr_t ctx);
extern uint32_t  nexus_native_packet_count(uintptr_t ctx);
extern uintptr_t nexus_native_lines_ptr(uintptr_t ctx);
extern size_t    nexus_native_lines_len(uintptr_t ctx);
extern uint32_t  nexus_native_line_vertex_count(uintptr_t ctx);
extern uintptr_t nexus_native_particle_verts_ptr(uintptr_t ctx);
extern size_t    nexus_native_particle_verts_len(uintptr_t ctx);
extern uintptr_t nexus_native_particle_indices_ptr(uintptr_t ctx);
extern size_t    nexus_native_particle_indices_len(uintptr_t ctx);
extern uint32_t  nexus_native_particle_index_count(uintptr_t ctx);
extern int32_t   nexus_native_particle_tex_id(uintptr_t ctx);

extern int32_t   nexus_native_ws_ui_pointer_move(uintptr_t ctx, float nx, float ny);
extern int32_t   nexus_native_ws_ui_pointer_down(uintptr_t ctx, float nx, float ny, uint32_t button);
extern int32_t   nexus_native_ws_ui_pointer_up(uintptr_t ctx);
extern int32_t   nexus_native_ws_ui_wheel(uintptr_t ctx, float delta_y);
extern int32_t   nexus_native_ws_ui_key_down(uintptr_t ctx, uint32_t code, uint32_t ch, int32_t ctrl);
extern void      nexus_native_ws_ui_insert_text(uintptr_t ctx, uintptr_t ptr, size_t len);
extern void      nexus_native_ws_ui_set_open(uintptr_t ctx, uint32_t kind, int32_t open,
                                             uintptr_t ptr, size_t len);
extern int32_t   nexus_native_ws_ui_has_any_open(uintptr_t ctx);
extern int32_t   nexus_native_ws_ui_is_text_focused(uintptr_t ctx);
extern size_t    nexus_native_ws_ui_take_host_action(uintptr_t ctx);
extern uintptr_t nexus_native_out_buf_ptr(uintptr_t ctx);
extern size_t    nexus_native_out_buf_len(uintptr_t ctx);

extern void      nexus_native_set_tool(uintptr_t ctx, uint32_t tool_id);
extern void      nexus_native_set_emote(uintptr_t ctx, uint32_t emote_id);
extern void      nexus_native_set_gizmo(uintptr_t ctx, int32_t mode);
extern void      nexus_native_cycle_avatar(uintptr_t ctx, int32_t dir);
extern void      nexus_native_toggle_sit(uintptr_t ctx);
extern void      nexus_native_toggle_mirror(uintptr_t ctx);
extern float     nexus_native_fps(uintptr_t ctx);
extern uint32_t  nexus_native_mcp_port(uintptr_t ctx);
extern size_t    nexus_native_e2e_state_json(uintptr_t ctx);
extern size_t    nexus_native_archipelago_json(uintptr_t ctx);
extern size_t    nexus_native_take_room_switch(uintptr_t ctx);
extern int32_t   nexus_native_undo(uintptr_t ctx);
extern int32_t   nexus_native_redo(uintptr_t ctx);
extern void      nexus_native_mcp_poll(uintptr_t ctx);

// Multiplayer / Iroh Relay & PKARR
extern void      nexus_native_ws_ui_set_offline(uintptr_t ctx, int32_t off);
extern void      nexus_native_set_identity_seed(uintptr_t ctx, uintptr_t ptr, size_t len);
extern void      nexus_native_set_room(uintptr_t ctx, uintptr_t ptr, size_t len);
extern size_t    nexus_native_room_slug(uintptr_t ctx);
extern void      nexus_native_set_status_msg(uintptr_t ctx, uintptr_t ptr, size_t len);
extern void      nexus_native_relay_set_url(uintptr_t ctx, uintptr_t ptr, size_t len);
extern void      nexus_native_relay_set_protocol(uintptr_t ctx, uintptr_t ptr, size_t len);
extern int32_t   nexus_native_relay_on_ws_frame(uintptr_t ctx, uintptr_t ptr, size_t len);
extern uintptr_t nexus_native_relay_poll_tx_ptr(uintptr_t ctx);
extern size_t    nexus_native_relay_poll_tx_len(uintptr_t ctx);
extern void      nexus_native_relay_poll_tx_pop(uintptr_t ctx);
extern void      nexus_native_relay_keepalive(uintptr_t ctx);
extern void      nexus_native_relay_send_pose(uintptr_t ctx);
extern size_t    nexus_native_relay_poll_gone(uintptr_t ctx);
extern int32_t   nexus_native_relay_dial_host(uintptr_t ctx, uintptr_t ptr, size_t len);
extern int32_t   nexus_native_relay_connected(uintptr_t ctx);
extern size_t    nexus_native_relay_my_node_id(uintptr_t ctx);
extern uint32_t  nexus_native_relay_gossip_peer_count(uintptr_t ctx);
extern size_t    nexus_native_relay_gossip_peers_csv(uintptr_t ctx);
extern size_t    nexus_native_relay_status_json(uintptr_t ctx);
extern size_t    nexus_native_room_pkarr_url(uintptr_t ctx, uintptr_t ptr, size_t len);
extern size_t    nexus_native_encode_pkarr_payload(uintptr_t ctx, uint64_t ts_us, uint32_t ttl,
                                                   uintptr_t peers_ptr, size_t peers_len);
extern int32_t   nexus_native_verify_pkarr_payload(uintptr_t ctx, uintptr_t ptr, size_t len);
extern size_t    nexus_native_encode_archipelago_pkarr(uintptr_t ctx, uint64_t ts_us, uint32_t ttl,
                                                       uintptr_t peers_ptr, size_t peers_len);
extern int32_t   nexus_native_verify_archipelago_pkarr(uintptr_t ctx, uintptr_t ptr, size_t len);

// Disk Persistence (`NexusDb`)
extern size_t    nexus_native_db_export_snapshot(uintptr_t ctx);
extern size_t    nexus_native_db_import_snapshot(uintptr_t ctx, uintptr_t ptr, size_t len);
extern uint64_t  nexus_native_db_merkle_u64(uintptr_t ctx);
extern size_t    nexus_native_db_stats_json(uintptr_t ctx);

// File Drag-and-Drop & Peer-Streamed Assets
extern int32_t   nexus_native_load_vrm_bytes(uintptr_t ctx, uintptr_t ptr, size_t len,
                                             uintptr_t name_ptr, size_t name_len);
extern int32_t   nexus_native_load_glb_prop(uintptr_t ctx, uintptr_t ptr, size_t len,
                                            uintptr_t name_ptr, size_t name_len);
extern int32_t   nexus_native_import_world_bytes(uintptr_t ctx, uintptr_t ptr, size_t len);
extern int32_t   nexus_native_import_slot_bytes(uintptr_t ctx, uintptr_t ptr, size_t len);
extern int32_t   nexus_native_poll_incoming_asset(uintptr_t ctx);

// Live `#[gpu]` Shaders
extern size_t    nexus_native_shader_preset_source(uintptr_t ctx, uintptr_t ptr, size_t len);
extern int32_t   nexus_native_compile_live_shader(uintptr_t ctx, uintptr_t ptr, size_t len);
extern int32_t   nexus_native_poll_remote_shader(uintptr_t ctx);
extern int32_t   nexus_native_last_shader_mat_id(uintptr_t ctx);
extern int32_t   nexus_native_last_shader_has_alpha(uintptr_t ctx);

// Procedural Ambient, Spatial Audio, Mic Capture & Iroh Relay Spatial Voice
extern float     nexus_native_audio_ambient(uintptr_t ctx, uint32_t field);
extern float     nexus_native_audio_listener_field(uintptr_t ctx, uint32_t field);
extern uint32_t  nexus_native_audio_tone_count(uintptr_t ctx);
extern float     nexus_native_audio_tone_field(uintptr_t ctx, uint32_t idx, uint32_t field);
extern void      nexus_native_audio_clear_tones(uintptr_t ctx);
extern size_t    nexus_native_synth_footstep_pcm(uintptr_t ctx, uint32_t mat_id, uint32_t sr);
extern size_t    nexus_native_synth_chime_pcm(uintptr_t ctx, float freq_hz, uint32_t sr);
extern uintptr_t nexus_native_audio_buf_ptr(uintptr_t ctx);
extern void      nexus_native_set_mic_level(uintptr_t ctx, float rms);
extern size_t    nexus_native_push_voice_pcm(uintptr_t ctx, uintptr_t ptr, size_t len);
extern int32_t   nexus_native_inject_voice_packet(uintptr_t ctx, uintptr_t peer_hex_ptr,
                                                  size_t peer_hex_len, uintptr_t pkt_ptr,
                                                  size_t pkt_len);
extern size_t    nexus_native_poll_remote_voice(uintptr_t ctx);
extern float     nexus_native_remote_voice_meta(uintptr_t ctx, uint32_t field);
extern void      nexus_native_teleport(uintptr_t ctx, float x, float y, float z,
                                       float cam_yaw, float cam_pitch, float avatar_yaw);
extern size_t    nexus_native_mounted_worlds_json(uintptr_t ctx);

// OpenXR Stereo & 6DoF Hand Laser C-ABI
extern void      nexus_native_xr_set_active(uintptr_t ctx, int32_t active);
extern void      nexus_native_xr_set_pose(
                     uintptr_t ctx,
                     float hx, float hy, float hz, float hqx, float hqy, float hqz, float hqw,
                     float lx, float ly, float lz, float lqx, float lqy, float lqz, float lqw,
                     float ltrig, float lgrip, float ltx, float lty,
                     float rx, float ry, float rz, float rqx, float rqy, float rqz, float rqw,
                     float rtrig, float rgrip, float rtx, float rty, int32_t rbtn);
extern int32_t   nexus_native_xr_set_eye_view_proj(uintptr_t ctx, int32_t eye_idx,
                                                   uintptr_t view_ptr, uintptr_t proj_ptr);
extern int32_t   nexus_native_xr_pack_eye_cam(uintptr_t ctx, int32_t eye_idx);
extern int32_t   nexus_native_xr_step_hand_lasers(uintptr_t ctx);

// Sunken Lounge Cinema / Desktop Screen Share RGBA Texture Streaming
extern int32_t   nexus_native_set_cinema_rgba(uintptr_t ctx, uintptr_t ptr, uint32_t w, uint32_t h);
extern void      nexus_native_set_cinema_active(uintptr_t ctx, int32_t active);
extern int32_t   nexus_native_cinema_active(uintptr_t ctx);
extern uint32_t  nexus_native_cinema_frame_count(uintptr_t ctx);
extern uint32_t  nexus_native_take_cinema_action(uintptr_t ctx);

// Native x86_64 W^X JIT Cache & Execution (`nexus_script::gbc_jit`)
extern int64_t   nexus_native_jit_compile_and_run_gbc(uintptr_t ctx, uintptr_t gbc_ptr,
                                                      size_t gbc_len, uintptr_t fn_name_ptr,
                                                      size_t fn_name_len, int64_t fuel);
extern int64_t   nexus_native_jit_compile_source_and_run(uintptr_t ctx, uintptr_t src_ptr,
                                                         size_t src_len, uintptr_t fn_name_ptr,
                                                         size_t fn_name_len, int64_t fuel);
extern size_t    nexus_native_jit_stats_json(uintptr_t ctx);

// =========================================================================
// Constants (matching `native_gl_api.glorious` and `worldspace_ui.glorious`)
// =========================================================================

#define KEY_W            1u
#define KEY_S            2u
#define KEY_A            4u
#define KEY_D            8u
#define KEY_JUMP         16u
#define KEY_SPRINT       32u
#define KEY_CROUCH       64u
#define ACT_THROW        128u
#define ACT_SPAWN_PROP   256u
#define ACT_CYCLE_DEBUG  512u
#define ACT_TOGGLE_BOT   1024u
#define ACT_RESET        2048u
#define ACT_INTERACT     4096u
#define KEY_ROT_LEFT     8192u
#define KEY_ROT_RIGHT    16384u
#define KEY_PRIMARY_HELD 32768u

#define PACKET_WORDS          11u
#define UNIFORM_STRIDE        256u
#define MAT_MIRROR_FLAG       2u
#define MAT_WATER_FLAG        4u
#define MAT_DOUBLE_SIDED_FLAG 128u
#define MAT_ALPHA_BLEND_FLAG  512u
#define MAT_HIDE_IN_MAIN_FLAG 1024u
#define SHADOW_SIZE           1024
#define MIRROR_SIZE           1024

// Canonical evdev keycodes expected by `worldspace_ui.glorious`
#define WS_KEY_ESCAPE    1u
#define WS_KEY_BACKSPACE 14u
#define WS_KEY_TAB       15u
#define WS_KEY_I         23u
#define WS_KEY_ENTER     28u
#define WS_KEY_A         30u
#define WS_KEY_K         37u
#define WS_KEY_GRAVE     41u
#define WS_KEY_C         46u
#define WS_KEY_M         50u
#define WS_KEY_HOME      102u
#define WS_KEY_UP        103u
#define WS_KEY_LEFT      105u
#define WS_KEY_RIGHT     106u
#define WS_KEY_END       107u
#define WS_KEY_DOWN      108u
#define WS_KEY_DELETE    111u

// =========================================================================
// OpenGL 3.3 Core Procedure Loader via `SDL_GL_GetProcAddress`
// =========================================================================

#define GL_PROC_LIST(X) \
    X(PFNGLCREATESHADERPROC, glCreateShader) \
    X(PFNGLSHADERSOURCEPROC, glShaderSource) \
    X(PFNGLCOMPILESHADERPROC, glCompileShader) \
    X(PFNGLGETSHADERIVPROC, glGetShaderiv) \
    X(PFNGLGETSHADERINFOLOGPROC, glGetShaderInfoLog) \
    X(PFNGLDELETESHADERPROC, glDeleteShader) \
    X(PFNGLCREATEPROGRAMPROC, glCreateProgram) \
    X(PFNGLATTACHSHADERPROC, glAttachShader) \
    X(PFNGLLINKPROGRAMPROC, glLinkProgram) \
    X(PFNGLGETPROGRAMIVPROC, glGetProgramiv) \
    X(PFNGLGETPROGRAMINFOLOGPROC, glGetProgramInfoLog) \
    X(PFNGLUSEPROGRAMPROC, glUseProgram) \
    X(PFNGLDELETEPROGRAMPROC, glDeleteProgram) \
    X(PFNGLGETUNIFORMLOCATIONPROC, glGetUniformLocation) \
    X(PFNGLUNIFORM1IPROC, glUniform1i) \
    X(PFNGLUNIFORM1FPROC, glUniform1f) \
    X(PFNGLUNIFORM4FPROC, glUniform4f) \
    X(PFNGLGETUNIFORMBLOCKINDEXPROC, glGetUniformBlockIndex) \
    X(PFNGLUNIFORMBLOCKBINDINGPROC, glUniformBlockBinding) \
    X(PFNGLGENVERTEXARRAYSPROC, glGenVertexArrays) \
    X(PFNGLBINDVERTEXARRAYPROC, glBindVertexArray) \
    X(PFNGLDELETEVERTEXARRAYSPROC, glDeleteVertexArrays) \
    X(PFNGLGENBUFFERSPROC, glGenBuffers) \
    X(PFNGLBINDBUFFERPROC, glBindBuffer) \
    X(PFNGLDELETEBUFFERSPROC, glDeleteBuffers) \
    X(PFNGLBUFFERDATAPROC, glBufferData) \
    X(PFNGLBUFFERSUBDATAPROC, glBufferSubData) \
    X(PFNGLBINDBUFFERBASEPROC, glBindBufferBase) \
    X(PFNGLBINDBUFFERRANGEPROC, glBindBufferRange) \
    X(PFNGLENABLEVERTEXATTRIBARRAYPROC, glEnableVertexAttribArray) \
    X(PFNGLVERTEXATTRIBPOINTERPROC, glVertexAttribPointer) \
    X(PFNGLVERTEXATTRIBIPOINTERPROC, glVertexAttribIPointer) \
    X(PFNGLGENFRAMEBUFFERSPROC, glGenFramebuffers) \
    X(PFNGLBINDFRAMEBUFFERPROC, glBindFramebuffer) \
    X(PFNGLDELETEFRAMEBUFFERSPROC, glDeleteFramebuffers) \
    X(PFNGLFRAMEBUFFERTEXTURE2DPROC, glFramebufferTexture2D) \
    X(PFNGLGENRENDERBUFFERSPROC, glGenRenderbuffers) \
    X(PFNGLBINDRENDERBUFFERPROC, glBindRenderbuffer) \
    X(PFNGLRENDERBUFFERSTORAGEPROC, glRenderbufferStorage) \
    X(PFNGLFRAMEBUFFERRENDERBUFFERPROC, glFramebufferRenderbuffer) \
    X(PFNGLDRAWBUFFERSPROC, glDrawBuffers) \
    X(PFNGLACTIVETEXTUREPROC, glActiveTexture) \
    X(PFNGLGENERATEMIPMAPPROC, glGenerateMipmap) \
    X(PFNGLDRAWELEMENTSINSTANCEDPROC, glDrawElementsInstanced)

#define DECLARE_GL_PROC(type, name) static type p_##name = NULL;
GL_PROC_LIST(DECLARE_GL_PROC)
#undef DECLARE_GL_PROC

static int load_gl_procs(void) {
#define LOAD_GL_PROC(type, name) \
    p_##name = (type)SDL_GL_GetProcAddress(#name); \
    if (!p_##name) { fprintf(stderr, "Missing GL 3.3 proc: %s\n", #name); return 0; }
    GL_PROC_LIST(LOAD_GL_PROC)
#undef LOAD_GL_PROC
    return 1;
}

// =========================================================================
// OpenGL 3.3 Core GLSL Shaders (1:1 Parity with `docs/site/nexus/nexus.js`)
// =========================================================================

static const char *GL3_SHADOW_VS =
"#version 330 core\n"
"layout(std140) uniform ShadowUniforms {\n"
"  mat4 light_view_proj;\n"
"  vec4 params;\n"
"} u_shadow;\n"
"layout(std140) uniform DrawUniforms {\n"
"  mat4 model;\n"
"  mat4 normal_mat;\n"
"  uvec4 skin;\n"
"} u_draw;\n"
"layout(std140) uniform InstanceModels {\n"
"  mat4 models[64];\n"
"  mat4 normals[64];\n"
"} u_inst;\n"
"uniform int u_instanced;\n"
"uniform sampler2D u_bones;\n"
"layout(location = 0) in vec3 a_pos;\n"
"layout(location = 4) in uvec4 a_joints;\n"
"layout(location = 5) in vec4 a_weights;\n"
"mat4 fetchBone(uint joint) {\n"
"  uint j = min(joint, u_draw.skin.y - 1u);\n"
"  int row = int(u_draw.skin.x + j);\n"
"  return mat4(\n"
"    texelFetch(u_bones, ivec2(0, row), 0),\n"
"    texelFetch(u_bones, ivec2(1, row), 0),\n"
"    texelFetch(u_bones, ivec2(2, row), 0),\n"
"    texelFetch(u_bones, ivec2(3, row), 0));\n"
"}\n"
"mat4 skinMatrix(uvec4 joints, vec4 weights) {\n"
"  if (u_instanced != 0) return mat4(1.0);\n"
"  uint count = u_draw.skin.y;\n"
"  if (count == 0u) return mat4(1.0);\n"
"  vec4 valid = vec4(joints.x < count ? 1.0 : 0.0, joints.y < count ? 1.0 : 0.0,\n"
"                    joints.z < count ? 1.0 : 0.0, joints.w < count ? 1.0 : 0.0);\n"
"  vec4 w = max(weights, vec4(0.0)) * valid;\n"
"  float total = w.x + w.y + w.z + w.w;\n"
"  if (total < 0.000001) return mat4(1.0);\n"
"  vec4 nw = w / total;\n"
"  return fetchBone(joints.x) * nw.x + fetchBone(joints.y) * nw.y\n"
"       + fetchBone(joints.z) * nw.z + fetchBone(joints.w) * nw.w;\n"
"}\n"
"void main() {\n"
"  mat4 sm = skinMatrix(a_joints, a_weights);\n"
"  vec4 local_pos = sm * vec4(a_pos, 1.0);\n"
"  mat4 modelMat = (u_instanced != 0) ? u_inst.models[gl_InstanceID] : u_draw.model;\n"
"  vec4 world = modelMat * vec4(local_pos.xyz, 1.0);\n"
"  vec4 clip = u_shadow.light_view_proj * world;\n"
"  clip.z = clip.z * 2.0 - clip.w;\n"
"  gl_Position = clip;\n"
"}\n";

static const char *GL3_SHADOW_FS =
"#version 330 core\n"
"void main() {}\n";

static const char *GL3_MESH_VS =
"#version 330 core\n"
"layout(std140) uniform CameraUniforms {\n"
"  mat4 view_proj;\n"
"  mat4 view;\n"
"  vec4 eye;\n"
"  vec4 sun_dir;\n"
"  vec4 sun_color;\n"
"  vec4 ambient;\n"
"  vec4 ground;\n"
"  uvec4 counts;\n"
"  vec4 clip_plane;\n"
"  vec4 fog_color;\n"
"  vec4 fog_params;\n"
"} u_cam;\n"
"layout(std140) uniform MaterialUniforms {\n"
"  vec4 base_color;\n"
"  vec4 shade_color;\n"
"  vec4 rim_color;\n"
"  vec4 params;\n"
"  uvec4 flags;\n"
"  vec4 emissive;\n"
"  uvec4 extra_flags;\n"
"} u_mat;\n"
"layout(std140) uniform DrawUniforms {\n"
"  mat4 model;\n"
"  mat4 normal_mat;\n"
"  uvec4 skin;\n"
"} u_draw;\n"
"layout(std140) uniform SkyUniforms {\n"
"  mat4 inv_view_proj;\n"
"  vec4 zenith;\n"
"  vec4 horizon;\n"
"  vec4 ground;\n"
"  vec4 sun_dir;\n"
"  vec4 sun_color;\n"
"  vec4 cloud_params;\n"
"} u_sky;\n"
"layout(std140) uniform InstanceModels {\n"
"  mat4 models[64];\n"
"  mat4 normals[64];\n"
"} u_inst;\n"
"uniform int u_instanced;\n"
"uniform sampler2D u_bones;\n"
"layout(location = 0) in vec3 a_pos;\n"
"layout(location = 1) in vec3 a_normal;\n"
"layout(location = 2) in vec2 a_uv;\n"
"layout(location = 3) in vec4 a_color;\n"
"layout(location = 4) in uvec4 a_joints;\n"
"layout(location = 5) in vec4 a_weights;\n"
"out vec3 v_world_pos;\n"
"out vec3 v_world_normal;\n"
"out vec2 v_uv;\n"
"out vec4 v_color;\n"
"mat4 fetchBone(uint joint) {\n"
"  uint j = min(joint, u_draw.skin.y - 1u);\n"
"  int row = int(u_draw.skin.x + j);\n"
"  return mat4(\n"
"    texelFetch(u_bones, ivec2(0, row), 0),\n"
"    texelFetch(u_bones, ivec2(1, row), 0),\n"
"    texelFetch(u_bones, ivec2(2, row), 0),\n"
"    texelFetch(u_bones, ivec2(3, row), 0));\n"
"}\n"
"mat4 skinMatrix(uvec4 joints, vec4 weights) {\n"
"  if (u_instanced != 0) return mat4(1.0);\n"
"  uint count = u_draw.skin.y;\n"
"  if (count == 0u) return mat4(1.0);\n"
"  vec4 valid = vec4(joints.x < count ? 1.0 : 0.0, joints.y < count ? 1.0 : 0.0,\n"
"                    joints.z < count ? 1.0 : 0.0, joints.w < count ? 1.0 : 0.0);\n"
"  vec4 w = max(weights, vec4(0.0)) * valid;\n"
"  float total = w.x + w.y + w.z + w.w;\n"
"  if (total < 0.000001) return mat4(1.0);\n"
"  vec4 nw = w / total;\n"
"  return fetchBone(joints.x) * nw.x + fetchBone(joints.y) * nw.y\n"
"       + fetchBone(joints.z) * nw.z + fetchBone(joints.w) * nw.w;\n"
"}\n"
"void main() {\n"
"  mat4 sm = skinMatrix(a_joints, a_weights);\n"
"  vec4 local_pos = sm * vec4(a_pos, 1.0);\n"
"  vec3 local_nrm = (sm * vec4(a_normal, 0.0)).xyz;\n"
"  mat4 modelMat = (u_instanced != 0) ? u_inst.models[gl_InstanceID] : u_draw.model;\n"
"  mat4 normMat  = (u_instanced != 0) ? u_inst.normals[gl_InstanceID] : u_draw.normal_mat;\n"
"  vec4 world = modelMat * vec4(local_pos.xyz, 1.0);\n"
"  if ((u_mat.extra_flags.x & 32u) != 0u) {\n"
"    float t = u_sky.cloud_params.y;\n"
"    float phase = world.x * 0.75 + world.z * 0.65 + t * 1.8;\n"
"    float gust = sin(phase) * 0.055 + cos(phase * 1.9 + world.y) * 0.025;\n"
"    float swayW = clamp((world.y - 0.5) * 0.25, 0.0, 1.0);\n"
"    world.x += gust * swayW;\n"
"    world.z += cos(phase * 0.85) * 0.035 * swayW;\n"
"  }\n"
"  vec4 clip = u_cam.view_proj * world;\n"
"  clip.z = clip.z * 2.0 - clip.w;\n"
"  gl_Position = clip;\n"
"  v_world_pos = world.xyz;\n"
"  vec3 wn = (normMat * vec4(local_nrm, 0.0)).xyz;\n"
"  v_world_normal = length(wn) > 0.00001 ? normalize(wn) : vec3(0.0, 1.0, 0.0);\n"
"  v_uv = a_uv;\n"
"  v_color = a_color;\n"
"}\n";

static const char *GL3_MESH_FS =
"#version 330 core\n"
"layout(std140) uniform CameraUniforms {\n"
"  mat4 view_proj;\n"
"  mat4 view;\n"
"  vec4 eye;\n"
"  vec4 sun_dir;\n"
"  vec4 sun_color;\n"
"  vec4 ambient;\n"
"  vec4 ground;\n"
"  uvec4 counts;\n"
"  vec4 clip_plane;\n"
"  vec4 fog_color;\n"
"  vec4 fog_params;\n"
"} u_cam;\n"
"layout(std140) uniform MaterialUniforms {\n"
"  vec4 base_color;\n"
"  vec4 shade_color;\n"
"  vec4 rim_color;\n"
"  vec4 params;\n"
"  uvec4 flags;\n"
"  vec4 emissive;\n"
"  uvec4 extra_flags;\n"
"} u_mat;\n"
"layout(std140) uniform SkyUniforms {\n"
"  mat4 inv_view_proj;\n"
"  vec4 zenith;\n"
"  vec4 horizon;\n"
"  vec4 ground;\n"
"  vec4 sun_dir;\n"
"  vec4 sun_color;\n"
"  vec4 cloud_params;\n"
"} u_sky;\n"
"layout(std140) uniform ShadowUniforms {\n"
"  mat4 light_view_proj;\n"
"  vec4 params;\n"
"} u_shadow;\n"
"struct PointLightGpu { vec4 position_range; vec4 color_intensity; };\n"
"layout(std140) uniform PointLights { PointLightGpu lights[16]; } u_lights;\n"
"uniform sampler2D u_base_tex;\n"
"uniform sampler2DShadow u_shadow_map;\n"
"uniform float u_apply_tonemap;\n"
"in vec3 v_world_pos;\n"
"in vec3 v_world_normal;\n"
"in vec2 v_uv;\n"
"in vec4 v_color;\n"
"out vec4 frag_color;\n"
"float toonStep(float x) { float f = max(u_mat.params.z, 0.02); return smoothstep(-f, f, x); }\n"
"vec3 acesFilmic(vec3 x) { return clamp((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14), 0.0, 1.0); }\n"
"float fragHash(vec2 p) { return fract(sin(dot(p, vec2(127.1, 311.7))) * 43758.5453123); }\n"
"float fragNoise(vec2 p) {\n"
"  vec2 i = floor(p); vec2 f = fract(p); vec2 u = f * f * (3.0 - 2.0 * f);\n"
"  return mix(mix(fragHash(i), fragHash(i + vec2(1.0, 0.0)), u.x),\n"
"             mix(fragHash(i + vec2(0.0, 1.0)), fragHash(i + vec2(1.0, 1.0)), u.x), u.y);\n"
"}\n"
"float fragFbm(vec2 p) {\n"
"  float v = 0.0; float amp = 0.5; vec2 q = p;\n"
"  for (int i = 0; i < 4; i++) { v += amp * fragNoise(q); q = q * 2.03 + vec2(11.7, -5.3); amp *= 0.5; }\n"
"  return v;\n"
"}\n"
"float ggxSpecular(vec3 n, vec3 l, vec3 v, float rough, float f0) {\n"
"  float ndl = dot(n, l); if (ndl <= 0.0) return 0.0;\n"
"  float ndv = max(dot(n, v), 0.001); vec3 h = normalize(l + v);\n"
"  float ndh = clamp(dot(n, h), 0.0, 1.0); float vdh = clamp(dot(v, h), 0.0, 1.0);\n"
"  float a = rough * rough; float a2 = a * a;\n"
"  float denom = ndh * ndh * (a2 - 1.0) + 1.0;\n"
"  float dGgx = a2 / (3.14159265 * denom * denom + 0.0001);\n"
"  float fres = f0 + (1.0 - f0) * pow(1.0 - vdh, 5.0);\n"
"  float vis = 1.0 / (4.0 * ndl * ndv + 0.12);\n"
"  return clamp(dGgx * fres * vis * ndl, 0.0, 3.5);\n"
"}\n"
"vec3 evalTerrainAlbedo(vec3 worldPos, vec3 n, vec3 vertCol) {\n"
"  float slope = clamp(1.0 - n.y, 0.0, 1.0);\n"
"  float macroN = fragFbm(worldPos.xz * 0.042);\n"
"  float detailN = fragFbm(worldPos.xz * 0.26 + vec2(5.1, -3.7));\n"
"  float microN = fragNoise(worldPos.xz * 1.35 + vec2(-2.4, 8.3));\n"
"  float blade = 0.5 + 0.5 * sin(worldPos.x * 3.8 + detailN * 5.2) * cos(worldPos.z * 3.5 - microN * 2.1);\n"
"  vec3 albedo = mix(vec3(0.20, 0.42, 0.16), vec3(0.46, 0.62, 0.24), smoothstep(0.28, 0.72, macroN));\n"
"  albedo = mix(albedo, vec3(0.28, 0.52, 0.25), detailN * 0.45 + blade * 0.18);\n"
"  albedo *= (0.88 + 0.24 * microN);\n"
"  float shoreT = 1.0 - smoothstep(-1.75, -0.45, worldPos.y + (detailN - 0.5) * 0.30);\n"
"  albedo = mix(albedo, vec3(0.84, 0.76, 0.57) + vec3(0.10, 0.08, 0.06) * (detailN - 0.5), shoreT);\n"
"  float strata = 0.5 + 0.5 * sin(worldPos.y * 2.8 + macroN * 3.5);\n"
"  vec3 cliff = mix(vec3(0.42, 0.39, 0.35), vec3(0.68, 0.61, 0.52), strata * 0.65 + detailN * 0.35);\n"
"  albedo = mix(albedo, cliff, smoothstep(0.15, 0.40, slope));\n"
"  float peakT = smoothstep(9.5, 18.5, worldPos.y + (macroN - 0.5) * 2.5);\n"
"  albedo = mix(albedo, vec3(0.76, 0.76, 0.78), peakT * 0.72);\n"
"  float snowT = smoothstep(18.5, 24.5, worldPos.y) * smoothstep(0.55, 0.82, n.y);\n"
"  albedo = mix(albedo, vec3(0.93, 0.95, 0.98), snowT);\n"
"  return mix(albedo, vertCol, 0.26);\n"
"}\n"
"vec3 evalSkyReflection(vec3 dir) {\n"
"  float e = clamp(dir.y, 0.0, 1.0);\n"
"  vec3 midSky = mix(u_sky.horizon.rgb, u_sky.zenith.rgb, 0.50);\n"
"  vec3 c = mix(mix(u_sky.horizon.rgb, midSky, smoothstep(0.0, 0.28, e)), u_sky.zenith.rgb, smoothstep(0.18, 0.88, e));\n"
"  vec3 sdir = normalize(u_sky.sun_dir.xyz);\n"
"  float cs = clamp(dot(dir, sdir), 0.0, 1.0);\n"
"  c += u_sky.sun_color.rgb * (pow(cs, 6.0) * 0.45 + pow(cs, 64.0) * 1.4);\n"
"  return c;\n"
"}\n"
"const vec2 POISSON_DISK[16] = vec2[16](\n"
"  vec2(-0.94201624, -0.39906216), vec2(0.94558609, -0.76890725),\n"
"  vec2(-0.09418410, -0.92938870), vec2(0.34495938, 0.29387760),\n"
"  vec2(-0.91588581, 0.45771432), vec2(-0.81544232, -0.87912464),\n"
"  vec2(-0.38277543, 0.27676845), vec2(0.97484398, 0.75648379),\n"
"  vec2(0.44323325, -0.97511554), vec2(0.53742981, -0.47373420),\n"
"  vec2(-0.26496911, -0.41893023), vec2(0.79197514, 0.19090188),\n"
"  vec2(-0.24188840, 0.99706507), vec2(-0.81409955, 0.91437590),\n"
"  vec2(0.19984126, 0.78641367), vec2(0.14383161, -0.14100790));\n"
"float sampleShadowPcf(vec3 worldPos, vec3 worldNormal) {\n"
"  if (u_shadow.params.w < 0.5) return 1.0;\n"
"  vec3 l = normalize(u_cam.sun_dir.xyz);\n"
"  float slopeBias = clamp(1.0 - clamp(dot(worldNormal, l), 0.0, 1.0), 0.0, 1.0);\n"
"  vec3 offsetPos = worldPos + worldNormal * (0.025 + slopeBias * 0.055);\n"
"  vec4 lp = u_shadow.light_view_proj * vec4(offsetPos, 1.0);\n"
"  vec3 ndc = lp.xyz / max(lp.w, 0.00001);\n"
"  vec2 uv = ndc.xy * 0.5 + 0.5;\n"
"  if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0 || ndc.z < 0.0 || ndc.z > 1.0) return 1.0;\n"
"  float refZ = ndc.z - u_shadow.params.x * (1.0 + slopeBias * 1.5);\n"
"  float radius = u_shadow.params.y * 2.2;\n"
"  float ang = fragHash(floor(worldPos.xz * 12.0)) * 6.2831853;\n"
"  float sa = sin(ang); float ca = cos(ang); float vis = 0.0;\n"
"  for (int k = 0; k < 16; k++) {\n"
"    vec2 p = POISSON_DISK[k];\n"
"    vec2 rot = vec2(p.x * ca - p.y * sa, p.x * sa + p.y * ca) * radius;\n"
"    vis += texture(u_shadow_map, vec3(uv + rot, refZ));\n"
"  }\n"
"  return mix(1.0 - u_shadow.params.z, 1.0, vis / 16.0);\n"
"}\n"
"// Derivative-adaptive 3D UI crisp text helper (matching nexus_render::shaders::ui_crisp_glsl_330_helper).\n"
"vec4 ui_crisp_sample_fw(sampler2D tex, vec2 uv, vec2 uvFw) {\n"
"  vec2 tdim = vec2(textureSize(tex, 0));\n"
"  vec2 invT = vec2(1.0) / max(tdim, vec2(1.0));\n"
"  vec2 footprint = max(uvFw * tdim, vec2(0.0001));\n"
"  float pxScale = max(footprint.x, footprint.y);\n"
"  vec2 tc = uv * tdim;\n"
"  vec2 aaFw = clamp(footprint, vec2(0.08), vec2(1.0));\n"
"  vec2 f = fract(tc) - vec2(0.5);\n"
"  vec2 sub = clamp(f / aaFw, vec2(-0.5), vec2(0.5));\n"
"  vec2 smoothSub = smoothstep(vec2(-0.5), vec2(0.5), sub) - vec2(0.5);\n"
"  float snapBlend = 1.0 - smoothstep(0.85, 1.65, pxScale);\n"
"  vec2 snapped = floor(tc) + vec2(0.5) + mix(f, smoothSub, snapBlend);\n"
"  vec2 u = clamp(snapped * invT, vec2(0.0), vec2(1.0));\n"
"  vec2 tap = invT * clamp(pxScale * 0.55, 0.65, 1.25);\n"
"  vec4 c0 = textureLod(tex, u, 0.0);\n"
"  vec4 sN = textureLod(tex, clamp(u + vec2(0.0, -tap.y), vec2(0.0), vec2(1.0)), 0.0);\n"
"  vec4 sS = textureLod(tex, clamp(u + vec2(0.0, tap.y), vec2(0.0), vec2(1.0)), 0.0);\n"
"  vec4 sW = textureLod(tex, clamp(u + vec2(-tap.x, 0.0), vec2(0.0), vec2(1.0)), 0.0);\n"
"  vec4 sE = textureLod(tex, clamp(u + vec2(tap.x, 0.0), vec2(0.0), vec2(1.0)), 0.0);\n"
"  vec3 avg = (sN.rgb + sS.rgb + sW.rgb + sE.rgb) * 0.25;\n"
"  vec3 mn = min(c0.rgb, min(min(sN.rgb, sS.rgb), min(sW.rgb, sE.rgb)));\n"
"  vec3 mx = max(c0.rgb, max(max(sN.rgb, sS.rgb), max(sW.rgb, sE.rgb)));\n"
"  float closeGain = smoothstep(0.10, 0.45, pxScale);\n"
"  float farFade = 1.0 - smoothstep(1.50, 3.50, pxScale);\n"
"  float sharpW = mix(0.14, 0.42, closeGain * farFade);\n"
"  float contrast = clamp(dot(mx - mn, vec3(0.3333)) * 2.5, 0.0, 1.0);\n"
"  vec3 sharpRgb = clamp(c0.rgb + (c0.rgb - avg) * (sharpW * contrast), mn, mx);\n"
"  float aMin = min(c0.a, min(min(sN.a, sS.a), min(sW.a, sE.a)));\n"
"  float aMax = max(c0.a, max(max(sN.a, sS.a), max(sW.a, sE.a)));\n"
"  float aAvg = (sN.a + sS.a + sW.a + sE.a) * 0.25;\n"
"  float aCas = clamp(c0.a + (c0.a - aAvg) * (sharpW * 0.85), aMin, aMax);\n"
"  float aEdge = smoothstep(0.15, 0.55, aMax - aMin) * (1.0 - smoothstep(0.85, 1.85, pxScale));\n"
"  float aaBand = clamp(pxScale * 0.35, 0.06, 0.45);\n"
"  float aSdf = smoothstep(0.5 - aaBand, 0.5 + aaBand, aCas);\n"
"  return vec4(sharpRgb, mix(aCas, aSdf, aEdge));\n"
"}\n"
"void main() {\n"
"  vec2 uvFw = fwidth(v_uv);\n"
"  if (dot(u_cam.clip_plane.xyz, u_cam.clip_plane.xyz) > 0.0001) {\n"
"    if (dot(v_world_pos, u_cam.clip_plane.xyz) + u_cam.clip_plane.w < 0.0) discard;\n"
"  }\n"
"  uint mflags = u_mat.extra_flags.x;\n"
"  vec2 sampleUv = v_uv;\n"
"  if ((mflags & 2u) != 0u) {\n"
"    vec4 mp = u_cam.view_proj * vec4(v_world_pos, 1.0);\n"
"    vec2 mndc = mp.xy / max(mp.w, 0.00001);\n"
"    sampleUv = clamp(mndc * 0.5 + 0.5, vec2(0.0), vec2(1.0));\n"
"  }\n"
"  bool isUiPanel = (mflags & 8u) != 0u;\n"
"  vec4 texel = (isUiPanel && u_mat.flags.x != 0u) ? ui_crisp_sample_fw(u_base_tex, sampleUv, uvFw) : texture(u_base_tex, sampleUv);\n"
"  vec4 tex = (u_mat.flags.x != 0u || (mflags & 2u) != 0u) ? texel : vec4(1.0);\n"
"  vec4 surface = tex * v_color;\n"
"  vec4 base = u_mat.base_color * surface;\n"
"  if ((mflags & 256u) != 0u && base.a < u_mat.params.w) discard;\n"
"  vec3 emissiveAdd = u_mat.emissive.rgb * u_mat.emissive.w;\n"
"  float outA = (mflags & 512u) != 0u ? base.a : 1.0;\n"
"  if (u_mat.flags.w != 0u || (mflags & 1u) != 0u) {\n"
"    vec3 unlitCol = base.rgb + emissiveAdd;\n"
"    if (isUiPanel) {\n"
"      frag_color = vec4(clamp(unlitCol, 0.0, 1.0), outA);\n"
"      return;\n"
"    }\n"
"    frag_color = vec4(u_apply_tonemap > 0.5 ? acesFilmic(unlitCol) : unlitCol, outA);\n"
"    return;\n"
"  }\n"
"  vec4 shade = u_mat.shade_color * surface;\n"
"  vec3 n = normalize(v_world_normal);\n"
"  bool isMirrorCam = dot(u_cam.clip_plane.xyz, u_cam.clip_plane.xyz) > 0.0001;\n"
"  bool isFront = isMirrorCam ? !gl_FrontFacing : gl_FrontFacing;\n"
"  if (!isFront) n = -n;\n"
"  vec3 l = normalize(u_cam.sun_dir.xyz);\n"
"  vec3 viewVec = u_cam.eye.xyz - v_world_pos;\n"
"  float camDist = length(viewVec);\n"
"  vec3 viewDir = viewVec / max(camDist, 0.00001);\n"
"  vec3 sunRgb = u_cam.sun_color.rgb * u_cam.sun_dir.w;\n"
"  float shadowVis = sampleShadowPcf(v_world_pos, n);\n"
"  if ((mflags & 16u) != 0u) base = vec4(evalTerrainAlbedo(v_world_pos, n, v_color.rgb), base.a);\n"
"  vec3 color = vec3(0.0);\n"
"  if ((mflags & 2u) != 0u) {\n"
"    float ndvM = clamp(dot(n, viewDir), 0.0, 1.0);\n"
"    float edgeFres = pow(1.0 - ndvM, 4.0) * 0.14;\n"
"    color = tex.rgb * vec3(0.95, 0.97, 1.0) + vec3(0.82, 0.90, 1.0) * edgeFres;\n"
"  } else if ((mflags & 4u) != 0u) {\n"
"    float t = u_sky.cloud_params.y;\n"
"    float wx = sin(v_world_pos.x * 1.45 + v_world_pos.z * 0.95 + t * 1.35) * 0.045\n"
"             + cos(v_world_pos.x * 3.10 - v_world_pos.z * 2.40 - t * 1.85) * 0.022;\n"
"    float wz = cos(v_world_pos.z * 1.65 - v_world_pos.x * 0.85 - t * 1.10) * 0.045\n"
"             + sin(v_world_pos.z * 3.40 + v_world_pos.x * 2.10 + t * 1.60) * 0.022;\n"
"    vec3 nw = normalize(vec3(n.x + wx, n.y, n.z + wz));\n"
"    float ndv = clamp(dot(nw, viewDir), 0.0, 1.0);\n"
"    float fres = clamp(0.05 + 0.95 * pow(1.0 - ndv, 4.0), 0.05, 0.92);\n"
"    vec3 reflD = normalize(reflect(-viewDir, nw));\n"
"    vec3 skyR = evalSkyReflection(vec3(reflD.x, max(reflD.y, 0.02), reflD.z));\n"
"    float depthT = smoothstep(3.0, 42.0, camDist);\n"
"    vec3 body = mix(vec3(0.10, 0.52, 0.58), vec3(0.05, 0.19, 0.36), depthT) * (0.78 + 0.36 * base.g);\n"
"    color = mix(body, skyR, fres * 0.80);\n"
"    float glint = (ggxSpecular(nw, l, viewDir, 0.16, 0.04) * 0.55\n"
"                 + ggxSpecular(nw, l, viewDir, 0.055, 0.06) * 1.05) * shadowVis;\n"
"    color += sunRgb * glint;\n"
"    float edgeR = length(v_world_pos.xz - vec2(0.0, 16.5));\n"
"    float foamW = 0.5 + 0.5 * sin(edgeR * 3.8 - t * 2.1);\n"
"    float foam = smoothstep(9.0, 12.2, edgeR) * (1.0 - smoothstep(12.2, 14.0, edgeR))\n"
"               * smoothstep(0.55, 0.92, foamW) * 0.42;\n"
"    color = mix(color, vec3(0.95, 0.96, 0.98), foam);\n"
"  } else if ((mflags & 32u) != 0u) {\n"
"    float ndl = dot(n, l);\n"
"    float wrapNdl = clamp((ndl + 0.35) / 1.35, 0.0, 1.0);\n"
"    float litT = smoothstep(0.10, 0.65, wrapNdl) * (0.35 + 0.65 * shadowVis);\n"
"    vec3 hemi = mix(u_cam.ground.rgb, u_cam.ambient.rgb, n.y * 0.5 + 0.5);\n"
"    float backDot = clamp(dot(viewDir, -l), 0.0, 1.0);\n"
"    float sss = pow(backDot, 2.5) * (0.45 + 0.55 * clamp(1.0 - ndl, 0.0, 1.0)) * 0.48 * shadowVis;\n"
"    color = mix(shade.rgb, base.rgb, litT) * sunRgb\n"
"          + base.rgb * sunRgb * vec3(1.18, 1.12, 0.72) * sss\n"
"          + base.rgb * hemi * (u_cam.ambient.w * 0.92);\n"
"  } else if (u_mat.flags.z != 0u || (mflags & 64u) != 0u) {\n"
"    float ndl = dot(n, l);\n"
"    float litT = toonStep(ndl + u_mat.params.y) * (0.32 + 0.68 * shadowVis);\n"
"    vec3 hemi = mix(u_cam.ground.rgb, u_cam.ambient.rgb, n.y * 0.5 + 0.5);\n"
"    color = mix(shade.rgb, base.rgb, litT) * (sunRgb * 0.72) + base.rgb * hemi * (u_cam.ambient.w * 0.78);\n"
"  } else {\n"
"    float ndl = dot(n, l); float ndlC = clamp(ndl, 0.0, 1.0) * shadowVis;\n"
"    bool isTerr = (mflags & 16u) != 0u;\n"
"    float rough = isTerr ? 0.84 : 0.40; float specMul = isTerr ? 0.14 : 0.36;\n"
"    float spec = ggxSpecular(n, l, viewDir, rough, 0.04) * specMul * shadowVis;\n"
"    vec3 hemi = mix(u_cam.ground.rgb, u_cam.ambient.rgb, n.y * 0.5 + 0.5);\n"
"    float glaze = isTerr ? 0.0 : pow(1.0 - clamp(dot(n, viewDir), 0.0, 1.0), 4.2) * 0.08 * clamp(n.y * 0.5 + 0.5, 0.0, 1.0);\n"
"    color = base.rgb * sunRgb * ndlC + sunRgb * spec + base.rgb * hemi * u_cam.ambient.w + u_cam.ambient.rgb * glaze;\n"
"  }\n"
"  uint lightCount = min(u_cam.counts.x, 16u);\n"
"  for (uint i = 0u; i < lightCount; i++) {\n"
"    PointLightGpu pl = u_lights.lights[i];\n"
"    vec3 d = pl.position_range.xyz - v_world_pos;\n"
"    float dist = length(d); float rng = pl.position_range.w;\n"
"    if (dist < rng && dist > 0.00001) {\n"
"      float falloff = 1.0 - dist / rng;\n"
"      float att = falloff * falloff * pl.color_intensity.w;\n"
"      float pndl = dot(n, d / dist);\n"
"      float term = (u_mat.flags.z != 0u || (mflags & 64u) != 0u) ? toonStep(pndl) : clamp(pndl, 0.0, 1.0);\n"
"      color += base.rgb * pl.color_intensity.rgb * (att * term);\n"
"    }\n"
"  }\n"
"  if (u_mat.params.x > 0.0) {\n"
"    float rim = pow(1.0 - clamp(dot(n, viewDir), 0.0, 1.0), u_mat.params.x) * u_mat.rim_color.a;\n"
"    color += u_mat.rim_color.rgb * rim;\n"
"  }\n"
"  color += emissiveAdd;\n"
"  if (u_cam.fog_color.w > 0.0001) {\n"
"    float fogD = max(camDist - u_cam.fog_params.x, 0.0);\n"
"    float fogT = 1.0 - exp(-fogD * u_cam.fog_color.w);\n"
"    float sunSc = pow(clamp(dot(-viewDir, l), 0.0, 1.0), 4.0) * 0.35;\n"
"    vec3 aerial = mix(u_cam.fog_color.rgb, u_cam.sun_color.rgb * vec3(1.0, 0.92, 0.80), sunSc);\n"
"    color = mix(color, aerial, clamp(fogT, 0.0, 0.92));\n"
"  }\n"
"  frag_color = vec4(u_apply_tonemap > 0.5 ? acesFilmic(color) : color, outA);\n"
"}\n";

static const char *GL3_SKY_VS =
"#version 330 core\n"
"out vec2 v_ndc;\n"
"void main() {\n"
"  float x = float((gl_VertexID << 1) & 2) * 2.0 - 1.0;\n"
"  float y = float(gl_VertexID & 2) * 2.0 - 1.0;\n"
"  gl_Position = vec4(x, y, 1.0, 1.0);\n"
"  v_ndc = vec2(x, y);\n"
"}\n";

static const char *GL3_SKY_FS =
"#version 330 core\n"
"layout(std140) uniform SkyUniforms {\n"
"  mat4 inv_view_proj; vec4 zenith; vec4 horizon; vec4 ground;\n"
"  vec4 sun_dir; vec4 sun_color; vec4 cloud_params;\n"
"} u_sky;\n"
"uniform float u_apply_tonemap;\n"
"in vec2 v_ndc;\n"
"out vec4 frag_color;\n"
"float skyHash(vec2 p) { return fract(sin(dot(p, vec2(127.1, 311.7))) * 43758.5453123); }\n"
"float skyNoise(vec2 p) {\n"
"  vec2 i = floor(p); vec2 f = fract(p); vec2 u = f * f * (3.0 - 2.0 * f);\n"
"  return mix(mix(skyHash(i), skyHash(i + vec2(1.0, 0.0)), u.x),\n"
"             mix(skyHash(i + vec2(0.0, 1.0)), skyHash(i + vec2(1.0, 1.0)), u.x), u.y);\n"
"}\n"
"float skyFbm(vec2 p) {\n"
"  float v = 0.0; float amp = 0.5; vec2 q = p;\n"
"  for (int i = 0; i < 4; i++) { v += amp * skyNoise(q); q = q * 2.03 + vec2(11.7, -5.3); amp *= 0.5; }\n"
"  return v;\n"
"}\n"
"vec3 acesSky(vec3 x) { return clamp((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14), 0.0, 1.0); }\n"
"void main() {\n"
"  vec4 nearH = u_sky.inv_view_proj * vec4(v_ndc.x, v_ndc.y, 0.0, 1.0);\n"
"  vec4 farH = u_sky.inv_view_proj * vec4(v_ndc.x, v_ndc.y, 1.0, 1.0);\n"
"  vec3 dir = normalize(farH.xyz / farH.w - nearH.xyz / nearH.w);\n"
"  float e = clamp(dir.y, -1.0, 1.0);\n"
"  vec3 c;\n"
"  if (e >= 0.0) {\n"
"    vec3 midSky = mix(u_sky.horizon.rgb, u_sky.zenith.rgb, vec3(0.58, 0.48, 0.40)) * vec3(0.94, 1.02, 1.10);\n"
"    c = mix(mix(u_sky.horizon.rgb, midSky, smoothstep(0.0, 0.28, e)), u_sky.zenith.rgb, smoothstep(0.18, 0.88, e));\n"
"  } else {\n"
"    c = mix(u_sky.horizon.rgb, u_sky.ground.rgb, clamp(-e * 3.5, 0.0, 1.0));\n"
"  }\n"
"  vec3 sunDir = normalize(u_sky.sun_dir.xyz);\n"
"  float sunSize = u_sky.sun_dir.w;\n"
"  float cosAng = clamp(dot(dir, sunDir), -1.0, 1.0);\n"
"  if (sunSize > 0.0001 && dir.y > -0.15) {\n"
"    float diskEdge = 1.0 - sunSize * sunSize * 0.5;\n"
"    float disk = smoothstep(diskEdge - 0.0018, diskEdge + 0.0007, cosAng);\n"
"    float haloWide = pow(clamp((cosAng + 0.30) / 1.30, 0.0, 1.0), 3.0) * 0.34;\n"
"    float haloTight = pow(clamp((cosAng - 0.80) / 0.20, 0.0, 1.0), 3.0) * 0.65;\n"
"    float hBoost = (1.0 - smoothstep(0.0, 0.45, max(dir.y, 0.0))) * 0.24;\n"
"    float glow = haloWide * (1.0 + hBoost) + haloTight;\n"
"    c += u_sky.sun_color.rgb * vec3(1.0, 0.86, 0.64) * glow + u_sky.sun_color.rgb * (disk * 2.4);\n"
"  }\n"
"  float tod = u_sky.sun_color.w;\n"
"  if ((tod >= 18.8 || tod <= 6.2) && dir.y > 0.08) {\n"
"    vec2 sg = floor((dir.xz / (dir.y + 0.25)) * 42.0);\n"
"    float sh = skyHash(sg);\n"
"    if (sh > 0.986) {\n"
"      float tw = 0.65 + 0.35 * sin(u_sky.cloud_params.y * 2.4 + sh * 180.0);\n"
"      float sb = ((sh - 0.986) / 0.014) * smoothstep(0.08, 0.38, dir.y) * tw * 0.85;\n"
"      c += vec3(0.92, 0.95, 1.0) * sb;\n"
"    }\n"
"  }\n"
"  float coverage = u_sky.cloud_params.x;\n"
"  if (coverage > 0.001 && dir.y > 0.025) {\n"
"    float invY = 1.0 / (dir.y + 0.17);\n"
"    float drift = u_sky.cloud_params.y * 0.032;\n"
"    vec2 uv = vec2(dir.x * invY * 1.25 + drift, dir.z * invY * 1.25 + drift * 0.35);\n"
"    float fbm1 = skyFbm(uv); float fbm2 = skyFbm(uv * 1.85 + vec2(7.3 - drift * 0.4, 3.1));\n"
"    float combined = fbm1 * 0.72 + fbm2 * 0.28;\n"
"    float thresh = 1.0 - clamp(coverage, 0.0, 0.92);\n"
"    float dens = smoothstep(thresh, thresh + 0.32, combined) * smoothstep(0.025, 0.22, dir.y);\n"
"    float sunFwd = clamp((cosAng + 0.25) / 1.25, 0.0, 1.0);\n"
"    float rim = sunFwd * sunFwd * (1.0 - dens * 0.45);\n"
"    vec3 cTop = mix(u_sky.horizon.rgb, u_sky.sun_color.rgb, 0.55 + rim * 0.45);\n"
"    vec3 cBelly = mix(u_sky.zenith.rgb, u_sky.horizon.rgb, 0.45);\n"
"    float litMix = clamp(0.40 + (fbm1 - thresh) * 1.15 + rim * 0.45, 0.15, 1.0);\n"
"    c = mix(c, mix(cBelly, cTop, litMix), clamp(dens * 0.84, 0.0, 0.88));\n"
"  }\n"
"  frag_color = vec4(u_apply_tonemap > 0.5 ? acesSky(c) : min(c, vec3(3.5)), 1.0);\n"
"}\n";

static const char *GL3_POST_VS =
"#version 330 core\n"
"out vec2 v_uv;\n"
"void main() {\n"
"  float x = float((gl_VertexID << 1) & 2) * 2.0 - 1.0;\n"
"  float y = float(gl_VertexID & 2) * 2.0 - 1.0;\n"
"  gl_Position = vec4(x, y, 0.0, 1.0);\n"
"  v_uv = vec2(x * 0.5 + 0.5, y * 0.5 + 0.5);\n"
"}\n";

static const char *GL3_BLOOM_THRESH_FS =
"#version 330 core\n"
"uniform sampler2D u_src_tex;\n"
"uniform vec4 u_bloom_params;\n"
"in vec2 v_uv;\n"
"out vec4 frag_color;\n"
"void main() {\n"
"  vec3 c = texture(u_src_tex, v_uv).rgb;\n"
"  float lum = dot(c, vec3(0.2126, 0.7152, 0.0722));\n"
"  float thresh = u_bloom_params.x;\n"
"  float soft = clamp(lum - thresh + 0.25, 0.0, 0.50);\n"
"  float contrib = max(lum - thresh, soft * soft) / max(lum, 0.0001);\n"
"  frag_color = vec4(c * clamp(contrib, 0.0, 1.0), 1.0);\n"
"}\n";

static const char *GL3_BLOOM_BLUR_FS =
"#version 330 core\n"
"uniform sampler2D u_src_tex;\n"
"uniform vec4 u_dir_texel;\n"
"in vec2 v_uv;\n"
"out vec4 frag_color;\n"
"void main() {\n"
"  vec2 stepUv = u_dir_texel.xy * u_dir_texel.zw;\n"
"  vec3 acc = texture(u_src_tex, v_uv).rgb * 0.204164;\n"
"  acc += texture(u_src_tex, v_uv + stepUv * 1.407333).rgb * 0.304005;\n"
"  acc += texture(u_src_tex, v_uv - stepUv * 1.407333).rgb * 0.304005;\n"
"  acc += texture(u_src_tex, v_uv + stepUv * 3.294215).rgb * 0.093913;\n"
"  acc += texture(u_src_tex, v_uv - stepUv * 3.294215).rgb * 0.093913;\n"
"  frag_color = vec4(acc, 1.0);\n"
"}\n";

static const char *GL3_BLOOM_COMP_FS =
"#version 330 core\n"
"uniform sampler2D u_src_tex;\n"
"uniform sampler2D u_bloom_tex;\n"
"uniform vec4 u_bloom_params;\n"
"in vec2 v_uv;\n"
"out vec4 frag_color;\n"
"vec3 acesFilmic(vec3 x) { return clamp((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14), 0.0, 1.0); }\n"
"// FXAA 3.11 luma-based edge anti-aliasing helper (matching nexus_render::shaders::fxaa_glsl_330_helper).\n"
"float fxaa311_luma(vec3 rgb) {\n"
"  return dot(rgb, vec3(0.299, 0.587, 0.114));\n"
"}\n"
"vec3 fxaa311_sample(sampler2D tex, vec2 uv, vec2 rcpFrame) {\n"
"  vec3 rgbM = texture(tex, uv).rgb;\n"
"  float lumaM = fxaa311_luma(rgbM);\n"
"  float lumaN = fxaa311_luma(texture(tex, uv + vec2(0.0, -rcpFrame.y)).rgb);\n"
"  float lumaS = fxaa311_luma(texture(tex, uv + vec2(0.0, rcpFrame.y)).rgb);\n"
"  float lumaW = fxaa311_luma(texture(tex, uv + vec2(-rcpFrame.x, 0.0)).rgb);\n"
"  float lumaE = fxaa311_luma(texture(tex, uv + vec2(rcpFrame.x, 0.0)).rgb);\n"
"  float lumaMin = min(lumaM, min(min(lumaN, lumaS), min(lumaW, lumaE)));\n"
"  float lumaMax = max(lumaM, max(max(lumaN, lumaS), max(lumaW, lumaE)));\n"
"  float lumaRange = lumaMax - lumaMin;\n"
"  if (lumaRange < max(0.0312, lumaMax * 0.0625)) {\n"
"    return rgbM;\n"
"  }\n"
"  float lumaNW = fxaa311_luma(texture(tex, uv + vec2(-rcpFrame.x, -rcpFrame.y)).rgb);\n"
"  float lumaNE = fxaa311_luma(texture(tex, uv + vec2(rcpFrame.x, -rcpFrame.y)).rgb);\n"
"  float lumaSW = fxaa311_luma(texture(tex, uv + vec2(-rcpFrame.x, rcpFrame.y)).rgb);\n"
"  float lumaSE = fxaa311_luma(texture(tex, uv + vec2(rcpFrame.x, rcpFrame.y)).rgb);\n"
"  float lumaNS = lumaN + lumaS;\n"
"  float lumaWE = lumaW + lumaE;\n"
"  float lumaL = (2.0 * (lumaNS + lumaWE) + lumaNW + lumaNE + lumaSW + lumaSE) / 12.0;\n"
"  float subpixA = clamp(abs(lumaL - lumaM) / max(lumaRange, 0.0001), 0.0, 1.0);\n"
"  float subpixB = (-2.0 * subpixA + 3.0) * subpixA * subpixA;\n"
"  float subpixOffset = subpixB * subpixB * 0.75;\n"
"  float edgeH = abs(-2.0 * lumaW + lumaNW + lumaSW) + abs(-2.0 * lumaM + lumaNS) * 2.0 + abs(-2.0 * lumaE + lumaNE + lumaSE);\n"
"  float edgeV = abs(-2.0 * lumaN + lumaNW + lumaNE) + abs(-2.0 * lumaM + lumaWE) * 2.0 + abs(-2.0 * lumaS + lumaSW + lumaSE);\n"
"  bool isHoriz = edgeH >= edgeV;\n"
"  float lumaNeg = isHoriz ? lumaN : lumaW;\n"
"  float lumaPos = isHoriz ? lumaS : lumaE;\n"
"  float gradNeg = abs(lumaNeg - lumaM);\n"
"  float gradPos = abs(lumaPos - lumaM);\n"
"  bool negSteepest = gradNeg >= gradPos;\n"
"  float gradScaled = 0.25 * max(gradNeg, gradPos);\n"
"  float stepLen = isHoriz ? rcpFrame.y : rcpFrame.x;\n"
"  float stepSigned = negSteepest ? -stepLen : stepLen;\n"
"  float lumaLocalAvg = 0.5 * ((negSteepest ? lumaNeg : lumaPos) + lumaM);\n"
"  vec2 curUv = uv;\n"
"  if (isHoriz) { curUv.y += stepSigned * 0.5; } else { curUv.x += stepSigned * 0.5; }\n"
"  vec2 off = isHoriz ? vec2(rcpFrame.x, 0.0) : vec2(0.0, rcpFrame.y);\n"
"  vec2 uv1 = curUv - off;\n"
"  vec2 uv2 = curUv + off;\n"
"  float end1 = fxaa311_luma(texture(tex, uv1).rgb) - lumaLocalAvg;\n"
"  float end2 = fxaa311_luma(texture(tex, uv2).rgb) - lumaLocalAvg;\n"
"  bool reached1 = abs(end1) >= gradScaled;\n"
"  bool reached2 = abs(end2) >= gradScaled;\n"
"  float steps[6] = float[6](1.0, 1.5, 2.0, 2.0, 4.0, 8.0);\n"
"  for (int i = 0; i < 6; ++i) {\n"
"    if (reached1 && reached2) { break; }\n"
"    float s = steps[i];\n"
"    if (!reached1) {\n"
"      uv1 -= off * s;\n"
"      end1 = fxaa311_luma(texture(tex, uv1).rgb) - lumaLocalAvg;\n"
"      reached1 = abs(end1) >= gradScaled;\n"
"    }\n"
"    if (!reached2) {\n"
"      uv2 += off * s;\n"
"      end2 = fxaa311_luma(texture(tex, uv2).rgb) - lumaLocalAvg;\n"
"      reached2 = abs(end2) >= gradScaled;\n"
"    }\n"
"  }\n"
"  float dist1 = isHoriz ? (uv.x - uv1.x) : (uv.y - uv1.y);\n"
"  float dist2 = isHoriz ? (uv2.x - uv.x) : (uv2.y - uv.y);\n"
"  bool dir1 = dist1 < dist2;\n"
"  float distMin = min(dist1, dist2);\n"
"  float span = max(dist1 + dist2, 0.0001);\n"
"  float edgeOffset = -distMin / span + 0.5;\n"
"  bool mSmaller = lumaM < lumaLocalAvg;\n"
"  bool correctVar = ((dir1 ? end1 : end2) < 0.0) != mSmaller;\n"
"  float finalOffset = max(correctVar ? edgeOffset : 0.0, subpixOffset);\n"
"  vec2 finalUv = uv;\n"
"  if (isHoriz) { finalUv.y += finalOffset * stepSigned; } else { finalUv.x += finalOffset * stepSigned; }\n"
"  return texture(tex, clamp(finalUv, vec2(0.0), vec2(1.0))).rgb;\n"
"}\n"
"void main() {\n"
"  vec2 rcpFrame = 1.0 / max(vec2(textureSize(u_src_tex, 0)), vec2(1.0));\n"
"  vec3 hdr = fxaa311_sample(u_src_tex, v_uv, rcpFrame);\n"
"  vec3 glow = texture(u_bloom_tex, v_uv).rgb;\n"
"  vec3 combined = hdr + glow * u_bloom_params.y;\n"
"  vec3 mapped = acesFilmic(combined * max(u_bloom_params.z, 0.01));\n"
"  float vigStr = clamp(u_bloom_params.w, 0.0, 0.5);\n"
"  vec2 d = v_uv * 2.0 - vec2(1.0, 1.0);\n"
"  float vig = 1.0 - clamp(dot(d, d) * 0.42, 0.0, 1.0) * vigStr;\n"
"  frag_color = vec4(clamp(mapped * vig, 0.0, 1.0), 1.0);\n"
"}\n";

static const char *GL3_PARTICLE_VS =
"#version 330 core\n"
"layout(std140) uniform CameraUniforms {\n"
"  mat4 view_proj; mat4 view; vec4 eye; vec4 sun_dir; vec4 sun_color;\n"
"  vec4 ambient; vec4 ground; uvec4 counts; vec4 clip_plane; vec4 fog_color; vec4 fog_params;\n"
"} u_cam;\n"
"layout(location = 0) in vec3 a_pos;\n"
"layout(location = 1) in vec2 a_uv;\n"
"layout(location = 2) in vec4 a_color;\n"
"out vec2 v_uv;\n"
"out vec4 v_color;\n"
"void main() {\n"
"  vec4 clip = u_cam.view_proj * vec4(a_pos, 1.0);\n"
"  clip.z = clip.z * 2.0 - clip.w;\n"
"  gl_Position = clip; v_uv = a_uv; v_color = a_color;\n"
"}\n";

static const char *GL3_PARTICLE_FS =
"#version 330 core\n"
"uniform sampler2D u_sprite_tex;\n"
"in vec2 v_uv; in vec4 v_color;\n"
"out vec4 frag_color;\n"
"void main() {\n"
"  vec4 s = texture(u_sprite_tex, v_uv);\n"
"  float a = s.a * v_color.a;\n"
"  if (a < 0.005) discard;\n"
"  frag_color = vec4(v_color.rgb * s.rgb, a);\n"
"}\n";

static const char *GL3_LINE_VS =
"#version 330 core\n"
"layout(std140) uniform CameraUniforms {\n"
"  mat4 view_proj; mat4 view; vec4 eye; vec4 sun_dir; vec4 sun_color;\n"
"  vec4 ambient; vec4 ground; uvec4 counts; vec4 clip_plane; vec4 fog_color; vec4 fog_params;\n"
"} u_cam;\n"
"layout(location = 0) in vec3 a_pos;\n"
"layout(location = 1) in vec4 a_color;\n"
"out vec4 v_color;\n"
"void main() {\n"
"  vec4 clip = u_cam.view_proj * vec4(a_pos, 1.0);\n"
"  clip.z = clip.z * 2.0 - clip.w;\n"
"  gl_Position = clip; v_color = a_color;\n"
"}\n";

static const char *GL3_LINE_FS =
"#version 330 core\n"
"in vec4 v_color; out vec4 frag_color;\n"
"void main() { frag_color = v_color; }\n";

// =========================================================================
// OpenGL 3.3 Core Renderer State
// =========================================================================

typedef struct {
    int valid;
    GLuint vao, vb, ib;
    size_t vb_cap, ib_cap;
    uint32_t index_count;
} GlMesh;

typedef struct {
    int valid;
    GLuint tex;
    uint32_t w, h;
} GlTex;

typedef struct {
    uint32_t mat_id;
    GLuint prog;
    GLint tonemap_loc;
} GlCustomProg;

typedef struct {
    GLuint shadow_prog, mesh_prog, sky_prog, part_prog, line_prog;
    GLuint bloom_thresh_prog, bloom_blur_prog, bloom_comp_prog;
    GLint mesh_tonemap_loc, sky_tonemap_loc;
    GLint mesh_instanced_loc, shadow_instanced_loc;
    GLint bloom_thresh_params_loc, bloom_blur_dir_loc, bloom_comp_params_loc;

    GLuint shadow_fbo, shadow_tex;
    GLuint mirror_fbo, mirror_tex, mirror_depth_rb;
    GLuint scene_fbo, scene_color_tex, scene_depth_rb;
    GLuint bloom_fbo_a, bloom_tex_a, bloom_fbo_b, bloom_tex_b;
    int post_w, post_h, bloom_w, bloom_h;

    GLuint cam_ubo, sky_ubo, shadow_ubo, lights_ubo, mat_ubo, draw_ubo, inst_ubo;
    size_t cam_ubo_cap, sky_ubo_cap, shadow_ubo_cap, mat_ubo_cap, draw_ubo_cap;
    uint32_t last_instanced_draws, last_instanced_instances;

    GLuint bone_tex;
    uint32_t bone_tex_cap;
    GLuint white_tex;
    GLuint sky_vao;

    GLuint part_vao, part_vbo, part_ibo;
    size_t part_vbo_cap, part_ibo_cap;
    GLuint line_vao, line_vbo;
    size_t line_vbo_cap;

    GlMesh *meshes;
    size_t mesh_count, mesh_cap;
    GlTex *textures;
    size_t tex_count, tex_cap;
    GlCustomProg *custom_progs;
    size_t custom_prog_count, custom_prog_cap;

    uint32_t synced_epoch;
    uint32_t synced_reset_epoch;
    int has_synced;
} GlRenderer;

static GLuint compile_shader(GLenum type, const char *src) {
    GLuint sh = p_glCreateShader(type);
    p_glShaderSource(sh, 1, &src, NULL);
    p_glCompileShader(sh);
    GLint ok = 0;
    p_glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[2048];
        p_glGetShaderInfoLog(sh, sizeof(log), NULL, log);
        fprintf(stderr, "GLSL compile error (%u):\n%s\n", (unsigned)type, log);
        return 0;
    }
    return sh;
}

static GLuint compile_program(const char *vs_src, const char *fs_src) {
    GLuint vs = compile_shader(GL_VERTEX_SHADER, vs_src);
    GLuint fs = compile_shader(GL_FRAGMENT_SHADER, fs_src);
    if (!vs || !fs) return 0;
    GLuint prog = p_glCreateProgram();
    p_glAttachShader(prog, vs);
    p_glAttachShader(prog, fs);
    p_glLinkProgram(prog);
    p_glDeleteShader(vs);
    p_glDeleteShader(fs);
    GLint ok = 0;
    p_glGetProgramiv(prog, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[2048];
        p_glGetProgramInfoLog(prog, sizeof(log), NULL, log);
        fprintf(stderr, "GLSL link error:\n%s\n", log);
        return 0;
    }
    return prog;
}

static void bind_ubo(GLuint prog, const char *name, GLuint slot) {
    GLuint idx = p_glGetUniformBlockIndex(prog, name);
    if (idx != GL_INVALID_INDEX) p_glUniformBlockBinding(prog, idx, slot);
}

static GLuint make_ubo(size_t cap) {
    GLuint b = 0;
    p_glGenBuffers(1, &b);
    p_glBindBuffer(GL_UNIFORM_BUFFER, b);
    p_glBufferData(GL_UNIFORM_BUFFER, (GLsizeiptr)cap, NULL, GL_DYNAMIC_DRAW);
    return b;
}

static void upload_dyn_buf(GLenum target, GLuint buf, const void *data, size_t len, size_t *cap) {
    if (!data || len == 0) return;
    p_glBindBuffer(target, buf);
    if (len > *cap) {
        size_t next_cap = (*cap * 2 > len) ? (*cap * 2) : len;
        p_glBufferData(target, (GLsizeiptr)next_cap, NULL, GL_DYNAMIC_DRAW);
        *cap = next_cap;
    }
    p_glBufferSubData(target, 0, (GLsizeiptr)len, data);
}

static void create_gl_mesh(GlMesh *out, const void *vb_data, size_t vb_len,
                           const void *ib_data, size_t ib_len, uint32_t idx_count) {
    memset(out, 0, sizeof(*out));
    if (!vb_data || vb_len == 0 || !ib_data || ib_len == 0 || idx_count == 0) return;
    p_glGenVertexArrays(1, &out->vao);
    p_glGenBuffers(1, &out->vb);
    p_glGenBuffers(1, &out->ib);
    p_glBindVertexArray(out->vao);
    p_glBindBuffer(GL_ARRAY_BUFFER, out->vb);
    p_glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)vb_len, vb_data, GL_DYNAMIC_DRAW);
    p_glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, out->ib);
    p_glBufferData(GL_ELEMENT_ARRAY_BUFFER, (GLsizeiptr)ib_len, ib_data, GL_DYNAMIC_DRAW);
    p_glEnableVertexAttribArray(0); p_glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 72, (void *)0);
    p_glEnableVertexAttribArray(1); p_glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, 72, (void *)12);
    p_glEnableVertexAttribArray(2); p_glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, 72, (void *)24);
    p_glEnableVertexAttribArray(3); p_glVertexAttribPointer(3, 4, GL_FLOAT, GL_FALSE, 72, (void *)32);
    p_glEnableVertexAttribArray(4); p_glVertexAttribIPointer(4, 4, GL_UNSIGNED_SHORT, 72, (void *)48);
    p_glEnableVertexAttribArray(5); p_glVertexAttribPointer(5, 4, GL_FLOAT, GL_FALSE, 72, (void *)56);
    p_glBindVertexArray(0);
    out->vb_cap = vb_len;
    out->ib_cap = ib_len;
    out->index_count = idx_count;
    out->valid = 1;
}

static void alloc_rt_tex(GLuint tex, int w, int h) {
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, w, h, 0, GL_RGBA, GL_HALF_FLOAT, NULL);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
}

static void ensure_post_targets(GlRenderer *r, int w, int h) {
    if (r->post_w == w && r->post_h == h) return;
    r->post_w = w;
    r->post_h = h;
    r->bloom_w = (w >> 1) > 32 ? (w >> 1) : 32;
    r->bloom_h = (h >> 1) > 32 ? (h >> 1) : 32;

    alloc_rt_tex(r->scene_color_tex, w, h);
    p_glBindRenderbuffer(GL_RENDERBUFFER, r->scene_depth_rb);
    p_glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, w, h);
    p_glBindFramebuffer(GL_FRAMEBUFFER, r->scene_fbo);
    p_glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, r->scene_color_tex, 0);
    p_glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, r->scene_depth_rb);

    alloc_rt_tex(r->bloom_tex_a, r->bloom_w, r->bloom_h);
    p_glBindFramebuffer(GL_FRAMEBUFFER, r->bloom_fbo_a);
    p_glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, r->bloom_tex_a, 0);

    alloc_rt_tex(r->bloom_tex_b, r->bloom_w, r->bloom_h);
    p_glBindFramebuffer(GL_FRAMEBUFFER, r->bloom_fbo_b);
    p_glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, r->bloom_tex_b, 0);

    p_glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

static int gl_renderer_init(GlRenderer *r) {
    memset(r, 0, sizeof(*r));
    r->shadow_prog = compile_program(GL3_SHADOW_VS, GL3_SHADOW_FS);
    r->mesh_prog = compile_program(GL3_MESH_VS, GL3_MESH_FS);
    r->sky_prog = compile_program(GL3_SKY_VS, GL3_SKY_FS);
    r->part_prog = compile_program(GL3_PARTICLE_VS, GL3_PARTICLE_FS);
    r->line_prog = compile_program(GL3_LINE_VS, GL3_LINE_FS);
    r->bloom_thresh_prog = compile_program(GL3_POST_VS, GL3_BLOOM_THRESH_FS);
    r->bloom_blur_prog = compile_program(GL3_POST_VS, GL3_BLOOM_BLUR_FS);
    r->bloom_comp_prog = compile_program(GL3_POST_VS, GL3_BLOOM_COMP_FS);
    if (!r->shadow_prog || !r->mesh_prog || !r->sky_prog || !r->part_prog || !r->line_prog ||
        !r->bloom_thresh_prog || !r->bloom_blur_prog || !r->bloom_comp_prog) {
        return 0;
    }

    bind_ubo(r->shadow_prog, "ShadowUniforms", 5);
    bind_ubo(r->shadow_prog, "DrawUniforms", 2);
    bind_ubo(r->shadow_prog, "InstanceModels", 6);
    p_glUseProgram(r->shadow_prog);
    p_glUniform1i(p_glGetUniformLocation(r->shadow_prog, "u_bones"), 1);
    r->shadow_instanced_loc = p_glGetUniformLocation(r->shadow_prog, "u_instanced");
    if (r->shadow_instanced_loc >= 0) p_glUniform1i(r->shadow_instanced_loc, 0);

    bind_ubo(r->mesh_prog, "CameraUniforms", 0);
    bind_ubo(r->mesh_prog, "MaterialUniforms", 1);
    bind_ubo(r->mesh_prog, "DrawUniforms", 2);
    bind_ubo(r->mesh_prog, "SkyUniforms", 3);
    bind_ubo(r->mesh_prog, "PointLights", 4);
    bind_ubo(r->mesh_prog, "ShadowUniforms", 5);
    bind_ubo(r->mesh_prog, "InstanceModels", 6);
    p_glUseProgram(r->mesh_prog);
    p_glUniform1i(p_glGetUniformLocation(r->mesh_prog, "u_base_tex"), 0);
    p_glUniform1i(p_glGetUniformLocation(r->mesh_prog, "u_bones"), 1);
    p_glUniform1i(p_glGetUniformLocation(r->mesh_prog, "u_shadow_map"), 2);
    r->mesh_tonemap_loc = p_glGetUniformLocation(r->mesh_prog, "u_apply_tonemap");
    r->mesh_instanced_loc = p_glGetUniformLocation(r->mesh_prog, "u_instanced");
    if (r->mesh_instanced_loc >= 0) p_glUniform1i(r->mesh_instanced_loc, 0);

    bind_ubo(r->sky_prog, "SkyUniforms", 3);
    p_glUseProgram(r->sky_prog);
    r->sky_tonemap_loc = p_glGetUniformLocation(r->sky_prog, "u_apply_tonemap");

    bind_ubo(r->part_prog, "CameraUniforms", 0);
    p_glUseProgram(r->part_prog);
    p_glUniform1i(p_glGetUniformLocation(r->part_prog, "u_sprite_tex"), 0);

    bind_ubo(r->line_prog, "CameraUniforms", 0);

    p_glUseProgram(r->bloom_thresh_prog);
    p_glUniform1i(p_glGetUniformLocation(r->bloom_thresh_prog, "u_src_tex"), 0);
    r->bloom_thresh_params_loc = p_glGetUniformLocation(r->bloom_thresh_prog, "u_bloom_params");

    p_glUseProgram(r->bloom_blur_prog);
    p_glUniform1i(p_glGetUniformLocation(r->bloom_blur_prog, "u_src_tex"), 0);
    r->bloom_blur_dir_loc = p_glGetUniformLocation(r->bloom_blur_prog, "u_dir_texel");

    p_glUseProgram(r->bloom_comp_prog);
    p_glUniform1i(p_glGetUniformLocation(r->bloom_comp_prog, "u_src_tex"), 0);
    p_glUniform1i(p_glGetUniformLocation(r->bloom_comp_prog, "u_bloom_tex"), 1);
    r->bloom_comp_params_loc = p_glGetUniformLocation(r->bloom_comp_prog, "u_bloom_params");

    // Offscreen FBOs
    p_glGenFramebuffers(1, &r->scene_fbo);
    glGenTextures(1, &r->scene_color_tex);
    p_glGenRenderbuffers(1, &r->scene_depth_rb);
    p_glGenFramebuffers(1, &r->bloom_fbo_a);
    glGenTextures(1, &r->bloom_tex_a);
    p_glGenFramebuffers(1, &r->bloom_fbo_b);
    glGenTextures(1, &r->bloom_tex_b);

    // Shadow map FBO
    glGenTextures(1, &r->shadow_tex);
    glBindTexture(GL_TEXTURE_2D, r->shadow_tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT24, SHADOW_SIZE, SHADOW_SIZE, 0,
                 GL_DEPTH_COMPONENT, GL_UNSIGNED_INT, NULL);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_REF_TO_TEXTURE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_FUNC, GL_LEQUAL);
    p_glGenFramebuffers(1, &r->shadow_fbo);
    p_glBindFramebuffer(GL_FRAMEBUFFER, r->shadow_fbo);
    p_glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, r->shadow_tex, 0);
    GLenum none_buf = GL_NONE;
    p_glDrawBuffers(1, &none_buf);
    glReadBuffer(GL_NONE);

    // Planar mirror FBO
    glGenTextures(1, &r->mirror_tex);
    glBindTexture(GL_TEXTURE_2D, r->mirror_tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, MIRROR_SIZE, MIRROR_SIZE, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    p_glGenRenderbuffers(1, &r->mirror_depth_rb);
    p_glBindRenderbuffer(GL_RENDERBUFFER, r->mirror_depth_rb);
    p_glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, MIRROR_SIZE, MIRROR_SIZE);
    p_glGenFramebuffers(1, &r->mirror_fbo);
    p_glBindFramebuffer(GL_FRAMEBUFFER, r->mirror_fbo);
    p_glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, r->mirror_tex, 0);
    p_glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, r->mirror_depth_rb);
    p_glBindFramebuffer(GL_FRAMEBUFFER, 0);

    // Dynamic UBOs
    r->cam_ubo_cap = 288;    r->cam_ubo = make_ubo(r->cam_ubo_cap);
    r->sky_ubo_cap = 176;    r->sky_ubo = make_ubo(r->sky_ubo_cap);
    r->shadow_ubo_cap = 96;  r->shadow_ubo = make_ubo(r->shadow_ubo_cap);
    r->lights_ubo = make_ubo(512);
    p_glGenBuffers(1, &r->mat_ubo);
    r->draw_ubo_cap = 262144; r->draw_ubo = make_ubo(r->draw_ubo_cap);
    r->inst_ubo = make_ubo(64u * 128u);
    p_glBindBufferBase(GL_UNIFORM_BUFFER, 6, r->inst_ubo);

    // Bone texture
    glGenTextures(1, &r->bone_tex);
    glBindTexture(GL_TEXTURE_2D, r->bone_tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

    // 1x1 white fallback texture
    glGenTextures(1, &r->white_tex);
    glBindTexture(GL_TEXTURE_2D, r->white_tex);
    uint8_t white_px[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white_px);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);

    p_glGenVertexArrays(1, &r->sky_vao);

    // Particle VAO/VBO/IBO
    p_glGenVertexArrays(1, &r->part_vao);
    p_glGenBuffers(1, &r->part_vbo);
    p_glGenBuffers(1, &r->part_ibo);
    r->part_vbo_cap = 32768;
    r->part_ibo_cap = 8192;
    p_glBindVertexArray(r->part_vao);
    p_glBindBuffer(GL_ARRAY_BUFFER, r->part_vbo);
    p_glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)r->part_vbo_cap, NULL, GL_DYNAMIC_DRAW);
    p_glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, r->part_ibo);
    p_glBufferData(GL_ELEMENT_ARRAY_BUFFER, (GLsizeiptr)r->part_ibo_cap, NULL, GL_DYNAMIC_DRAW);
    p_glEnableVertexAttribArray(0); p_glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 36, (void *)0);
    p_glEnableVertexAttribArray(1); p_glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 36, (void *)12);
    p_glEnableVertexAttribArray(2); p_glVertexAttribPointer(2, 4, GL_FLOAT, GL_FALSE, 36, (void *)20);
    p_glBindVertexArray(0);

    // Line VAO/VBO
    p_glGenVertexArrays(1, &r->line_vao);
    p_glGenBuffers(1, &r->line_vbo);
    r->line_vbo_cap = 8192;
    p_glBindVertexArray(r->line_vao);
    p_glBindBuffer(GL_ARRAY_BUFFER, r->line_vbo);
    p_glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)r->line_vbo_cap, NULL, GL_DYNAMIC_DRAW);
    p_glEnableVertexAttribArray(0); p_glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 28, (void *)0);
    p_glEnableVertexAttribArray(1); p_glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, 28, (void *)12);
    p_glBindVertexArray(0);
    return 1;
}

static const char *GL3_LIVE_FS_PREFIX =
"#version 330 core\n"
"layout(std140) uniform CameraUniforms {\n"
"  mat4 view_proj;\n"
"  mat4 view;\n"
"  vec4 eye;\n"
"  vec4 sun_dir;\n"
"  vec4 sun_color;\n"
"  vec4 ambient;\n"
"  vec4 ground;\n"
"  uvec4 counts;\n"
"  vec4 clip_plane;\n"
"  vec4 fog_color;\n"
"  vec4 fog_params;\n"
"} u_cam;\n"
"layout(std140) uniform MaterialUniforms {\n"
"  vec4 base_color;\n"
"  vec4 shade_color;\n"
"  vec4 rim_color;\n"
"  vec4 params;\n"
"  uvec4 flags;\n"
"  vec4 emissive;\n"
"  uvec4 extra_flags;\n"
"} u_mat;\n"
"layout(std140) uniform SkyUniforms {\n"
"  mat4 inv_view_proj;\n"
"  vec4 zenith;\n"
"  vec4 horizon;\n"
"  vec4 ground;\n"
"  vec4 sun_dir;\n"
"  vec4 sun_color;\n"
"  vec4 cloud_params;\n"
"} u_sky;\n"
"uniform float u_apply_tonemap;\n"
"in vec3 v_world_pos;\n"
"in vec3 v_world_normal;\n"
"in vec2 v_uv;\n"
"in vec4 v_color;\n"
"out vec4 frag_color;\n"
"vec3 acesFilmicLive(vec3 x) {\n"
"  return clamp((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14), 0.0, 1.0);\n"
"}\n"
"void main() {\n"
"  if (dot(u_cam.clip_plane.xyz, u_cam.clip_plane.xyz) > 0.0001) {\n"
"    if (dot(v_world_pos, u_cam.clip_plane.xyz) + u_cam.clip_plane.w < 0.0) discard;\n"
"  }\n"
"  vec3 v_normal = normalize(v_world_normal);\n"
"  vec3 viewVec = u_cam.eye.xyz - v_world_pos;\n"
"  float camDist = length(viewVec);\n"
"  vec3 v_view_dir = viewVec / max(camDist, 0.00001);\n"
"  float u_time = u_sky.cloud_params.y;\n";

static const char *GL3_LIVE_FS_SUFFIX =
"\n"
"  vec3 l = normalize(u_cam.sun_dir.xyz);\n"
"  float ndl = clamp(dot(v_normal, l), 0.0, 1.0);\n"
"  vec3 color = out_color * (0.35 + 0.65 * ndl) + out_emissive;\n"
"  if (u_cam.fog_color.w > 0.0001) {\n"
"    float fogD = max(camDist - u_cam.fog_params.x, 0.0);\n"
"    float fogT = 1.0 - exp(-fogD * u_cam.fog_color.w);\n"
"    color = mix(color, u_cam.fog_color.rgb, clamp(fogT, 0.0, 0.92));\n"
"  }\n"
"  frag_color = vec4(u_apply_tonemap > 0.5 ? acesFilmicLive(color) : color, clamp(out_alpha, 0.0, 1.0));\n"
"}\n";

static void gl_renderer_clear_custom_progs(GlRenderer *r) {
    for (size_t i = 0; i < r->custom_prog_count; i++) {
        if (r->custom_progs[i].prog) p_glDeleteProgram(r->custom_progs[i].prog);
    }
    r->custom_prog_count = 0;
}

static GlCustomProg *gl_renderer_find_custom_prog(GlRenderer *r, uint32_t mat_id) {
    for (size_t i = 0; i < r->custom_prog_count; i++) {
        if (r->custom_progs[i].mat_id == mat_id) return &r->custom_progs[i];
    }
    return NULL;
}

static int gl_renderer_set_live_shader(GlRenderer *r, uint32_t mat_id, const char *glsl_body) {
    if (!r || !glsl_body || !glsl_body[0]) return 0;
    size_t p_len = strlen(GL3_LIVE_FS_PREFIX);
    size_t b_len = strlen(glsl_body);
    size_t s_len = strlen(GL3_LIVE_FS_SUFFIX);
    char *fs_src = (char *)malloc(p_len + b_len + s_len + 1);
    if (!fs_src) return 0;
    memcpy(fs_src, GL3_LIVE_FS_PREFIX, p_len);
    memcpy(fs_src + p_len, glsl_body, b_len);
    memcpy(fs_src + p_len + b_len, GL3_LIVE_FS_SUFFIX, s_len + 1);

    GLuint prog = compile_program(GL3_MESH_VS, fs_src);
    free(fs_src);
    if (!prog) return 0;

    bind_ubo(prog, "CameraUniforms", 0);
    bind_ubo(prog, "MaterialUniforms", 1);
    bind_ubo(prog, "DrawUniforms", 2);
    bind_ubo(prog, "SkyUniforms", 3);
    p_glUseProgram(prog);
    GLint bones_loc = p_glGetUniformLocation(prog, "u_bones");
    if (bones_loc >= 0) p_glUniform1i(bones_loc, 1);
    GLint tm_loc = p_glGetUniformLocation(prog, "u_apply_tonemap");

    GlCustomProg *existing = gl_renderer_find_custom_prog(r, mat_id);
    if (existing) {
        if (existing->prog) p_glDeleteProgram(existing->prog);
        existing->prog = prog;
        existing->tonemap_loc = tm_loc;
        return 1;
    }
    if (r->custom_prog_count >= r->custom_prog_cap) {
        size_t ncap = r->custom_prog_cap == 0 ? 16 : (r->custom_prog_cap * 2);
        GlCustomProg *np = (GlCustomProg *)realloc(r->custom_progs, ncap * sizeof(GlCustomProg));
        if (!np) {
            p_glDeleteProgram(prog);
            return 0;
        }
        r->custom_progs = np;
        r->custom_prog_cap = ncap;
    }
    r->custom_progs[r->custom_prog_count].mat_id = mat_id;
    r->custom_progs[r->custom_prog_count].prog = prog;
    r->custom_progs[r->custom_prog_count].tonemap_loc = tm_loc;
    r->custom_prog_count++;
    return 1;
}

static void sync_static_assets(GlRenderer *r, uintptr_t ctx, uint32_t epoch) {
    uint32_t reset_epoch = nexus_native_reset_epoch(ctx);
    int did_reset = r->has_synced && (reset_epoch != r->synced_reset_epoch);
    if (did_reset) {
        gl_renderer_clear_custom_progs(r);
    }
    if (!r->has_synced || epoch != r->synced_epoch || did_reset) {
        uint32_t mc = nexus_native_mesh_count(ctx);
        if (did_reset || mc < r->mesh_count) {
            for (size_t i = 0; i < r->mesh_count; i++) {
                if (r->meshes[i].valid) {
                    p_glDeleteVertexArrays(1, &r->meshes[i].vao);
                    p_glDeleteBuffers(1, &r->meshes[i].vb);
                    p_glDeleteBuffers(1, &r->meshes[i].ib);
                }
            }
            r->mesh_count = 0;
        }
        if (mc > r->mesh_cap) {
            size_t ncap = mc + 64;
            r->meshes = (GlMesh *)realloc(r->meshes, ncap * sizeof(GlMesh));
            r->mesh_cap = ncap;
        }
        for (uint32_t i = (uint32_t)r->mesh_count; i < mc; i++) {
            const void *vb = (const void *)nexus_native_mesh_vb_ptr(ctx, i);
            size_t vb_len = nexus_native_mesh_vb_len(ctx, i);
            const void *ib = (const void *)nexus_native_mesh_ib_ptr(ctx, i);
            size_t ib_len = nexus_native_mesh_ib_len(ctx, i);
            uint32_t ic = nexus_native_mesh_index_count(ctx, i);
            create_gl_mesh(&r->meshes[i], vb, vb_len, ib, ib_len, ic);
        }
        r->mesh_count = mc;

        uint32_t tc = nexus_native_texture_count(ctx);
        if (did_reset || tc < r->tex_count) {
            for (size_t i = 0; i < r->tex_count; i++) {
                if (r->textures[i].valid) glDeleteTextures(1, &r->textures[i].tex);
            }
            r->tex_count = 0;
        }
        if (tc > r->tex_cap) {
            size_t ncap = tc + 32;
            r->textures = (GlTex *)realloc(r->textures, ncap * sizeof(GlTex));
            r->tex_cap = ncap;
        }
        for (uint32_t i = (uint32_t)r->tex_count; i < tc; i++) {
            uint32_t tw = nexus_native_texture_width(ctx, i);
            uint32_t th = nexus_native_texture_height(ctx, i);
            const void *px = (const void *)nexus_native_texture_ptr(ctx, i);
            size_t plen = nexus_native_texture_len(ctx, i);
            memset(&r->textures[i], 0, sizeof(GlTex));
            if (tw > 0 && th > 0 && px && plen >= (size_t)tw * th * 4) {
                glGenTextures(1, &r->textures[i].tex);
                glBindTexture(GL_TEXTURE_2D, r->textures[i].tex);
                glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
                glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, (GLsizei)tw, (GLsizei)th, 0,
                             GL_RGBA, GL_UNSIGNED_BYTE, px);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                p_glGenerateMipmap(GL_TEXTURE_2D);
                r->textures[i].w = tw;
                r->textures[i].h = th;
                r->textures[i].valid = 1;
            }
        }
        r->tex_count = tc;

        const void *mats = (const void *)nexus_native_materials_ptr(ctx);
        size_t mats_len = nexus_native_materials_len(ctx);
        if (mats && mats_len > 0) {
            p_glBindBuffer(GL_UNIFORM_BUFFER, r->mat_ubo);
            p_glBufferData(GL_UNIFORM_BUFFER, (GLsizeiptr)mats_len, mats, GL_DYNAMIC_DRAW);
            r->mat_ubo_cap = mats_len;
        }
        r->synced_epoch = epoch;
        r->synced_reset_epoch = reset_epoch;
        r->has_synced = 1;
    }

    if (nexus_native_materials_dirty(ctx)) {
        const void *mats = (const void *)nexus_native_materials_ptr(ctx);
        size_t mats_len = nexus_native_materials_len(ctx);
        if (mats && mats_len > 0 && mats_len <= r->mat_ubo_cap) {
            p_glBindBuffer(GL_UNIFORM_BUFFER, r->mat_ubo);
            p_glBufferSubData(GL_UNIFORM_BUFFER, 0, (GLsizeiptr)mats_len, mats);
        }
    }

    uint32_t dmc = nexus_native_dirty_mesh_count(ctx);
    if (dmc > 0) {
        p_glBindVertexArray(0);
        for (uint32_t d = 0; d < dmc; d++) {
            int32_t mid = nexus_native_dirty_mesh_id(ctx, d);
            if (mid >= 0 && (size_t)mid < r->mesh_count) {
                const void *vb = (const void *)nexus_native_mesh_vb_ptr(ctx, (uint32_t)mid);
                size_t vb_len = nexus_native_mesh_vb_len(ctx, (uint32_t)mid);
                const void *ib = (const void *)nexus_native_mesh_ib_ptr(ctx, (uint32_t)mid);
                size_t ib_len = nexus_native_mesh_ib_len(ctx, (uint32_t)mid);
                uint32_t ic = nexus_native_mesh_index_count(ctx, (uint32_t)mid);
                GlMesh *m = &r->meshes[mid];
                if (!vb || vb_len == 0 || !ib || ib_len == 0 || ic == 0) {
                    if (m->valid) m->index_count = 0;
                    continue;
                }
                if (!m->valid) {
                    create_gl_mesh(m, vb, vb_len, ib, ib_len, ic);
                    continue;
                }
                upload_dyn_buf(GL_ARRAY_BUFFER, m->vb, vb, vb_len, &m->vb_cap);
                upload_dyn_buf(GL_ELEMENT_ARRAY_BUFFER, m->ib, ib, ib_len, &m->ib_cap);
                m->index_count = ic;
            }
        }
        nexus_native_clear_dirty_meshes(ctx);
    }

    uint32_t dtc = nexus_native_dirty_tex_count(ctx);
    if (dtc > 0) {
        p_glActiveTexture(GL_TEXTURE0);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        for (uint32_t d = 0; d < dtc; d++) {
            int32_t tid = nexus_native_dirty_tex_id(ctx, d);
            if (tid >= 0 && (size_t)tid < r->tex_count && r->textures[tid].valid) {
                GlTex *t = &r->textures[tid];
                uint32_t tw = nexus_native_texture_width(ctx, (uint32_t)tid);
                uint32_t th = nexus_native_texture_height(ctx, (uint32_t)tid);
                const void *px = (const void *)nexus_native_texture_ptr(ctx, (uint32_t)tid);
                size_t plen = nexus_native_texture_len(ctx, (uint32_t)tid);
                if (tw > 0 && th > 0 && px && plen >= (size_t)tw * th * 4) {
                    glBindTexture(GL_TEXTURE_2D, t->tex);
                    if (tw == t->w && th == t->h) {
                        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, (GLsizei)tw, (GLsizei)th,
                                        GL_RGBA, GL_UNSIGNED_BYTE, px);
                    } else {
                        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, (GLsizei)tw, (GLsizei)th, 0,
                                     GL_RGBA, GL_UNSIGNED_BYTE, px);
                        t->w = tw;
                        t->h = th;
                    }
                    p_glGenerateMipmap(GL_TEXTURE_2D);
                }
            }
        }
        nexus_native_clear_dirty_textures(ctx);
    }
}

static void draw_scene_meshes(GlRenderer *r, const uint32_t *packets, uint32_t packet_count,
                              const uint8_t *draws_bytes, size_t draws_len,
                              int mirror_active, int is_mirror_pass) {
    GLuint active_prog = r->mesh_prog;
    p_glUseProgram(active_prog);
    p_glUniform1f(r->mesh_tonemap_loc, is_mirror_pass ? 1.0f : 0.0f);
    if (r->mesh_instanced_loc >= 0) p_glUniform1i(r->mesh_instanced_loc, 0);
    p_glActiveTexture(GL_TEXTURE0);
    GLuint last_tex = 0;
    int last_cull = -1;
    int cur_instanced = 0;
    uint8_t inst_stage[64u * 128u];

    for (int blend_pass = 0; blend_pass < 2; blend_pass++) {
        if (blend_pass == 1) {
            glEnable(GL_BLEND);
            glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
            glDepthMask(GL_FALSE);
        } else {
            glDisable(GL_BLEND);
            glDepthMask(GL_TRUE);
        }
        for (uint32_t i = 0; i < packet_count; i++) {
            const uint32_t *p = packets + (size_t)i * PACKET_WORDS;
            uint32_t mesh_id = p[0];
            uint32_t mat_id = p[1];
            uint32_t idx_count = p[2];
            uint32_t draw_off = p[3];
            uint32_t mat_off = p[4];
            uint32_t bone_cnt = p[6];
            uint32_t has_tex = p[7];
            uint32_t tex_id = p[8];
            uint32_t double_sided = p[9];
            uint32_t mat_flags = p[10];

            int is_mirror_mat = (mat_flags & MAT_MIRROR_FLAG) != 0;
            if (is_mirror_pass && is_mirror_mat) continue;
            if (!is_mirror_pass && (mat_flags & MAT_HIDE_IN_MAIN_FLAG) != 0) continue;
            int is_blend = (mat_flags & MAT_ALPHA_BLEND_FLAG) != 0;
            if ((blend_pass == 1) != is_blend) continue;
            if (mesh_id >= r->mesh_count || !r->meshes[mesh_id].valid || idx_count == 0) continue;

            GlCustomProg *custom = gl_renderer_find_custom_prog(r, mat_id);
            GLuint want_prog = custom ? custom->prog : r->mesh_prog;
            if (want_prog != active_prog) {
                p_glUseProgram(want_prog);
                GLint tm_loc = custom ? custom->tonemap_loc : r->mesh_tonemap_loc;
                if (tm_loc >= 0) p_glUniform1f(tm_loc, is_mirror_pass ? 1.0f : 0.0f);
                active_prog = want_prog;
                cur_instanced = -1;
            }

            int no_cull = is_mirror_pass || double_sided || ((mat_flags & MAT_DOUBLE_SIDED_FLAG) != 0);
            int want_cull = no_cull ? 0 : 1;
            if (want_cull != last_cull) {
                if (want_cull) glEnable(GL_CULL_FACE);
                else glDisable(GL_CULL_FACE);
                last_cull = want_cull;
            }

            GLuint tex_obj = r->white_tex;
            if (is_mirror_mat && mirror_active) {
                tex_obj = r->mirror_tex;
            } else if (has_tex && tex_id < r->tex_count && r->textures[tex_id].valid) {
                tex_obj = r->textures[tex_id].tex;
            }
            if (tex_obj != last_tex) {
                glBindTexture(GL_TEXTURE_2D, tex_obj);
                last_tex = tex_obj;
            }

            p_glBindBufferRange(GL_UNIFORM_BUFFER, 1, r->mat_ubo, mat_off, UNIFORM_STRIDE);
            p_glBindVertexArray(r->meshes[mesh_id].vao);

            // Hardware GPU instancing: coalesce consecutive matching non-skinned packets (up to 64).
            uint32_t run_len = 1u;
            if (!custom && bone_cnt == 0u && draws_bytes && (size_t)draw_off + 128u <= draws_len) {
                while (i + run_len < packet_count && run_len < 64u) {
                    const uint32_t *q = packets + (size_t)(i + run_len) * PACKET_WORDS;
                    if (q[0] != mesh_id || q[1] != mat_id || q[2] != idx_count || q[6] != 0u ||
                        q[7] != has_tex || q[8] != tex_id || q[9] != double_sided ||
                        q[10] != mat_flags || (size_t)q[3] + 128u > draws_len) {
                        break;
                    }
                    run_len++;
                }
            }

            if (run_len > 1u) {
                for (uint32_t k = 0u; k < run_len; k++) {
                    const uint32_t *q = packets + (size_t)(i + k) * PACKET_WORDS;
                    const uint8_t *src = draws_bytes + (size_t)q[3];
                    memcpy(inst_stage + (size_t)k * 64u, src, 64u);
                    memcpy(inst_stage + 64u * 64u + (size_t)k * 64u, src + 64u, 64u);
                }
                p_glBindBuffer(GL_UNIFORM_BUFFER, r->inst_ubo);
                p_glBufferSubData(GL_UNIFORM_BUFFER, 0, (GLsizeiptr)(run_len * 64u), inst_stage);
                p_glBufferSubData(GL_UNIFORM_BUFFER, (GLintptr)(64u * 64u),
                                  (GLsizeiptr)(run_len * 64u), inst_stage + 64u * 64u);
                if (cur_instanced != 1 && r->mesh_instanced_loc >= 0) {
                    p_glUniform1i(r->mesh_instanced_loc, 1);
                    cur_instanced = 1;
                }
                p_glDrawElementsInstanced(GL_TRIANGLES, (GLsizei)idx_count, GL_UNSIGNED_INT, 0,
                                          (GLsizei)run_len);
                if (!is_mirror_pass) {
                    r->last_instanced_draws++;
                    r->last_instanced_instances += run_len;
                }
                i += run_len - 1u;
            } else {
                if (!custom && cur_instanced != 0 && r->mesh_instanced_loc >= 0) {
                    p_glUniform1i(r->mesh_instanced_loc, 0);
                    cur_instanced = 0;
                }
                p_glBindBufferRange(GL_UNIFORM_BUFFER, 2, r->draw_ubo, draw_off, UNIFORM_STRIDE);
                glDrawElements(GL_TRIANGLES, (GLsizei)idx_count, GL_UNSIGNED_INT, 0);
            }
        }
    }
    if (active_prog == r->mesh_prog && r->mesh_instanced_loc >= 0) {
        p_glUniform1i(r->mesh_instanced_loc, 0);
    }
    glDisable(GL_BLEND);
    glDepthMask(GL_TRUE);
}

static void gl_renderer_render_to_fbo(GlRenderer *r, uintptr_t ctx, uint32_t epoch, int w, int h,
                                      GLuint target_fbo) {
    if (w < 2 || h < 2) return;
    ensure_post_targets(r, w, h);
    sync_static_assets(r, ctx, epoch);

    const void *cam = (const void *)nexus_native_camera_ptr(ctx);
    size_t cam_len = nexus_native_camera_len(ctx);
    const void *sky = (const void *)nexus_native_sky_ptr(ctx);
    size_t sky_len = nexus_native_sky_len(ctx);
    const void *shadow = (const void *)nexus_native_shadow_ptr(ctx);
    size_t shadow_len = nexus_native_shadow_len(ctx);
    int mirror_active = nexus_native_mirror_active(ctx) != 0;
    const void *mcam = (const void *)nexus_native_mirror_camera_ptr(ctx);
    size_t mcam_len = nexus_native_mirror_camera_len(ctx);
    const void *msky = (const void *)nexus_native_mirror_sky_ptr(ctx);
    size_t msky_len = nexus_native_mirror_sky_len(ctx);
    const void *lights = (const void *)nexus_native_lights_ptr(ctx);
    size_t lights_len = nexus_native_lights_len(ctx);
    const void *bones = (const void *)nexus_native_bones_ptr(ctx);
    size_t bones_len = nexus_native_bones_len(ctx);
    const void *draws = (const void *)nexus_native_draws_ptr(ctx);
    size_t draws_len = nexus_native_draws_len(ctx);
    const uint32_t *packets = (const uint32_t *)nexus_native_packets_ptr(ctx);
    uint32_t packet_count = nexus_native_packet_count(ctx);
    const void *lines = (const void *)nexus_native_lines_ptr(ctx);
    size_t lines_len = nexus_native_lines_len(ctx);
    uint32_t line_verts = nexus_native_line_vertex_count(ctx);
    const void *part_vb = (const void *)nexus_native_particle_verts_ptr(ctx);
    size_t part_vb_len = nexus_native_particle_verts_len(ctx);
    const void *part_ib = (const void *)nexus_native_particle_indices_ptr(ctx);
    size_t part_ib_len = nexus_native_particle_indices_len(ctx);
    uint32_t part_idx_count = nexus_native_particle_index_count(ctx);

    upload_dyn_buf(GL_UNIFORM_BUFFER, r->shadow_ubo, shadow, shadow_len, &r->shadow_ubo_cap);
    p_glBindBufferBase(GL_UNIFORM_BUFFER, 5, r->shadow_ubo);
    if (lights && lights_len > 0) {
        size_t clen = lights_len < 512 ? lights_len : 512;
        p_glBindBuffer(GL_UNIFORM_BUFFER, r->lights_ubo);
        p_glBufferSubData(GL_UNIFORM_BUFFER, 0, (GLsizeiptr)clen, lights);
    }
    p_glBindBufferBase(GL_UNIFORM_BUFFER, 4, r->lights_ubo);
    upload_dyn_buf(GL_UNIFORM_BUFFER, r->draw_ubo, draws, draws_len, &r->draw_ubo_cap);

    uint32_t bone_count = (uint32_t)(bones_len >> 6);
    if (bones && bone_count > 0) {
        p_glActiveTexture(GL_TEXTURE1);
        glBindTexture(GL_TEXTURE_2D, r->bone_tex);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        if (bone_count > r->bone_tex_cap) {
            uint32_t nrows = r->bone_tex_cap * 2 > bone_count ? r->bone_tex_cap * 2 : bone_count;
            if (nrows < 512) nrows = 512;
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, 4, (GLsizei)nrows, 0, GL_RGBA, GL_FLOAT, NULL);
            r->bone_tex_cap = nrows;
        }
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 4, (GLsizei)bone_count, GL_RGBA, GL_FLOAT, bones);
    }

    // PASS 1: Directional Shadow Map (with coalesced hardware GPU instancing)
    r->last_instanced_draws = 0u;
    r->last_instanced_instances = 0u;
    const uint8_t *draws_bytes = (const uint8_t *)draws;
    p_glBindBufferBase(GL_UNIFORM_BUFFER, 6, r->inst_ubo);
    p_glBindFramebuffer(GL_FRAMEBUFFER, r->shadow_fbo);
    glViewport(0, 0, SHADOW_SIZE, SHADOW_SIZE);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glDepthMask(GL_TRUE);
    glDisable(GL_CULL_FACE);
    glEnable(GL_POLYGON_OFFSET_FILL);
    glPolygonOffset(1.5f, 2.0f);
    glClear(GL_DEPTH_BUFFER_BIT);
    p_glUseProgram(r->shadow_prog);
    int sh_inst = 0;
    if (r->shadow_instanced_loc >= 0) p_glUniform1i(r->shadow_instanced_loc, 0);
    uint8_t sh_inst_models[64u * 64u];
    for (uint32_t i = 0; i < packet_count; i++) {
        const uint32_t *p = packets + (size_t)i * PACKET_WORDS;
        uint32_t mesh_id = p[0], idx_count = p[2], draw_off = p[3], bone_cnt = p[6], mat_flags = p[10];
        if ((mat_flags & (MAT_MIRROR_FLAG | MAT_WATER_FLAG | MAT_ALPHA_BLEND_FLAG)) != 0) continue;
        if (mesh_id >= r->mesh_count || !r->meshes[mesh_id].valid || idx_count == 0) continue;
        p_glBindVertexArray(r->meshes[mesh_id].vao);
        uint32_t run_len = 1u;
        if (bone_cnt == 0u && draws_bytes && (size_t)draw_off + 64u <= draws_len) {
            while (i + run_len < packet_count && run_len < 64u) {
                const uint32_t *q = packets + (size_t)(i + run_len) * PACKET_WORDS;
                if (q[0] != mesh_id || q[2] != idx_count || q[6] != 0u ||
                    (q[10] & (MAT_MIRROR_FLAG | MAT_WATER_FLAG | MAT_ALPHA_BLEND_FLAG)) != 0 ||
                    (size_t)q[3] + 64u > draws_len) {
                    break;
                }
                run_len++;
            }
        }
        if (run_len > 1u) {
            for (uint32_t k = 0u; k < run_len; k++) {
                const uint32_t *q = packets + (size_t)(i + k) * PACKET_WORDS;
                memcpy(sh_inst_models + (size_t)k * 64u, draws_bytes + (size_t)q[3], 64u);
            }
            p_glBindBuffer(GL_UNIFORM_BUFFER, r->inst_ubo);
            p_glBufferSubData(GL_UNIFORM_BUFFER, 0, (GLsizeiptr)(run_len * 64u), sh_inst_models);
            if (sh_inst != 1 && r->shadow_instanced_loc >= 0) {
                p_glUniform1i(r->shadow_instanced_loc, 1);
                sh_inst = 1;
            }
            p_glDrawElementsInstanced(GL_TRIANGLES, (GLsizei)idx_count, GL_UNSIGNED_INT, 0,
                                      (GLsizei)run_len);
            i += run_len - 1u;
        } else {
            if (sh_inst != 0 && r->shadow_instanced_loc >= 0) {
                p_glUniform1i(r->shadow_instanced_loc, 0);
                sh_inst = 0;
            }
            p_glBindBufferRange(GL_UNIFORM_BUFFER, 2, r->draw_ubo, draw_off, UNIFORM_STRIDE);
            glDrawElements(GL_TRIANGLES, (GLsizei)idx_count, GL_UNSIGNED_INT, 0);
        }
    }
    if (r->shadow_instanced_loc >= 0) p_glUniform1i(r->shadow_instanced_loc, 0);
    glDisable(GL_POLYGON_OFFSET_FILL);

    p_glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D, r->shadow_tex);

    // PASS 2: Planar Mirror
    if (mirror_active && mcam && mcam_len > 0) {
        upload_dyn_buf(GL_UNIFORM_BUFFER, r->cam_ubo, mcam, mcam_len, &r->cam_ubo_cap);
        p_glBindBufferBase(GL_UNIFORM_BUFFER, 0, r->cam_ubo);
        upload_dyn_buf(GL_UNIFORM_BUFFER, r->sky_ubo, msky, msky_len, &r->sky_ubo_cap);
        p_glBindBufferBase(GL_UNIFORM_BUFFER, 3, r->sky_ubo);

        p_glBindFramebuffer(GL_FRAMEBUFFER, r->mirror_fbo);
        glViewport(0, 0, MIRROR_SIZE, MIRROR_SIZE);
        glClearColor(0.14f, 0.22f, 0.36f, 1.0f);
        glClearDepth(1.0);
        glDepthMask(GL_TRUE);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

        glDisable(GL_CULL_FACE);
        glDepthFunc(GL_LEQUAL);
        glDepthMask(GL_FALSE);
        p_glUseProgram(r->sky_prog);
        p_glUniform1f(r->sky_tonemap_loc, 1.0f);
        p_glBindVertexArray(r->sky_vao);
        glDrawArrays(GL_TRIANGLES, 0, 3);

        glDepthMask(GL_TRUE);
        glDepthFunc(GL_LESS);
        draw_scene_meshes(r, packets, packet_count, draws_bytes, draws_len, 0, 1);
    }

    // PASS 3: Main HDR Scene Pass
    upload_dyn_buf(GL_UNIFORM_BUFFER, r->cam_ubo, cam, cam_len, &r->cam_ubo_cap);
    p_glBindBufferBase(GL_UNIFORM_BUFFER, 0, r->cam_ubo);
    upload_dyn_buf(GL_UNIFORM_BUFFER, r->sky_ubo, sky, sky_len, &r->sky_ubo_cap);
    p_glBindBufferBase(GL_UNIFORM_BUFFER, 3, r->sky_ubo);

    p_glBindFramebuffer(GL_FRAMEBUFFER, r->scene_fbo);
    glViewport(0, 0, w, h);
    glClearColor(0.12f, 0.22f, 0.42f, 1.0f);
    glClearDepth(1.0);
    glDepthMask(GL_TRUE);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

    glDisable(GL_CULL_FACE);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LEQUAL);
    glDepthMask(GL_FALSE);
    p_glUseProgram(r->sky_prog);
    p_glUniform1f(r->sky_tonemap_loc, 0.0f);
    p_glBindVertexArray(r->sky_vao);
    glDrawArrays(GL_TRIANGLES, 0, 3);

    glDepthMask(GL_TRUE);
    glDepthFunc(GL_LESS);
    glFrontFace(GL_CCW);
    glCullFace(GL_BACK);
    draw_scene_meshes(r, packets, packet_count, draws_bytes, draws_len, mirror_active, 0);

    // PASS 4: Additive GPU Particles
    if (part_idx_count > 0 && part_vb && part_vb_len > 0 && part_ib && part_ib_len > 0) {
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE);
        glDisable(GL_CULL_FACE);
        glDepthMask(GL_FALSE);
        glDepthFunc(GL_LEQUAL);
        p_glUseProgram(r->part_prog);
        int32_t ptid = nexus_native_particle_tex_id(ctx);
        p_glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D,
                      (ptid >= 0 && (size_t)ptid < r->tex_count && r->textures[ptid].valid)
                          ? r->textures[ptid].tex : r->white_tex);
        p_glBindVertexArray(r->part_vao);
        upload_dyn_buf(GL_ARRAY_BUFFER, r->part_vbo, part_vb, part_vb_len, &r->part_vbo_cap);
        upload_dyn_buf(GL_ELEMENT_ARRAY_BUFFER, r->part_ibo, part_ib, part_ib_len, &r->part_ibo_cap);
        glDrawElements(GL_TRIANGLES, (GLsizei)part_idx_count, GL_UNSIGNED_INT, 0);
        glDisable(GL_BLEND);
        glDepthMask(GL_TRUE);
    }

    // PASS 5: 3D Lasers & Debug Lines
    if (line_verts > 0 && lines && lines_len > 0) {
        glDisable(GL_CULL_FACE);
        glDepthMask(GL_FALSE);
        glDepthFunc(GL_LEQUAL);
        p_glUseProgram(r->line_prog);
        p_glBindVertexArray(r->line_vao);
        upload_dyn_buf(GL_ARRAY_BUFFER, r->line_vbo, lines, lines_len, &r->line_vbo_cap);
        glDrawArrays(GL_LINES, 0, (GLsizei)line_verts);
        glDepthMask(GL_TRUE);
    }

    // PASS 6: Half-Res Emissive Bloom + ACES Filmic Composite
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_BLEND);
    p_glBindVertexArray(r->sky_vao);
    float b_thresh = 0.96f, b_intens = 0.30f;
    float tx = 1.0f / (float)r->bloom_w;
    float ty = 1.0f / (float)r->bloom_h;

    p_glBindFramebuffer(GL_FRAMEBUFFER, r->bloom_fbo_a);
    glViewport(0, 0, r->bloom_w, r->bloom_h);
    p_glUseProgram(r->bloom_thresh_prog);
    p_glUniform4f(r->bloom_thresh_params_loc, b_thresh, b_intens, 1.06f, 0.14f);
    p_glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, r->scene_color_tex);
    glDrawArrays(GL_TRIANGLES, 0, 3);

    p_glBindFramebuffer(GL_FRAMEBUFFER, r->bloom_fbo_b);
    p_glUseProgram(r->bloom_blur_prog);
    p_glUniform4f(r->bloom_blur_dir_loc, 1.0f, 0.0f, tx, ty);
    glBindTexture(GL_TEXTURE_2D, r->bloom_tex_a);
    glDrawArrays(GL_TRIANGLES, 0, 3);

    p_glBindFramebuffer(GL_FRAMEBUFFER, r->bloom_fbo_a);
    p_glUniform4f(r->bloom_blur_dir_loc, 0.0f, 1.0f, tx, ty);
    glBindTexture(GL_TEXTURE_2D, r->bloom_tex_b);
    glDrawArrays(GL_TRIANGLES, 0, 3);

    p_glBindFramebuffer(GL_FRAMEBUFFER, target_fbo);
    glViewport(0, 0, w, h);
    p_glUseProgram(r->bloom_comp_prog);
    p_glUniform4f(r->bloom_comp_params_loc, b_thresh, b_intens, 1.06f, 0.14f);
    p_glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, r->scene_color_tex);
    p_glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, r->bloom_tex_a);
    glDrawArrays(GL_TRIANGLES, 0, 3);

    p_glBindVertexArray(0);
}

static void gl_renderer_render(GlRenderer *r, uintptr_t ctx, uint32_t epoch, int w, int h) {
    gl_renderer_render_to_fbo(r, ctx, epoch, w, h, 0);
}

// =========================================================================
// SDL2 Key -> Canonical Evdev Keycode Mapping for `worldspace_ui.glorious`
// =========================================================================

static uint32_t sdl_key_to_ws_code(SDL_Keycode sym) {
    switch (sym) {
        case SDLK_ESCAPE:    return WS_KEY_ESCAPE;
        case SDLK_BACKSPACE: return WS_KEY_BACKSPACE;
        case SDLK_TAB:       return WS_KEY_TAB;
        case SDLK_RETURN:
        case SDLK_KP_ENTER:  return WS_KEY_ENTER;
        case SDLK_BACKQUOTE: return WS_KEY_GRAVE;
        case SDLK_i:         return WS_KEY_I;
        case SDLK_k:         return WS_KEY_K;
        case SDLK_m:         return WS_KEY_M;
        case SDLK_a:         return WS_KEY_A;
        case SDLK_c:         return WS_KEY_C;
        case SDLK_HOME:      return WS_KEY_HOME;
        case SDLK_END:       return WS_KEY_END;
        case SDLK_UP:        return WS_KEY_UP;
        case SDLK_DOWN:      return WS_KEY_DOWN;
        case SDLK_LEFT:      return WS_KEY_LEFT;
        case SDLK_RIGHT:     return WS_KEY_RIGHT;
        case SDLK_DELETE:    return WS_KEY_DELETE;
        default:             return 0u;
    }
}

static uint32_t poll_movement_keys(int ui_open) {
    if (ui_open) return 0u;
    const Uint8 *ks = SDL_GetKeyboardState(NULL);
    uint32_t m = 0u;
    if (ks[SDL_SCANCODE_W]) m |= KEY_W;
    if (ks[SDL_SCANCODE_S]) m |= KEY_S;
    if (ks[SDL_SCANCODE_A]) m |= KEY_A;
    if (ks[SDL_SCANCODE_D]) m |= KEY_D;
    if (ks[SDL_SCANCODE_SPACE]) m |= KEY_JUMP;
    if (ks[SDL_SCANCODE_LSHIFT] || ks[SDL_SCANCODE_RSHIFT]) m |= KEY_SPRINT;
    if (ks[SDL_SCANCODE_C]) m |= KEY_CROUCH;
    if (ks[SDL_SCANCODE_Q]) m |= KEY_ROT_LEFT;
    return m;
}

static void set_pointer_lock(SDL_Window *win, int *locked, int want, int is_hidden) {
    if (*locked == want) return;
    *locked = want;
    if (is_hidden) return;
    SDL_SetRelativeMouseMode(want ? SDL_TRUE : SDL_FALSE);
    SDL_SetWindowGrab(win, want ? SDL_TRUE : SDL_FALSE);
    if (want) {
        int dummy_x = 0, dummy_y = 0;
        SDL_GetRelativeMouseState(&dummy_x, &dummy_y);
    }
}

// =========================================================================
// Optional Automated Verification Driver (`NEXUS_DRIVE_DIR=<dir>`)
// =========================================================================

static int drive_save_ppm(const char *dir, const char *name, int w, int h) {
    if (!dir || !dir[0] || w < 2 || h < 2) return 0;
    glFinish();
    p_glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glReadBuffer(GL_BACK);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    size_t row_bytes = (size_t)w * 3u;
    uint8_t *buf = (uint8_t *)malloc(row_bytes * (size_t)h);
    if (!buf) return 0;
    glReadPixels(0, 0, w, h, GL_RGB, GL_UNSIGNED_BYTE, buf);
    char path[1024];
    snprintf(path, sizeof(path), "%s/%s.ppm", dir, name);
    FILE *fp = fopen(path, "wb");
    if (!fp) {
        free(buf);
        return 0;
    }
    fprintf(fp, "P6\n%d %d\n255\n", w, h);
    for (int y = h - 1; y >= 0; y--) {
        fwrite(buf + (size_t)y * row_bytes, 1, row_bytes, fp);
    }
    fclose(fp);
    free(buf);
    return 1;
}

static void drive_log_telemetry(FILE *logf, uintptr_t ctx, const char *tag,
                                int pointer_locked, int draw_w, int draw_h) {
    GLenum err = glGetError();
    float fps = nexus_native_fps(ctx);
    int ui_open = nexus_native_ws_ui_has_any_open(ctx);
    int text_foc = nexus_native_ws_ui_is_text_focused(ctx);
    uint32_t mcp_port = nexus_native_mcp_port(ctx);
    uint32_t pkts = nexus_native_packet_count(ctx);
    uint32_t meshes = nexus_native_mesh_count(ctx);
    uint32_t texs = nexus_native_texture_count(ctx);
    char line[512];
    snprintf(line, sizeof(line),
             "[DRIVE] shot=%s size=%dx%d fps=%.1f pointer_locked=%d ui_open=%d "
             "text_focused=%d mcp_port=%u draw_packets=%u meshes=%u textures=%u gl_error=0x%x\n",
             tag, draw_w, draw_h, fps, pointer_locked, ui_open, text_foc,
             mcp_port, pkts, meshes, texs, (unsigned)err);
    fputs(line, stdout);
    fflush(stdout);
    if (logf) {
        fputs(line, logf);
        fflush(logf);
    }
}

// =========================================================================
// Unified Desktop Host Runtime (Relay, PKARR, Persistence, Audio, Drop, Shaders)
// =========================================================================

typedef struct {
    uintptr_t ctx;
    GlRenderer *renderer;
    SDL_Window *win;
    SDL_GLContext gl_ctx;
    char exe_dir[1024];
    char data_dir[1024];
    char room_slug[128];
    char relay_url[512];
    char explicit_host_hex[128];
    int offline_mode;
    int explicit_relay;
    int is_hidden;
    int cli_mute;

    NexusWsClient ws;
    NexusPkarrJob pkarr;
    NexusPkarrJob arch_pkarr;
    int relay_fallback_idx;
    uint64_t last_keepalive_ms;
    uint64_t last_pkarr_step_ms;
    uint64_t last_pkarr_publish_ms;
    uint64_t last_seen_pkarr_ts_us;
    uint64_t last_arch_pkarr_step_ms;
    uint64_t last_seen_arch_ts_us;

    uint64_t last_autosave_ms;
    uint64_t last_saved_merkle;
    int has_saved_merkle;

    int live_shader_count;
    int snapshot_save_count;
    int snapshot_restore_cells;
    int dropped_file_count;
    uint32_t voice_rx_frames;
    float voice_rx_last_rms;

    NexusNativeAudio audio;
    NexusNativeScreen screen;

#ifdef NEXUS_ENABLE_OPENXR
    NexusOpenXrContext xr;
    NexusOpenXrFrame xr_frame;
    GLuint xr_eye_fbo;
    int xr_active;
    uint32_t xr_frames_submitted;
#endif

    // Non-blocking native file dialog child process (`zenity`/`kdialog`)
    pid_t picker_pid;
    int picker_pipe_fd;
    char picker_buf[1024];
    size_t picker_len;
} NexusHostState;

static uint64_t host_now_ms(void) {
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (uint64_t)tv.tv_sec * 1000ULL + (uint64_t)(tv.tv_usec / 1000);
}

static void host_resolve_exe_dir(char *out, size_t cap) {
    out[0] = '\0';
    ssize_t n = readlink("/proc/self/exe", out, cap - 1);
    if (n <= 0) return;
    out[n] = '\0';
    char *slash = strrchr(out, '/');
    if (slash) *slash = '\0';
}

static void host_set_status(NexusHostState *h, const char *msg) {
    if (!h || !h->ctx || !msg) return;
    nexus_native_set_status_msg(h->ctx, (uintptr_t)msg, strlen(msg));
}

static int host_save_snapshot(NexusHostState *h, int quiet) {
    if (!h || !h->ctx) return 0;
    size_t len = nexus_native_db_export_snapshot(h->ctx);
    const uint8_t *ptr = (const uint8_t *)nexus_native_out_buf_ptr(h->ctx);
    if (!ptr || len < 8) return 0;
    char path[1024];
    nexus_world_snapshot_path(h->data_dir, h->room_slug, path, sizeof(path));
    if (!nexus_write_file_atomic(path, ptr, len)) return 0;
    h->last_saved_merkle = nexus_native_db_merkle_u64(h->ctx);
    h->has_saved_merkle = 1;
    h->snapshot_save_count++;
    if (!quiet) {
        char msg[160];
        snprintf(msg, sizeof(msg), "Saved NexusDb (%zuB) to disk", len);
        host_set_status(h, msg);
    }
    return 1;
}

static int host_restore_snapshot(NexusHostState *h) {
    if (!h || !h->ctx) return 0;
    char path[1024];
    nexus_world_snapshot_path(h->data_dir, h->room_slug, path, sizeof(path));
    size_t len = 0;
    uint8_t *blob = nexus_read_file_all(path, &len);
    int applied = 0;
    if (blob && len >= 8) {
        applied = (int)nexus_native_db_import_snapshot(h->ctx, (uintptr_t)blob, len);
        h->snapshot_restore_cells = applied;
        if (applied > 0) {
            char msg[160];
            snprintf(msg, sizeof(msg), "Restored %d NexusDb cells from disk", applied);
            host_set_status(h, msg);
        }
    }
    if (blob) free(blob);
    h->last_saved_merkle = nexus_native_db_merkle_u64(h->ctx);
    h->has_saved_merkle = 1;
    h->last_autosave_ms = host_now_ms();
    return applied;
}

static void host_flush_relay_tx(NexusHostState *h) {
    if (!h || !h->ctx || h->ws.state != WS_OPEN) return;
    for (int guard = 0; guard < 64; guard++) {
        size_t len = nexus_native_relay_poll_tx_len(h->ctx);
        if (len == 0) break;
        const uint8_t *ptr = (const uint8_t *)nexus_native_relay_poll_tx_ptr(h->ctx);
        if (ptr && len > 0) {
            nexus_ws_send_binary(&h->ws, ptr, len);
        }
        nexus_native_relay_poll_tx_pop(h->ctx);
        if (h->ws.state != WS_OPEN) break;
    }
}

static void host_ws_on_binary(const uint8_t *data, size_t len, void *user) {
    NexusHostState *h = (NexusHostState *)user;
    if (!h || !h->ctx || !data || len == 0) return;
    nexus_native_relay_on_ws_frame(h->ctx, (uintptr_t)data, len);
    host_flush_relay_tx(h);
    for (int g = 0; g < 16; g++) {
        size_t glen = nexus_native_relay_poll_gone(h->ctx);
        if (glen == 0) break;
        h->last_pkarr_publish_ms = 0;
        h->last_pkarr_step_ms = 0;
    }
}

static int host_is_loopback_relay(const char *url) {
    if (!url) return 0;
    return (strstr(url, "127.0.0.1") != NULL || strstr(url, "localhost") != NULL ||
            strstr(url, "[::1]") != NULL);
}

static void host_connect_relay(NexusHostState *h, const char *url) {
    if (!h || !h->ctx || h->offline_mode) return;
    const char *target = (url && url[0]) ? url : NEXUS_DEFAULT_IROH_RELAYS[0];
    if (target != h->relay_url) {
        snprintf(h->relay_url, sizeof(h->relay_url), "%s", target);
    }
    nexus_native_relay_set_url(h->ctx, (uintptr_t)h->relay_url, strlen(h->relay_url));
    uint64_t now = host_now_ms();
    h->last_keepalive_ms = now;
    h->last_pkarr_step_ms = 0;
    h->last_pkarr_publish_ms = 0;
    if (nexus_ws_connect(&h->ws, h->relay_url, now)) {
        host_set_status(h, "Connecting to Iroh Relay...");
    } else {
        host_set_status(h, "Offline / Local P2P");
    }
}

static int host_resolve_pkarr_url(uintptr_t ctx, const char *slug, char *out, size_t out_cap) {
    if (!ctx || !slug || !out || out_cap < 32) return 0;
    out[0] = '\0';
    size_t ulen = nexus_native_room_pkarr_url(ctx, (uintptr_t)slug, strlen(slug));
    if (ulen == 0 || ulen >= out_cap) return 0;
    const char *raw = (const char *)nexus_native_out_buf_ptr(ctx);
    if (!raw) return 0;
    const char *ov = getenv("NEXUS_PKARR_BASE");
    if (ov && ov[0]) {
        const char *marker = strstr(raw, "/pkarr/");
        if (marker && (size_t)(marker - raw) < ulen) {
            size_t tail_off = (size_t)(marker - raw) + 7u;
            size_t tail_len = (ulen > tail_off) ? (ulen - tail_off) : 0u;
            size_t ov_len = strlen(ov);
            while (ov_len > 0 && ov[ov_len - 1] == '/') ov_len--;
            if (ov_len + 1u + tail_len < out_cap) {
                memcpy(out, ov, ov_len);
                out[ov_len] = '/';
                memcpy(out + ov_len + 1u, raw + tail_off, tail_len);
                out[ov_len + 1u + tail_len] = '\0';
                return 1;
            }
        }
    }
    memcpy(out, raw, ulen);
    out[ulen] = '\0';
    return 1;
}

static void host_handle_arch_pkarr_done(NexusHostState *h) {
    if (!h || !h->ctx) return;
    if (h->arch_pkarr.is_put) return;
    char csv[256] = {0};
    size_t csv_len = 0;
    int dialed_any = 0;

    if (h->arch_pkarr.ok && h->arch_pkarr.resp_len > 0) {
        int ok = nexus_native_verify_archipelago_pkarr(
            h->ctx, (uintptr_t)h->arch_pkarr.resp_body, h->arch_pkarr.resp_len
        );
        if (ok) {
            size_t olen = nexus_native_out_buf_len(h->ctx);
            const char *optr = (const char *)nexus_native_out_buf_ptr(h->ctx);
            if (optr && olen > 0) {
                char *copy = (char *)malloc(olen + 1);
                if (copy) {
                    memcpy(copy, optr, olen);
                    copy[olen] = '\0';
                    size_t mlen = nexus_native_relay_my_node_id(h->ctx);
                    char my_id[128] = {0};
                    if (mlen > 0 && mlen < sizeof(my_id)) {
                        memcpy(my_id, (const char *)nexus_native_out_buf_ptr(h->ctx), mlen);
                        my_id[mlen] = '\0';
                    }
                    char *savep = NULL;
                    char *line0 = strtok_r(copy, "\n", &savep);
                    char *line1 = strtok_r(NULL, "\n", &savep);
                    uint64_t ts_us = line0 ? (uint64_t)strtoull(line0, NULL, 10) : 0ULL;
                    if (ts_us > h->last_seen_arch_ts_us) h->last_seen_arch_ts_us = ts_us;
                    uint64_t now_ms = host_now_ms();
                    uint64_t rec_ms = ts_us / 1000ULL;
                    int fresh = (ts_us > 0 &&
                                 ((now_ms >= rec_ms ? (now_ms - rec_ms) : (rec_ms - now_ms)) < 120000ULL));
                    if (fresh) {
                        int added = 0;
                        char *peer = NULL;
                        while ((peer = strtok_r(NULL, "\n", &savep)) != NULL) {
                            if (strlen(peer) == 64 && strcmp(peer, my_id) != 0) {
                                if (!line1 || !line1[0] || strcmp(line1, h->relay_url) == 0) {
                                    if (nexus_native_relay_dial_host(h->ctx, (uintptr_t)peer, 64)) {
                                        dialed_any = 1;
                                    }
                                }
                                if (added < 3 && csv_len + 66 < sizeof(csv)) {
                                    if (added > 0) csv[csv_len++] = ',';
                                    memcpy(csv + csv_len, peer, 64);
                                    csv_len += 64;
                                    csv[csv_len] = '\0';
                                    added++;
                                }
                            }
                        }
                    }
                    free(copy);
                }
            }
        }
    }
    if (dialed_any) host_flush_relay_tx(h);

    // Publish ourselves + up to 3 active public world hosts to `nexus-archipelago-v1`.
    char pkurl[512] = {0};
    if (!host_resolve_pkarr_url(h->ctx, "nexus-archipelago-v1", pkurl, sizeof(pkurl))) return;
    uint64_t pub_us = host_now_ms() * 1000ULL;
    if (pub_us <= h->last_seen_arch_ts_us) pub_us = h->last_seen_arch_ts_us + 1000ULL;
    h->last_seen_arch_ts_us = pub_us;
    size_t plen = nexus_native_encode_archipelago_pkarr(
        h->ctx, pub_us, 60u, csv_len > 0 ? (uintptr_t)csv : 0, csv_len
    );
    const uint8_t *pbuf = (const uint8_t *)nexus_native_out_buf_ptr(h->ctx);
    if (pbuf && plen > 0) {
        nexus_pkarr_start(&h->arch_pkarr, pkurl, 1, pbuf, plen);
    }
}

static void host_handle_pkarr_done(NexusHostState *h) {
    if (!h || !h->ctx) return;
    if (h->pkarr.is_put) {
        if (h->pkarr.ok) h->last_pkarr_publish_ms = host_now_ms();
        return;
    }
    if (!h->pkarr.ok || h->pkarr.resp_len == 0) {
        // No record found -> publish ourselves as room host
        uint64_t now_us = host_now_ms() * 1000ULL;
        if (now_us <= h->last_seen_pkarr_ts_us) now_us = h->last_seen_pkarr_ts_us + 1000ULL;
        h->last_seen_pkarr_ts_us = now_us;
        char pkurl[512] = {0};
        host_resolve_pkarr_url(h->ctx, h->room_slug, pkurl, sizeof(pkurl));
        size_t plen = nexus_native_encode_pkarr_payload(h->ctx, now_us, 60u, 0, 0);
        const uint8_t *pbuf = (const uint8_t *)nexus_native_out_buf_ptr(h->ctx);
        if (pkurl[0] && pbuf && plen > 0) {
            nexus_pkarr_start(&h->pkarr, pkurl, 1, pbuf, plen);
        }
        return;
    }

    int ok = nexus_native_verify_pkarr_payload(h->ctx, (uintptr_t)h->pkarr.resp_body, h->pkarr.resp_len);
    if (!ok) return;
    size_t olen = nexus_native_out_buf_len(h->ctx);
    const char *optr = (const char *)nexus_native_out_buf_ptr(h->ctx);
    if (!optr || olen == 0) return;
    char *copy = (char *)malloc(olen + 1);
    if (!copy) return;
    memcpy(copy, optr, olen);
    copy[olen] = '\0';

    size_t mlen = nexus_native_relay_my_node_id(h->ctx);
    char my_id[128] = {0};
    if (mlen > 0 && mlen < sizeof(my_id)) {
        memcpy(my_id, (const char *)nexus_native_out_buf_ptr(h->ctx), mlen);
        my_id[mlen] = '\0';
    }

    char *savep = NULL;
    char *line0 = strtok_r(copy, "\n", &savep); // ts_us
    char *line1 = strtok_r(NULL, "\n", &savep); // relay_url
    uint64_t ts_us = line0 ? (uint64_t)strtoull(line0, NULL, 10) : 0ULL;
    if (ts_us > h->last_seen_pkarr_ts_us) h->last_seen_pkarr_ts_us = ts_us;
    uint64_t now_ms = host_now_ms();
    uint64_t rec_ms = ts_us / 1000ULL;
    int fresh = (ts_us > 0 && ((now_ms >= rec_ms ? (now_ms - rec_ms) : (rec_ms - now_ms)) < 120000ULL));

    int dialed_any = 0;
    if (fresh) {
        if (line1 && line1[0] && !h->explicit_relay && strcmp(line1, h->relay_url) != 0) {
            char *first_peer = strtok_r(NULL, "\n", &savep);
            if (first_peer && strlen(first_peer) == 64 && strcmp(first_peer, my_id) != 0) {
                snprintf(h->explicit_host_hex, sizeof(h->explicit_host_hex), "%s", first_peer);
                host_connect_relay(h, line1);
                free(copy);
                return;
            }
        }
        char *peer = NULL;
        while ((peer = strtok_r(NULL, "\n", &savep)) != NULL) {
            if (strlen(peer) == 64 && strcmp(peer, my_id) != 0) {
                if (nexus_native_relay_dial_host(h->ctx, (uintptr_t)peer, 64)) {
                    dialed_any = 1;
                }
            }
        }
    }
    free(copy);
    if (dialed_any) {
        host_flush_relay_tx(h);
    } else {
        // Stale or only ourselves -> publish ourselves as host
        uint64_t pub_us = host_now_ms() * 1000ULL;
        if (pub_us <= h->last_seen_pkarr_ts_us) pub_us = h->last_seen_pkarr_ts_us + 1000ULL;
        h->last_seen_pkarr_ts_us = pub_us;
        char pkurl[512] = {0};
        host_resolve_pkarr_url(h->ctx, h->room_slug, pkurl, sizeof(pkurl));
        size_t plen = nexus_native_encode_pkarr_payload(h->ctx, pub_us, 60u, 0, 0);
        const uint8_t *pbuf = (const uint8_t *)nexus_native_out_buf_ptr(h->ctx);
        if (pkurl[0] && pbuf && plen > 0) {
            nexus_pkarr_start(&h->pkarr, pkurl, 1, pbuf, plen);
        }
    }
}

static void host_pump_network(NexusHostState *h) {
    if (!h || !h->ctx || h->offline_mode) return;
    uint64_t now = host_now_ms();
    nexus_ws_poll(&h->ws, now, host_ws_on_binary, h);

    if (h->ws.just_opened) {
        h->ws.just_opened = 0;
        const char *proto = h->ws.protocol[0] ? h->ws.protocol : "iroh-relay-v3";
        nexus_native_relay_set_protocol(h->ctx, (uintptr_t)proto, strlen(proto));
        if (h->explicit_host_hex[0]) {
            nexus_native_relay_dial_host(h->ctx, (uintptr_t)h->explicit_host_hex,
                                         strlen(h->explicit_host_hex));
        }
        host_flush_relay_tx(h);
        h->last_keepalive_ms = now;
        h->last_pkarr_step_ms = 0;
    }

    if (h->ws.state == WS_OPEN) {
        host_flush_relay_tx(h);
        if (now >= h->last_keepalive_ms + 15000ULL) {
            h->last_keepalive_ms = now;
            nexus_native_relay_keepalive(h->ctx);
            host_flush_relay_tx(h);
        }
        for (int a = 0; a < 2; a++) {
            if (!nexus_native_poll_incoming_asset(h->ctx)) break;
        }
        if (nexus_pkarr_poll_done(&h->pkarr)) {
            host_handle_pkarr_done(h);
        }
        if (nexus_pkarr_poll_done(&h->arch_pkarr)) {
            host_handle_arch_pkarr_done(h);
        }
        int allow_pkarr = (!host_is_loopback_relay(h->relay_url)) ||
                          (getenv("NEXUS_PKARR_ENABLE") && atoi(getenv("NEXUS_PKARR_ENABLE")) != 0) ||
                          (getenv("NEXUS_PKARR_BASE") && getenv("NEXUS_PKARR_BASE")[0] != '\0');
        if (allow_pkarr && !h->arch_pkarr.busy && nexus_native_relay_connected(h->ctx)) {
            if (h->last_arch_pkarr_step_ms == 0 || now >= h->last_arch_pkarr_step_ms + 8000ULL) {
                h->last_arch_pkarr_step_ms = now;
                char arch_url[512] = {0};
                if (host_resolve_pkarr_url(h->ctx, "nexus-archipelago-v1", arch_url, sizeof(arch_url))) {
                    nexus_pkarr_start(&h->arch_pkarr, arch_url, 0, NULL, 0);
                }
            }
        }
        if (allow_pkarr && !h->pkarr.busy && nexus_native_relay_connected(h->ctx)) {
            uint32_t gpeers = nexus_native_relay_gossip_peer_count(h->ctx);
            uint64_t interval = gpeers > 0 ? 25000ULL : 3000ULL;
            if (h->last_pkarr_step_ms == 0 || now >= h->last_pkarr_step_ms + interval) {
                h->last_pkarr_step_ms = now;
                if (h->explicit_host_hex[0]) {
                    if (gpeers == 0) {
                        nexus_native_relay_dial_host(h->ctx, (uintptr_t)h->explicit_host_hex,
                                                     strlen(h->explicit_host_hex));
                        host_flush_relay_tx(h);
                    }
                } else if (gpeers > 0) {
                    if (now >= h->last_pkarr_publish_ms + 25000ULL) {
                        size_t clen = nexus_native_relay_gossip_peers_csv(h->ctx);
                        char csv[512] = {0};
                        if (clen > 0 && clen < sizeof(csv)) {
                            memcpy(csv, (const char *)nexus_native_out_buf_ptr(h->ctx), clen);
                            csv[clen] = '\0';
                        }
                        char pkurl[512] = {0};
                        host_resolve_pkarr_url(h->ctx, h->room_slug, pkurl, sizeof(pkurl));
                        uint64_t ts_us = now * 1000ULL;
                        if (ts_us <= h->last_seen_pkarr_ts_us) ts_us = h->last_seen_pkarr_ts_us + 1000ULL;
                        h->last_seen_pkarr_ts_us = ts_us;
                        size_t plen = nexus_native_encode_pkarr_payload(h->ctx, ts_us, 60u,
                                                                        (uintptr_t)csv, strlen(csv));
                        const uint8_t *pbuf = (const uint8_t *)nexus_native_out_buf_ptr(h->ctx);
                        if (pkurl[0] && pbuf && plen > 0) {
                            nexus_pkarr_start(&h->pkarr, pkurl, 1, pbuf, plen);
                        }
                    }
                } else {
                    char pkurl[512] = {0};
                    host_resolve_pkarr_url(h->ctx, h->room_slug, pkurl, sizeof(pkurl));
                    if (pkurl[0]) {
                        nexus_pkarr_start(&h->pkarr, pkurl, 0, NULL, 0);
                    }
                }
            }
        }
    } else if (h->ws.state == WS_CLOSED && !h->ws.opened_once && !h->explicit_relay &&
               h->relay_fallback_idx + 1 < NEXUS_DEFAULT_IROH_RELAY_COUNT) {
        h->relay_fallback_idx++;
        host_connect_relay(h, NEXUS_DEFAULT_IROH_RELAYS[h->relay_fallback_idx]);
    }
}

static int host_apply_shader_preset(NexusHostState *h, const char *name) {
    if (!h || !h->ctx || !h->renderer || !name || !name[0]) return 0;
    size_t slen = nexus_native_shader_preset_source(h->ctx, (uintptr_t)name, strlen(name));
    const char *sptr = (const char *)nexus_native_out_buf_ptr(h->ctx);
    if (!sptr || slen == 0) return 0;
    char *src = (char *)malloc(slen + 1);
    if (!src) return 0;
    memcpy(src, sptr, slen);
    src[slen] = '\0';
    int ok = nexus_native_compile_live_shader(h->ctx, (uintptr_t)src, slen);
    free(src);
    if (!ok) return 0;
    int32_t mat_id = nexus_native_last_shader_mat_id(h->ctx);
    size_t glen = nexus_native_out_buf_len(h->ctx);
    const char *gptr = (const char *)nexus_native_out_buf_ptr(h->ctx);
    if (mat_id < 0 || !gptr || glen == 0) return 0;
    char *glsl = (char *)malloc(glen + 1);
    if (!glsl) return 0;
    memcpy(glsl, gptr, glen);
    glsl[glen] = '\0';
    int gl_ok = gl_renderer_set_live_shader(h->renderer, (uint32_t)mat_id, glsl);
    free(glsl);
    if (gl_ok) {
        h->live_shader_count++;
        char msg[128];
        snprintf(msg, sizeof(msg), "Applied #[gpu] shader: %s", name);
        host_set_status(h, msg);
        host_flush_relay_tx(h);
    }
    return gl_ok;
}

static void host_poll_remote_shaders(NexusHostState *h) {
    if (!h || !h->ctx || !h->renderer) return;
    for (int i = 0; i < 4; i++) {
        if (!nexus_native_poll_remote_shader(h->ctx)) break;
        int32_t mat_id = nexus_native_last_shader_mat_id(h->ctx);
        size_t glen = nexus_native_out_buf_len(h->ctx);
        const char *gptr = (const char *)nexus_native_out_buf_ptr(h->ctx);
        if (mat_id >= 0 && gptr && glen > 0) {
            char *glsl = (char *)malloc(glen + 1);
            if (glsl) {
                memcpy(glsl, gptr, glen);
                glsl[glen] = '\0';
                if (gl_renderer_set_live_shader(h->renderer, (uint32_t)mat_id, glsl)) {
                    h->live_shader_count++;
                }
                free(glsl);
            }
        }
    }
}

static int str_ends_with_ci(const char *s, const char *suffix) {
    size_t slen = strlen(s), suflen = strlen(suffix);
    if (slen < suflen) return 0;
    const char *p = s + slen - suflen;
    for (size_t i = 0; i < suflen; i++) {
        if (tolower((unsigned char)p[i]) != tolower((unsigned char)suffix[i])) return 0;
    }
    return 1;
}

static int host_handle_dropped_file(NexusHostState *h, const char *path) {
    if (!h || !h->ctx || !path || !path[0]) return 0;
    size_t len = 0;
    uint8_t *bytes = nexus_read_file_all(path, &len);
    if (!bytes || len == 0) {
        host_set_status(h, "Failed to read dropped file");
        return 0;
    }
    const char *base = strrchr(path, '/');
    base = base ? (base + 1) : path;
    int ok = 0;
    if (str_ends_with_ci(base, ".vrm")) {
        ok = nexus_native_load_vrm_bytes(h->ctx, (uintptr_t)bytes, len, (uintptr_t)base, strlen(base));
    } else if (str_ends_with_ci(base, ".glb")) {
        ok = nexus_native_load_glb_prop(h->ctx, (uintptr_t)bytes, len, (uintptr_t)base, strlen(base));
    } else if (str_ends_with_ci(base, ".nxworld")) {
        ok = nexus_native_import_world_bytes(h->ctx, (uintptr_t)bytes, len);
    } else if (str_ends_with_ci(base, ".nxslot")) {
        ok = nexus_native_import_slot_bytes(h->ctx, (uintptr_t)bytes, len);
    } else {
        host_set_status(h, "Unsupported drop format (use .vrm/.glb/.nxworld/.nxslot)");
    }
    free(bytes);
    if (ok) {
        h->dropped_file_count++;
        host_flush_relay_tx(h);
    }
    return ok;
}

static void host_launch_file_picker(NexusHostState *h) {
    if (!h) return;
    if (h->is_hidden) {
        host_set_status(h, "Drag & drop .vrm/.glb/.nxworld/.nxslot onto the window");
        return;
    }
    if (h->picker_pid > 0) return; // Already open
    int pfd[2];
    if (pipe(pfd) != 0) {
        host_set_status(h, "Drop .vrm/.glb/.nxworld/.nxslot onto the window");
        return;
    }
    pid_t pid = fork();
    if (pid == 0) {
        close(pfd[0]);
        dup2(pfd[1], STDOUT_FILENO);
        close(pfd[1]);
        int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) { dup2(devnull, STDERR_FILENO); close(devnull); }
        execlp("zenity", "zenity", "--file-selection", "--title=Open Nexus Asset",
               "--file-filter=Nexus Assets | *.vrm *.glb *.nxworld *.nxslot", (char *)NULL);
        execlp("kdialog", "kdialog", "--getopenfilename", ".",
               "*.vrm *.glb *.nxworld *.nxslot", (char *)NULL);
        _exit(127);
    } else if (pid > 0) {
        close(pfd[1]);
        int fl = fcntl(pfd[0], F_GETFL, 0);
        if (fl >= 0) fcntl(pfd[0], F_SETFL, fl | O_NONBLOCK);
        h->picker_pid = pid;
        h->picker_pipe_fd = pfd[0];
        h->picker_len = 0;
        h->picker_buf[0] = '\0';
    } else {
        close(pfd[0]);
        close(pfd[1]);
        host_set_status(h, "Drop .vrm/.glb/.nxworld/.nxslot onto the window");
    }
}

static void host_poll_file_picker(NexusHostState *h) {
    if (!h || h->picker_pid <= 0) return;
    if (h->picker_pipe_fd >= 0) {
        char tmp[256];
        ssize_t n = read(h->picker_pipe_fd, tmp, sizeof(tmp));
        while (n > 0) {
            size_t avail = sizeof(h->picker_buf) - 1 - h->picker_len;
            size_t take = (size_t)n < avail ? (size_t)n : avail;
            if (take > 0) {
                memcpy(h->picker_buf + h->picker_len, tmp, take);
                h->picker_len += take;
                h->picker_buf[h->picker_len] = '\0';
            }
            n = read(h->picker_pipe_fd, tmp, sizeof(tmp));
        }
    }
    int status = 0;
    pid_t w = waitpid(h->picker_pid, &status, WNOHANG);
    if (w == h->picker_pid) {
        if (h->picker_pipe_fd >= 0) {
            close(h->picker_pipe_fd);
            h->picker_pipe_fd = -1;
        }
        h->picker_pid = 0;
        while (h->picker_len > 0 &&
               (h->picker_buf[h->picker_len - 1] == '\n' ||
                h->picker_buf[h->picker_len - 1] == '\r')) {
            h->picker_buf[--h->picker_len] = '\0';
        }
        if (WIFEXITED(status) && WEXITSTATUS(status) == 127) {
            host_set_status(h, "Drop .vrm/.glb/.nxworld/.nxslot onto window (zenity/kdialog unavailable)");
        } else if (h->picker_len > 0) {
            host_handle_dropped_file(h, h->picker_buf);
        }
    }
}

static void host_apply_seamless_room_switch(NexusHostState *h, const char *slug, size_t rlen) {
    if (!h || !slug || rlen == 0 || rlen >= sizeof(h->room_slug)) return;
    if (strlen(h->room_slug) == rlen && memcmp(h->room_slug, slug, rlen) == 0) return;
    memcpy(h->room_slug, slug, rlen);
    h->room_slug[rlen] = '\0';
    // Keep existing relay WebSocket & peers alive; immediately re-publish PKARR for the new room!
    h->last_pkarr_step_ms = 0;
    h->last_pkarr_publish_ms = 0;
}

static void host_check_room_switch(NexusHostState *h) {
    if (!h || !h->ctx) return;
    size_t sw_len = nexus_native_take_room_switch(h->ctx);
    if (sw_len > 0 && sw_len < sizeof(h->room_slug)) {
        const char *sw_ptr = (const char *)nexus_native_out_buf_ptr(h->ctx);
        if (sw_ptr) {
            host_apply_seamless_room_switch(h, sw_ptr, sw_len);
            return;
        }
    }
    size_t rlen = nexus_native_room_slug(h->ctx);
    const char *rptr = (const char *)nexus_native_out_buf_ptr(h->ctx);
    if (!rptr || rlen == 0 || rlen >= sizeof(h->room_slug)) return;
    if (strlen(h->room_slug) == rlen && memcmp(h->room_slug, rptr, rlen) == 0) return;

    // Save old room snapshot before switching!
    host_save_snapshot(h, 1);
    memcpy(h->room_slug, rptr, rlen);
    h->room_slug[rlen] = '\0';
    host_restore_snapshot(h);
    h->last_pkarr_step_ms = 0;
    h->last_pkarr_publish_ms = 0;
}

static int host_toggle_screen(NexusHostState *h) {
    if (!h || !h->ctx) return 0;
    int on = nexus_screen_toggle(&h->screen);
    nexus_native_set_cinema_active(h->ctx, on ? 1 : 0);
    if (on) {
        host_set_status(h, "Desktop screen share ON");
    } else {
        host_set_status(h, "Desktop screen share OFF");
    }
    return on;
}

static void host_poll_screen_capture(NexusHostState *h) {
    if (!h || !h->ctx) return;
    uint32_t cin_act = nexus_native_take_cinema_action(h->ctx);
    if (cin_act == 3u) {
        (void)host_toggle_screen(h);
    }
    if (!nexus_screen_is_active(&h->screen)) return;
    char note[160];
    if (nexus_screen_take_status_note(&h->screen, note, sizeof(note))) {
        host_set_status(h, note);
    }
    uint32_t sw = 0, sh = 0;
    const uint8_t *rgba = nexus_screen_acquire_frame(&h->screen, &sw, &sh);
    if (rgba && sw > 0 && sh > 0) {
        (void)nexus_native_set_cinema_rgba(h->ctx, (uintptr_t)rgba, sw, sh);
    }
}

static int host_toggle_vr(NexusHostState *h) {
    if (!h || !h->ctx) return 0;
    uintptr_t ctx = h->ctx;
#ifdef NEXUS_ENABLE_OPENXR
    if (h->xr_active) {
        nexus_openxr_shutdown(&h->xr);
        h->xr_active = 0;
        nexus_native_xr_set_active(ctx, 0);
        host_set_status(h, "Exited OpenXR VR session");
        return 1;
    } else {
        SDL_SysWMinfo wm;
        SDL_VERSION(&wm.version);
        void *disp = NULL;
        void *drawable = NULL;
        void *glc = NULL;
        if (h->win && SDL_GetWindowWMInfo(h->win, &wm) && wm.subsystem == SDL_SYSWM_X11) {
            disp = (void *)wm.info.x11.display;
            drawable = (void *)(uintptr_t)glXGetCurrentDrawable();
            glc = (void *)glXGetCurrentContext();
        }
        if (disp && glc &&
            nexus_openxr_init(&h->xr, "Nexus Desktop XR", disp, drawable, glc)) {
            if (h->xr_eye_fbo == 0) {
                p_glGenFramebuffers(1, &h->xr_eye_fbo);
            }
            h->xr_active = 1;
            nexus_native_xr_set_active(ctx, 1);
            host_set_status(h, "OpenXR VR session started");
            return 1;
        } else {
            host_set_status(h, "OpenXR: no VR headset/runtime active");
            return 0;
        }
    }
#else
    (void)ctx;
    host_set_status(h, "OpenXR disabled (rebuild with NEXUS_ENABLE_OPENXR=1)");
    return 0;
#endif
}

static void host_render_openxr_frame(NexusHostState *h, uint32_t epoch) {
    if (!h || !h->ctx || !h->renderer) return;
#ifdef NEXUS_ENABLE_OPENXR
    if (!h->xr_active) return;
    uintptr_t ctx = h->ctx;
    nexus_openxr_poll_events(&h->xr);
    if (nexus_openxr_begin_frame(&h->xr, 0.05f, 320.0f, &h->xr_frame)) {
        const NexusOpenXrFrame *xf = &h->xr_frame;
        nexus_native_xr_set_pose(
            ctx,
            xf->head_pos[0], xf->head_pos[1], xf->head_pos[2],
            xf->head_rot[0], xf->head_rot[1], xf->head_rot[2], xf->head_rot[3],
            xf->left_hand.pos[0], xf->left_hand.pos[1], xf->left_hand.pos[2],
            xf->left_hand.rot[0], xf->left_hand.rot[1], xf->left_hand.rot[2],
            xf->left_hand.rot[3], xf->left_hand.trigger, xf->left_hand.grip,
            xf->left_hand.thumbstick_x, xf->left_hand.thumbstick_y,
            xf->right_hand.pos[0], xf->right_hand.pos[1], xf->right_hand.pos[2],
            xf->right_hand.rot[0], xf->right_hand.rot[1], xf->right_hand.rot[2],
            xf->right_hand.rot[3], xf->right_hand.trigger, xf->right_hand.grip,
            xf->right_hand.thumbstick_x, xf->right_hand.thumbstick_y,
            xf->right_hand.primary_btn ? 1 : 0
        );
        nexus_native_xr_step_hand_lasers(ctx);
        if (xf->should_render && h->xr_eye_fbo != 0) {
            uint32_t ecnt = xf->eye_count <= 2 ? xf->eye_count : 2;
            for (uint32_t ei = 0; ei < ecnt; ei++) {
                const NexusOpenXrEye *eye = &xf->eyes[ei];
                if (eye->gl_swapchain_tex == 0 || eye->viewport_w <= 0 || eye->viewport_h <= 0) {
                    continue;
                }
                nexus_native_xr_set_eye_view_proj(ctx, (int32_t)ei,
                                                  (uintptr_t)eye->view,
                                                  (uintptr_t)eye->proj);
                nexus_native_xr_pack_eye_cam(ctx, (int32_t)ei);
                p_glBindFramebuffer(GL_FRAMEBUFFER, h->xr_eye_fbo);
                p_glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                                         GL_TEXTURE_2D, eye->gl_swapchain_tex, 0);
                gl_renderer_render_to_fbo(h->renderer, ctx, epoch,
                                          eye->viewport_w, eye->viewport_h,
                                          h->xr_eye_fbo);
            }
            p_glBindFramebuffer(GL_FRAMEBUFFER, 0);
        }
        nexus_openxr_end_frame(&h->xr, &h->xr_frame);
        h->xr_frames_submitted++;
    }
#else
    (void)epoch;
#endif
}

static void host_shutdown_openxr(NexusHostState *h) {
    if (!h) return;
#ifdef NEXUS_ENABLE_OPENXR
    if (h->xr_active) {
        nexus_openxr_shutdown(&h->xr);
        h->xr_active = 0;
    }
    if (h->xr_eye_fbo != 0) {
        p_glDeleteFramebuffers(1, &h->xr_eye_fbo);
        h->xr_eye_fbo = 0;
    }
#endif
}

static void drain_host_actions(NexusHostState *h) {
    if (!h || !h->ctx) return;
    uintptr_t ctx = h->ctx;
    for (int k = 0; k < 8; k++) {
        size_t act_len = nexus_native_ws_ui_take_host_action(ctx);
        if (act_len == 0) break;
        const char *act_ptr = (const char *)nexus_native_out_buf_ptr(ctx);
        if (!act_ptr) break;
        if (act_len == 11 && memcmp(act_ptr, "copy_invite", 11) == 0) {
            char invite[256];
            snprintf(invite, sizeof(invite), "https://malekire.github.io/glorious/nexus/?room=%s",
                     h->room_slug);
            SDL_SetClipboardText(invite);
        } else if (act_len >= 10 && memcmp(act_ptr, "copy_text:", 10) == 0) {
            size_t tlen = act_len - 10;
            char *tmp = (char *)malloc(tlen + 1);
            if (tmp) {
                memcpy(tmp, act_ptr + 10, tlen);
                tmp[tlen] = '\0';
                SDL_SetClipboardText(tmp);
                free(tmp);
            }
        } else if (act_len == 15 && memcmp(act_ptr, "reconnect_relay", 15) == 0) {
            if (h->offline_mode) {
                host_set_status(h, "Offline mode (--offline / NEXUS_OFFLINE=1)");
            } else {
                h->relay_fallback_idx = 0;
                host_connect_relay(h, h->relay_url);
            }
        } else if (act_len == 13 && memcmp(act_ptr, "save_snapshot", 13) == 0) {
            host_save_snapshot(h, 0);
        } else if (act_len == 12 && memcmp(act_ptr, "upload_asset", 12) == 0) {
            host_launch_file_picker(h);
        } else if (act_len > 7 && memcmp(act_ptr, "shader:", 7) == 0) {
            char sname[128];
            size_t n = act_len - 7;
            if (n >= sizeof(sname)) n = sizeof(sname) - 1;
            memcpy(sname, act_ptr + 7, n);
            sname[n] = '\0';
            host_apply_shader_preset(h, sname);
        } else if (act_len > 6 && memcmp(act_ptr, "toast:", 6) == 0) {
            char msg[192];
            size_t n = act_len - 6;
            if (n >= sizeof(msg)) n = sizeof(msg) - 1;
            memcpy(msg, act_ptr + 6, n);
            msg[n] = '\0';
            host_set_status(h, msg);
        } else if (act_len == 10 && memcmp(act_ptr, "toggle_mic", 10) == 0) {
            if (h->audio.muted) {
                nexus_native_set_mic_level(ctx, 0.0f);
                host_set_status(h, "Mic muted (hidden/mute mode)");
            } else {
                int st = nexus_audio_toggle_mic(&h->audio);
                if (st > 0) {
                    host_set_status(h, "Mic ON (spatial voice + lip-sync)");
                } else if (st == 0) {
                    nexus_native_set_mic_level(ctx, 0.0f);
                    host_set_status(h, "Mic OFF");
                } else {
                    nexus_native_set_mic_level(ctx, 0.0f);
                    host_set_status(h, "Mic capture unavailable");
                }
            }
        } else if (act_len == 13 && memcmp(act_ptr, "toggle_screen", 13) == 0) {
            (void)host_toggle_screen(h);
        } else if (act_len == 8 && memcmp(act_ptr, "enter_vr", 8) == 0) {
            (void)host_toggle_vr(h);
        } else if (act_len > 12 && memcmp(act_ptr, "room_switch:", 12) == 0) {
            host_apply_seamless_room_switch(h, act_ptr + 12, act_len - 12);
        }
    }
}

static void host_tick_after_step(NexusHostState *h) {
    if (!h || !h->ctx) return;
    drain_host_actions(h);
    host_poll_screen_capture(h);
    host_poll_file_picker(h);
    host_poll_remote_shaders(h);
    host_pump_network(h);
    nexus_audio_set_listener(&h->audio,
                             nexus_native_audio_listener_field(h->ctx, 0u),
                             nexus_native_audio_listener_field(h->ctx, 1u),
                             nexus_native_audio_listener_field(h->ctx, 2u),
                             nexus_native_audio_listener_field(h->ctx, 3u),
                             nexus_native_audio_listener_field(h->ctx, 4u),
                             nexus_native_audio_listener_field(h->ctx, 5u));
    nexus_audio_update(&h->audio, h->ctx,
                       nexus_native_audio_ambient,
                       nexus_native_audio_tone_count,
                       nexus_native_audio_tone_field,
                       nexus_native_audio_clear_tones,
                       nexus_native_synth_chime_pcm,
                       nexus_native_audio_buf_ptr);
    if (h->audio.mic_enabled && !h->audio.muted) {
        int16_t mic_pcm[NEXUS_AUDIO_MIC_FRAME_SAMPLES];
        int pushed_any = 0;
        for (int k = 0; k < 4; k++) {
            uint32_t got = nexus_audio_pop_mic_pcm(&h->audio, mic_pcm, NEXUS_AUDIO_MIC_FRAME_SAMPLES);
            if (got < NEXUS_AUDIO_MIC_FRAME_SAMPLES) break;
            (void)nexus_native_push_voice_pcm(h->ctx, (uintptr_t)mic_pcm,
                                              (size_t)got * sizeof(int16_t));
            pushed_any = 1;
        }
        if (pushed_any) {
            host_flush_relay_tx(h);
        } else {
            nexus_native_set_mic_level(h->ctx, nexus_audio_get_mic_level(&h->audio));
        }
    }
    for (int k = 0; k < 6; k++) {
        size_t vlen = nexus_native_poll_remote_voice(h->ctx);
        if (vlen < 2) break;
        h->voice_rx_frames++;
        h->voice_rx_last_rms = nexus_native_remote_voice_meta(h->ctx, 3u);
        if (!h->audio.muted && h->audio.enabled) {
            const int16_t *vpcm = (const int16_t *)nexus_native_out_buf_ptr(h->ctx);
            if (vpcm) {
                float px = nexus_native_remote_voice_meta(h->ctx, 0u);
                float py = nexus_native_remote_voice_meta(h->ctx, 1u);
                float pz = nexus_native_remote_voice_meta(h->ctx, 2u);
                nexus_audio_push_remote_voice_pcm(&h->audio, px, py, pz, vpcm,
                                                  (uint32_t)(vlen / 2));
            }
        }
    }
    host_check_room_switch(h);

    // Periodic dirty-Merkle autosave (15s, matching Web IndexedDB cadence)
    uint64_t now = host_now_ms();
    if (now >= h->last_autosave_ms + 15000ULL) {
        h->last_autosave_ms = now;
        uint64_t cur_merkle = nexus_native_db_merkle_u64(h->ctx);
        if (!h->has_saved_merkle || cur_merkle != h->last_saved_merkle) {
            host_save_snapshot(h, 1);
        }
    }
}

static void parse_cli_args(char *room_out, size_t room_cap,
                           char *relay_out, size_t relay_cap,
                           char *host_out, size_t host_cap,
                           char *vrm_out, size_t vrm_cap,
                           int *offline_out, int *explicit_relay_out, int *mute_out) {
    FILE *fp = fopen("/proc/self/cmdline", "rb");
    if (!fp) return;
    char buf[8192];
    size_t n = fread(buf, 1, sizeof(buf) - 1, fp);
    fclose(fp);
    buf[n] = '\0';

    size_t pos = 0;
    int arg_idx = 0;
    while (pos < n) {
        const char *arg = buf + pos;
        size_t alen = strlen(arg);
        pos += alen + 1;
        if (arg_idx++ == 0) continue; // skip argv[0]

        if (strncmp(arg, "--room=", 7) == 0 && arg[7]) {
            snprintf(room_out, room_cap, "%s", arg + 7);
        } else if (strcmp(arg, "--room") == 0 && pos < n) {
            snprintf(room_out, room_cap, "%s", buf + pos);
            pos += strlen(buf + pos) + 1;
        } else if (strncmp(arg, "--relay=", 8) == 0 && arg[8]) {
            snprintf(relay_out, relay_cap, "%s", arg + 8);
            *explicit_relay_out = 1;
        } else if (strcmp(arg, "--relay") == 0 && pos < n) {
            snprintf(relay_out, relay_cap, "%s", buf + pos);
            *explicit_relay_out = 1;
            pos += strlen(buf + pos) + 1;
        } else if (strncmp(arg, "--host=", 7) == 0 && arg[7]) {
            snprintf(host_out, host_cap, "%s", arg + 7);
        } else if (strcmp(arg, "--host") == 0 && pos < n) {
            snprintf(host_out, host_cap, "%s", buf + pos);
            pos += strlen(buf + pos) + 1;
        } else if (strncmp(arg, "--vrm=", 6) == 0 && arg[6]) {
            snprintf(vrm_out, vrm_cap, "%s", arg + 6);
        } else if (strcmp(arg, "--vrm") == 0 && pos < n) {
            snprintf(vrm_out, vrm_cap, "%s", buf + pos);
            pos += strlen(buf + pos) + 1;
        } else if (strcmp(arg, "--offline") == 0) {
            *offline_out = 1;
        } else if (strcmp(arg, "--mute") == 0) {
            *mute_out = 1;
        }
    }
}

typedef struct {
    SDL_Window *win;
    uintptr_t ctx;
    NexusHostState *host;
    int is_hidden;
    int *running;
    int *pointer_locked;
    int *rmb_down;
    int *lmb_world_held;
    float *rmb_start_x;
    float *rmb_start_y;
    float *rmb_moved;
    int *win_w;
    int *win_h;
    int *draw_w;
    int *draw_h;
    float *mouse_dx;
    float *mouse_dy;
    float *wheel_delta;
    uint32_t *actions;
} EventCtx;

static void handle_sdl_event(const SDL_Event *ev, EventCtx *ec) {
    if (ev->type == SDL_QUIT) {
        *ec->running = 0;
    } else if (ev->type == SDL_DROPFILE) {
        if (ev->drop.file) {
            if (ec->host) host_handle_dropped_file(ec->host, ev->drop.file);
            SDL_free(ev->drop.file);
        }
    } else if (ev->type == SDL_WINDOWEVENT) {
        if (ev->window.event == SDL_WINDOWEVENT_SIZE_CHANGED ||
            ev->window.event == SDL_WINDOWEVENT_RESIZED) {
            SDL_GL_GetDrawableSize(ec->win, ec->draw_w, ec->draw_h);
            if (*ec->draw_w >= 64 && *ec->draw_h >= 48) {
                nexus_native_resize(ec->ctx, (uint32_t)*ec->draw_w, (uint32_t)*ec->draw_h);
            }
        } else if (ev->window.event == SDL_WINDOWEVENT_FOCUS_LOST) {
            set_pointer_lock(ec->win, ec->pointer_locked, 0, ec->is_hidden);
            *ec->rmb_down = 0;
            *ec->lmb_world_held = 0;
            nexus_native_ws_ui_pointer_up(ec->ctx);
        }
    } else if (ev->type == SDL_MOUSEMOTION) {
        if (*ec->pointer_locked) {
            *ec->mouse_dx += (float)ev->motion.xrel;
            *ec->mouse_dy += (float)ev->motion.yrel;
            nexus_native_ws_ui_pointer_move(ec->ctx, 0.5f, 0.5f);
        } else {
            float nx = (float)ev->motion.x / (float)*ec->win_w;
            float ny = (float)ev->motion.y / (float)*ec->win_h;
            nexus_native_ws_ui_pointer_move(ec->ctx, nx, ny);
            if (*ec->rmb_down) {
                *ec->mouse_dx += (float)ev->motion.xrel;
                *ec->mouse_dy += (float)ev->motion.yrel;
                float ddx = (float)ev->motion.x - *ec->rmb_start_x;
                float ddy = (float)ev->motion.y - *ec->rmb_start_y;
                float dist = sqrtf(ddx * ddx + ddy * ddy);
                if (dist > *ec->rmb_moved) *ec->rmb_moved = dist;
            }
        }
    } else if (ev->type == SDL_MOUSEBUTTONDOWN) {
        float nx = *ec->pointer_locked ? 0.5f : ((float)ev->button.x / (float)*ec->win_w);
        float ny = *ec->pointer_locked ? 0.5f : ((float)ev->button.y / (float)*ec->win_h);
        if (ev->button.button == SDL_BUTTON_RIGHT) {
            *ec->rmb_down = 1;
            *ec->rmb_start_x = (float)ev->button.x;
            *ec->rmb_start_y = (float)ev->button.y;
            *ec->rmb_moved = 0.0f;
        } else if (ev->button.button == SDL_BUTTON_LEFT) {
            int hit = nexus_native_ws_ui_pointer_down(ec->ctx, nx, ny, 0u);
            if (!hit && !nexus_native_ws_ui_has_any_open(ec->ctx)) {
                if (!*ec->pointer_locked) {
                    set_pointer_lock(ec->win, ec->pointer_locked, 1, ec->is_hidden);
                } else {
                    *ec->actions |= ACT_THROW;
                    *ec->lmb_world_held = 1;
                }
            }
        }
    } else if (ev->type == SDL_MOUSEBUTTONUP) {
        if (ev->button.button == SDL_BUTTON_RIGHT) {
            *ec->rmb_down = 0;
            if (*ec->rmb_moved < 7.0f) {
                nexus_native_ws_ui_key_down(ec->ctx, WS_KEY_GRAVE, 0u, 0);
                if (nexus_native_ws_ui_has_any_open(ec->ctx)) {
                    set_pointer_lock(ec->win, ec->pointer_locked, 0, ec->is_hidden);
                }
            }
        } else if (ev->button.button == SDL_BUTTON_LEFT) {
            *ec->lmb_world_held = 0;
            nexus_native_ws_ui_pointer_up(ec->ctx);
        }
    } else if (ev->type == SDL_MOUSEWHEEL) {
        float wy = (float)ev->wheel.y;
        if (!nexus_native_ws_ui_wheel(ec->ctx, -wy * 120.0f)) {
            *ec->wheel_delta += wy;
        }
    } else if (ev->type == SDL_TEXTINPUT) {
        if (nexus_native_ws_ui_is_text_focused(ec->ctx)) {
            size_t n = strlen(ev->text.text);
            if (n > 0) {
                nexus_native_ws_ui_insert_text(ec->ctx, (uintptr_t)ev->text.text, n);
            }
        }
    } else if (ev->type == SDL_KEYDOWN) {
        SDL_Keycode sym = ev->key.keysym.sym;
        int ctrl = (ev->key.keysym.mod & KMOD_CTRL) != 0;
        int repeat = ev->key.repeat != 0;

        if (sym == SDLK_ESCAPE && !repeat && *ec->pointer_locked) {
            set_pointer_lock(ec->win, ec->pointer_locked, 0, ec->is_hidden);
            *ec->lmb_world_held = 0;
            if (nexus_native_ws_ui_has_any_open(ec->ctx)) {
                nexus_native_ws_ui_key_down(ec->ctx, WS_KEY_ESCAPE, 0u, 0);
            }
            return;
        }

        if (ctrl && sym == SDLK_v && nexus_native_ws_ui_is_text_focused(ec->ctx)) {
            char *clip = SDL_GetClipboardText();
            if (clip) {
                size_t n = strlen(clip);
                if (n > 0) nexus_native_ws_ui_insert_text(ec->ctx, (uintptr_t)clip, n);
                SDL_free(clip);
            }
            return;
        }

        uint32_t wscode = sdl_key_to_ws_code(sym);
        int handled = 0;
        if (wscode != 0u && (!repeat || nexus_native_ws_ui_is_text_focused(ec->ctx))) {
            // Do not send raw printable ASCII via key_down when text is focused;
            // `SDL_TEXTINPUT` delivers exact shifted UTF-8 text cleanly!
            handled = nexus_native_ws_ui_key_down(ec->ctx, wscode, 0u, ctrl ? 1 : 0);
        }
        if (nexus_native_ws_ui_has_any_open(ec->ctx) && *ec->pointer_locked) {
            set_pointer_lock(ec->win, ec->pointer_locked, 0, ec->is_hidden);
        }

        if (!handled && !repeat && !nexus_native_ws_ui_has_any_open(ec->ctx)) {
            if (ctrl && sym == SDLK_z) { nexus_native_undo(ec->ctx); return; }
            if (ctrl && sym == SDLK_y) { nexus_native_redo(ec->ctx); return; }
            if (sym == SDLK_e) *ec->actions |= ACT_INTERACT;
            else if (sym == SDLK_p) *ec->actions |= ACT_SPAWN_PROP;
            else if (sym == SDLK_v) *ec->actions |= ACT_CYCLE_DEBUG;
            else if (sym == SDLK_t) *ec->actions |= ACT_TOGGLE_BOT;
            else if (sym == SDLK_f) nexus_native_toggle_sit(ec->ctx);
            else if (sym == SDLK_l) nexus_native_toggle_mirror(ec->ctx);
            else if (sym == SDLK_1) nexus_native_set_tool(ec->ctx, 0u);
            else if (sym == SDLK_2) nexus_native_set_tool(ec->ctx, 1u);
            else if (sym == SDLK_3) nexus_native_set_tool(ec->ctx, 2u);
            else if (sym == SDLK_4) nexus_native_set_tool(ec->ctx, 3u);
            else if (sym == SDLK_5 || sym == SDLK_b) nexus_native_set_tool(ec->ctx, 4u);
            else if (sym == SDLK_6) nexus_native_set_tool(ec->ctx, 5u);
            else if (sym == SDLK_7) nexus_native_set_emote(ec->ctx, 1u);
            else if (sym == SDLK_8) nexus_native_set_emote(ec->ctx, 2u);
            else if (sym == SDLK_9) nexus_native_set_emote(ec->ctx, 3u);
            else if (sym == SDLK_0) nexus_native_set_emote(ec->ctx, 0u);
            else if (sym == SDLK_g) nexus_native_set_gizmo(ec->ctx, 0);
            else if (sym == SDLK_r) nexus_native_set_gizmo(ec->ctx, 1);
            else if (sym == SDLK_x) nexus_native_set_gizmo(ec->ctx, 2);
            else if (sym == SDLK_LEFTBRACKET) nexus_native_cycle_avatar(ec->ctx, -1);
            else if (sym == SDLK_RIGHTBRACKET) nexus_native_cycle_avatar(ec->ctx, 1);
        }
    }
}

static void drive_emit_key(EventCtx *ec, SDL_Keycode sym, uint16_t mod) {
    SDL_Event ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = SDL_KEYDOWN;
    ev.key.state = SDL_PRESSED;
    ev.key.repeat = 0;
    ev.key.keysym.sym = sym;
    ev.key.keysym.mod = mod;
    handle_sdl_event(&ev, ec);
}

static void drive_emit_text(EventCtx *ec, const char *txt) {
    if (!txt || !txt[0]) return;
    size_t len = strlen(txt);
    size_t off = 0;
    while (off < len) {
        SDL_Event ev;
        memset(&ev, 0, sizeof(ev));
        ev.type = SDL_TEXTINPUT;
        size_t chunk = len - off;
        if (chunk > sizeof(ev.text.text) - 1u) chunk = sizeof(ev.text.text) - 1u;
        memcpy(ev.text.text, txt + off, chunk);
        ev.text.text[chunk] = '\0';
        handle_sdl_event(&ev, ec);
        off += chunk;
    }
}

static void drive_emit_mouse_move(EventCtx *ec, int x, int y, int xrel, int yrel) {
    SDL_Event ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = SDL_MOUSEMOTION;
    ev.motion.x = x;
    ev.motion.y = y;
    ev.motion.xrel = xrel;
    ev.motion.yrel = yrel;
    handle_sdl_event(&ev, ec);
}

static void drive_emit_mouse_click(EventCtx *ec, Uint8 btn, int x, int y) {
    drive_emit_mouse_move(ec, x, y, 0, 0);
    SDL_Event down;
    memset(&down, 0, sizeof(down));
    down.type = SDL_MOUSEBUTTONDOWN;
    down.button.button = btn;
    down.button.state = SDL_PRESSED;
    down.button.clicks = 1;
    down.button.x = x;
    down.button.y = y;
    handle_sdl_event(&down, ec);

    SDL_Event up;
    memset(&up, 0, sizeof(up));
    up.type = SDL_MOUSEBUTTONUP;
    up.button.button = btn;
    up.button.state = SDL_RELEASED;
    up.button.clicks = 1;
    up.button.x = x;
    up.button.y = y;
    handle_sdl_event(&up, ec);
}

static void drive_emit_wheel(EventCtx *ec, int wy) {
    SDL_Event ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = SDL_MOUSEWHEEL;
    ev.wheel.y = wy;
    handle_sdl_event(&ev, ec);
}

static int drive_file_exists(const char *dir, const char *fname) {
    char path[1024];
    snprintf(path, sizeof(path), "%s/%s", dir, fname);
    FILE *fp = fopen(path, "rb");
    if (fp) {
        fclose(fp);
        return 1;
    }
    return 0;
}

static SDL_Keycode parse_drive_key(const char *name) {
    if (!name || !name[0]) return 0;
    if (strcmp(name, "escape") == 0 || strcmp(name, "esc") == 0) return SDLK_ESCAPE;
    if (strcmp(name, "tab") == 0) return SDLK_TAB;
    if (strcmp(name, "grave") == 0 || strcmp(name, "tilde") == 0) return SDLK_BACKQUOTE;
    if (strcmp(name, "enter") == 0 || strcmp(name, "return") == 0) return SDLK_RETURN;
    if (strcmp(name, "backspace") == 0) return SDLK_BACKSPACE;
    if (strcmp(name, "delete") == 0) return SDLK_DELETE;
    if (strcmp(name, "home") == 0) return SDLK_HOME;
    if (strcmp(name, "end") == 0) return SDLK_END;
    if (strcmp(name, "up") == 0) return SDLK_UP;
    if (strcmp(name, "down") == 0) return SDLK_DOWN;
    if (strcmp(name, "left") == 0) return SDLK_LEFT;
    if (strcmp(name, "right") == 0) return SDLK_RIGHT;
    if (strcmp(name, "space") == 0) return SDLK_SPACE;
    if (strcmp(name, "lbracket") == 0 || strcmp(name, "[") == 0) return SDLK_LEFTBRACKET;
    if (strcmp(name, "rbracket") == 0 || strcmp(name, "]") == 0) return SDLK_RIGHTBRACKET;
    if (strlen(name) == 1) {
        char c = name[0];
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        if (c >= 'a' && c <= 'z') return (SDL_Keycode)(SDLK_a + (c - 'a'));
        if (c >= '0' && c <= '9') return (SDL_Keycode)(SDLK_0 + (c - '0'));
    }
    return 0;
}

static void run_stdin_drive_loop(SDL_Window *win, NexusHostState *host,
                                 const char *drive_dir, int win_w, int win_h,
                                 int draw_w, int draw_h) {
    GlRenderer *renderer = host->renderer;
    uintptr_t ctx = host->ctx;
    int is_hidden = host->is_hidden;
    int running = 1;
    int pointer_locked = 0;
    int rmb_down = 0, lmb_world_held = 0;
    float rmb_start_x = 0.0f, rmb_start_y = 0.0f, rmb_moved = 0.0f;
    float mouse_dx = 0.0f, mouse_dy = 0.0f, wheel_delta = 0.0f;
    uint32_t actions = 0u;
    uint32_t epoch = nexus_native_asset_epoch(ctx);
    while (glGetError() != GL_NO_ERROR) {}

    // Warm up 2 frames so textures & camera matrices are valid immediately
    for (int i = 0; i < 2; i++) {
        epoch = nexus_native_step(ctx, 1.0f / 60.0f, 0u, 0.0f, 0.0f, 0.0f, 0u);
        host_tick_after_step(host);
        gl_renderer_render(renderer, ctx, epoch, draw_w, draw_h);
        SDL_GL_SwapWindow(win);
    }
    printf("READY mcp_port=%u\n", nexus_native_mcp_port(ctx));
    fflush(stdout);

    char line[4096];
    while (running) {
        // Wait for stdin line while pumping MCP server + network relay every 5ms!
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(STDIN_FILENO, &rfds);
        struct timeval tv;
        tv.tv_sec = 0;
        tv.tv_usec = 5000;
        int sel = select(STDIN_FILENO + 1, &rfds, NULL, NULL, &tv);
        if (sel == 0) {
            nexus_native_mcp_poll(ctx);
            host_pump_network(host);
            host_poll_screen_capture(host);
            continue;
        }
        if (sel < 0) break;
        if (!fgets(line, sizeof(line), stdin)) break;
        size_t llen = strlen(line);
        while (llen > 0 && (line[llen - 1] == '\n' || line[llen - 1] == '\r')) line[--llen] = '\0';
        if (llen == 0) continue;

        EventCtx ec = {
            win, ctx, host, is_hidden, &running, &pointer_locked, &rmb_down, &lmb_world_held,
            &rmb_start_x, &rmb_start_y, &rmb_moved, &win_w, &win_h, &draw_w, &draw_h,
            &mouse_dx, &mouse_dy, &wheel_delta, &actions
        };

        if (strcmp(line, "QUIT") == 0) {
            printf("OK\n");
            fflush(stdout);
            break;
        } else if (strncmp(line, "STEP", 4) == 0) {
            int n = 1;
            unsigned kmask = 0u;
            float sdx = 0.0f, sdy = 0.0f;
            sscanf(line + 4, "%d %u %f %f", &n, &kmask, &sdx, &sdy);
            if (n < 1) n = 1;
            if (n > 300) n = 300;
            for (int i = 0; i < n; i++) {
                int ui_open = nexus_native_ws_ui_has_any_open(ctx);
                if (ui_open && pointer_locked) {
                    set_pointer_lock(win, &pointer_locked, 0, is_hidden);
                }
                uint32_t keys = ui_open ? 0u : (uint32_t)kmask;
                if (lmb_world_held && !ui_open) keys |= KEY_PRIMARY_HELD;
                float fx = (i == 0 ? mouse_dx : 0.0f) + sdx;
                float fy = (i == 0 ? mouse_dy : 0.0f) + sdy;
                float fw = (i == 0 ? wheel_delta : 0.0f);
                uint32_t fa = (i == 0 ? actions : 0u);
                if (i == 0) { mouse_dx = 0.0f; mouse_dy = 0.0f; wheel_delta = 0.0f; actions = 0u; }
                epoch = nexus_native_step(ctx, 1.0f / 60.0f, keys, fx, fy, fw, fa);
                host_tick_after_step(host);
                host_render_openxr_frame(host, epoch);
                gl_renderer_render(renderer, ctx, epoch, draw_w, draw_h);
                SDL_GL_SwapWindow(win);
            }
            printf("OK\n");
            fflush(stdout);
        } else if (strcmp(line, "STATE") == 0) {
            GLenum gerr = glGetError();
            size_t jlen = nexus_native_e2e_state_json(ctx);
            const char *jptr = (const char *)nexus_native_out_buf_ptr(ctx);
            printf("STATE {\"pointer_locked\":%d,\"mcp_port\":%u,\"gl_error\":%u,"
                   "\"custom_shaders\":%zu,\"snapshot_saves\":%d,\"restored_cells\":%d,"
                   "\"dropped_files\":%d,\"audio_muted\":%d,\"instanced_draws\":%u,"
                   "\"instanced_instances\":%u,\"voice_rx_frames\":%u,"
                   "\"voice_rx_last_rms\":%.3f,\"app\":",
                   pointer_locked, nexus_native_mcp_port(ctx), (unsigned)gerr,
                   renderer->custom_prog_count, host->snapshot_save_count,
                   host->snapshot_restore_cells, host->dropped_file_count, host->audio.muted,
                   renderer->last_instanced_draws, renderer->last_instanced_instances,
                   host->voice_rx_frames, host->voice_rx_last_rms);
            if (jptr && jlen > 0) fwrite(jptr, 1, jlen, stdout);
            else fputs("{}", stdout);
            fputs("}\n", stdout);
            fflush(stdout);
        } else if (strncmp(line, "KEY ", 4) == 0) {
            char kname[64] = {0};
            int ctrl = 0;
            sscanf(line + 4, "%63s %d", kname, &ctrl);
            SDL_Keycode sym = parse_drive_key(kname);
            if (sym != 0) {
                drive_emit_key(&ec, sym, ctrl ? KMOD_LCTRL : 0);
                drain_host_actions(host);
            }
            printf("OK\n");
            fflush(stdout);
        } else if (strncmp(line, "TEXT ", 5) == 0) {
            drive_emit_text(&ec, line + 5);
            drain_host_actions(host);
            printf("OK\n");
            fflush(stdout);
        } else if (strncmp(line, "CLIPBOARD_SET ", 14) == 0) {
            const char *src = line + 14;
            size_t slen = strlen(src);
            char *tmp = (char *)malloc(slen + 1);
            if (tmp) {
                size_t j = 0;
                for (size_t i = 0; i < slen; i++) {
                    if (src[i] == '\\' && i + 1 < slen && src[i + 1] == 'n') {
                        tmp[j++] = '\n';
                        i++;
                    } else if (src[i] == '\\' && i + 1 < slen && src[i + 1] == '\\') {
                        tmp[j++] = '\\';
                        i++;
                    } else {
                        tmp[j++] = src[i];
                    }
                }
                tmp[j] = '\0';
                SDL_SetClipboardText(tmp);
                free(tmp);
            }
            printf("OK\n");
            fflush(stdout);
        } else if (strcmp(line, "CLIPBOARD_GET") == 0) {
            char *clip = SDL_GetClipboardText();
            fputs("CLIP ", stdout);
            if (clip) {
                for (const char *p = clip; *p; p++) {
                    if (*p == '\n') fputs("\\n", stdout);
                    else if (*p == '\r') {}
                    else fputc(*p, stdout);
                }
                SDL_free(clip);
            }
            fputc('\n', stdout);
            fflush(stdout);
        } else if (strncmp(line, "MOUSE_MOVE ", 11) == 0) {
            float nx = 0.5f, ny = 0.5f;
            int dx = 0, dy = 0;
            sscanf(line + 11, "%f %f %d %d", &nx, &ny, &dx, &dy);
            drive_emit_mouse_move(&ec, (int)(nx * win_w), (int)(ny * win_h), dx, dy);
            printf("OK\n");
            fflush(stdout);
        } else if (strncmp(line, "MOUSE_DOWN ", 11) == 0) {
            int btn = 0;
            float nx = 0.5f, ny = 0.5f;
            sscanf(line + 11, "%d %f %f", &btn, &nx, &ny);
            Uint8 sb = (btn == 2) ? SDL_BUTTON_RIGHT : SDL_BUTTON_LEFT;
            drive_emit_mouse_move(&ec, (int)(nx * win_w), (int)(ny * win_h), 0, 0);
            SDL_Event ev;
            memset(&ev, 0, sizeof(ev));
            ev.type = SDL_MOUSEBUTTONDOWN;
            ev.button.button = sb;
            ev.button.state = SDL_PRESSED;
            ev.button.clicks = 1;
            ev.button.x = (int)(nx * win_w);
            ev.button.y = (int)(ny * win_h);
            handle_sdl_event(&ev, &ec);
            drain_host_actions(host);
            printf("OK\n");
            fflush(stdout);
        } else if (strncmp(line, "MOUSE_UP ", 9) == 0) {
            int btn = 0;
            float nx = 0.5f, ny = 0.5f;
            sscanf(line + 9, "%d %f %f", &btn, &nx, &ny);
            Uint8 sb = (btn == 2) ? SDL_BUTTON_RIGHT : SDL_BUTTON_LEFT;
            SDL_Event ev;
            memset(&ev, 0, sizeof(ev));
            ev.type = SDL_MOUSEBUTTONUP;
            ev.button.button = sb;
            ev.button.state = SDL_RELEASED;
            ev.button.clicks = 1;
            ev.button.x = (int)(nx * win_w);
            ev.button.y = (int)(ny * win_h);
            handle_sdl_event(&ev, &ec);
            drain_host_actions(host);
            printf("OK\n");
            fflush(stdout);
        } else if (strncmp(line, "CLICK ", 6) == 0) {
            int btn = 0;
            float nx = 0.5f, ny = 0.5f;
            sscanf(line + 6, "%d %f %f", &btn, &nx, &ny);
            Uint8 sb = (btn == 2) ? SDL_BUTTON_RIGHT : SDL_BUTTON_LEFT;
            drive_emit_mouse_click(&ec, sb, (int)(nx * win_w), (int)(ny * win_h));
            drain_host_actions(host);
            printf("OK\n");
            fflush(stdout);
        } else if (strncmp(line, "WHEEL ", 6) == 0) {
            int wy = 0;
            sscanf(line + 6, "%d", &wy);
            drive_emit_wheel(&ec, wy);
            printf("OK\n");
            fflush(stdout);
        } else if (strcmp(line, "FOCUS_LOST") == 0) {
            SDL_Event ev;
            memset(&ev, 0, sizeof(ev));
            ev.type = SDL_WINDOWEVENT;
            ev.window.event = SDL_WINDOWEVENT_FOCUS_LOST;
            handle_sdl_event(&ev, &ec);
            printf("OK\n");
            fflush(stdout);
        } else if (strncmp(line, "DROP_FILE ", 10) == 0) {
            const char *fpath = line + 10;
            char *dup = SDL_strdup(fpath);
            if (dup) {
                SDL_Event ev;
                memset(&ev, 0, sizeof(ev));
                ev.type = SDL_DROPFILE;
                ev.drop.file = dup;
                int before = host->dropped_file_count;
                handle_sdl_event(&ev, &ec);
                epoch = nexus_native_asset_epoch(ctx);
                gl_renderer_render(renderer, ctx, epoch, draw_w, draw_h);
                SDL_GL_SwapWindow(win);
                printf("%s\n", host->dropped_file_count > before ? "OK" : "ERR");
            } else {
                printf("ERR\n");
            }
            fflush(stdout);
        } else if (strncmp(line, "SHADER_PRESET ", 14) == 0) {
            int ok = host_apply_shader_preset(host, line + 14);
            epoch = nexus_native_asset_epoch(ctx);
            gl_renderer_render(renderer, ctx, epoch, draw_w, draw_h);
            SDL_GL_SwapWindow(win);
            GLenum gerr = glGetError();
            printf("%s mat=%d progs=%zu gl_error=%u\n",
                   ok ? "OK" : "ERR", nexus_native_last_shader_mat_id(ctx),
                   renderer->custom_prog_count, (unsigned)gerr);
            fflush(stdout);
        } else if (strcmp(line, "SAVE_SNAPSHOT") == 0) {
            int ok = host_save_snapshot(host, 0);
            printf("%s saves=%d\n", ok ? "OK" : "ERR", host->snapshot_save_count);
            fflush(stdout);
        } else if (strcmp(line, "DB_STATS") == 0) {
            size_t dlen = nexus_native_db_stats_json(ctx);
            const char *dptr = (const char *)nexus_native_out_buf_ptr(ctx);
            fputs("DB ", stdout);
            if (dptr && dlen > 0) fwrite(dptr, 1, dlen, stdout);
            else fputs("{}", stdout);
            fputc('\n', stdout);
            fflush(stdout);
        } else if (strcmp(line, "RELAY_STATUS") == 0) {
            host_pump_network(host);
            size_t rlen = nexus_native_relay_status_json(ctx);
            const char *rptr = (const char *)nexus_native_out_buf_ptr(ctx);
            printf("RELAY {\"ws_state\":%d,\"url\":\"%s\",\"protocol\":\"%s\",\"app\":",
                   (int)host->ws.state, host->relay_url, host->ws.protocol);
            if (rptr && rlen > 0) fwrite(rptr, 1, rlen, stdout);
            else fputs("{}", stdout);
            fputs("}\n", stdout);
            fflush(stdout);
        } else if (strncmp(line, "RELAY_DIAL ", 11) == 0) {
            const char *hex = line + 11;
            int ok = nexus_native_relay_dial_host(ctx, (uintptr_t)hex, strlen(hex));
            host_flush_relay_tx(host);
            printf("%s\n", ok ? "OK" : "ERR");
            fflush(stdout);
        } else if (strcmp(line, "AUDIO_STATUS") == 0) {
            int mats_ready = 0;
            for (int m = 0; m < NEXUS_FOOTSTEP_MATS; m++) {
                if (host->audio.footstep_len[m] > 0) mats_ready++;
            }
            printf("AUDIO {\"enabled\":%d,\"muted\":%d,\"dev\":%u,\"mic_dev\":%u,\"footstep_mats\":%d}\n",
                   host->audio.enabled, host->audio.muted, (unsigned)host->audio.dev,
                   (unsigned)host->audio.mic_dev, mats_ready);
            fflush(stdout);
        } else if (strcmp(line, "TOGGLE_SCREEN") == 0) {
            int on = host_toggle_screen(host);
            host_poll_screen_capture(host);
            char bname[48];
            nexus_screen_get_backend_name(&host->screen, bname, sizeof(bname));
            printf("SCREEN_TOGGLE {\"active\":%d,\"cinema_active\":%d,\"cinema_frames\":%u,\"backend\":\"%s\"}\n",
                   on, nexus_native_cinema_active(ctx), nexus_native_cinema_frame_count(ctx), bname);
            fflush(stdout);
        } else if (strcmp(line, "SCREEN_STATUS") == 0) {
            host_poll_screen_capture(host);
            GLenum gerr = glGetError();
            uint64_t produced = 0, consumed = 0;
            char bname[48];
            nexus_screen_stats(&host->screen, &produced, &consumed);
            nexus_screen_get_backend_name(&host->screen, bname, sizeof(bname));
            printf("SCREEN {\"active\":%d,\"cinema_active\":%d,\"cinema_frames\":%u,"
                   "\"produced_frames\":%llu,\"consumed_frames\":%llu,"
                   "\"width\":%u,\"height\":%u,\"backend\":\"%s\",\"gl_error\":%u}\n",
                   nexus_screen_is_active(&host->screen),
                   nexus_native_cinema_active(ctx),
                   nexus_native_cinema_frame_count(ctx),
                   (unsigned long long)produced,
                   (unsigned long long)consumed,
                   NEXUS_SCREEN_W, NEXUS_SCREEN_H,
                   bname,
                   (unsigned)gerr);
            fflush(stdout);
        } else if (strcmp(line, "ENTER_VR") == 0) {
            int ok = host_toggle_vr(host);
            printf("%s\n", ok ? "OK" : "ERR");
            fflush(stdout);
        } else if (strcmp(line, "XR_STATUS") == 0) {
#ifdef NEXUS_ENABLE_OPENXR
            printf("XR_STATUS {\"compiled\":1,\"xr_active\":%d,\"xr_session_running\":%d,\"xr_frames\":%u}\n",
                   host->xr_active, host->xr.session_running ? 1 : 0, host->xr_frames_submitted);
#else
            printf("XR_STATUS {\"compiled\":0,\"xr_active\":0,\"xr_session_running\":0,\"xr_frames\":0}\n");
#endif
            fflush(stdout);
        } else if (strcmp(line, "SEND_VOICE") == 0) {
            int16_t synth_pcm[NEXUS_AUDIO_MIC_FRAME_SAMPLES];
            for (int si = 0; si < NEXUS_AUDIO_MIC_FRAME_SAMPLES; si++) {
                float t = (float)si / (float)NEXUS_MIC_SR;
                synth_pcm[si] = (int16_t)(sinf(6.2831853f * 440.0f * t) * 14000.0f);
            }
            size_t enc_len = nexus_native_push_voice_pcm(ctx, (uintptr_t)synth_pcm, sizeof(synth_pcm));
            host_flush_relay_tx(host);
            printf("VOICE_TX {\"encoded_bytes\":%zu}\n", enc_len);
            fflush(stdout);
        } else if (strncmp(line, "TELEPORT ", 9) == 0) {
            float tx = 0.0f, ty = 0.0f, tz = 0.0f, cyaw = 0.0f, cpitch = 0.0f, ayaw = 0.0f;
            sscanf(line + 9, "%f %f %f %f %f %f", &tx, &ty, &tz, &cyaw, &cpitch, &ayaw);
            nexus_native_teleport(ctx, tx, ty, tz, cyaw, cpitch, ayaw);
            host_tick_after_step(host);
            printf("OK\n");
            fflush(stdout);
        } else if (strcmp(line, "MOUNTED_WORLDS") == 0) {
            size_t mlen = nexus_native_mounted_worlds_json(ctx);
            const char *mptr = (const char *)nexus_native_out_buf_ptr(ctx);
            fputs("MOUNTED_WORLDS ", stdout);
            if (mptr && mlen > 0) fwrite(mptr, 1, mlen, stdout);
            else fputs("[]", stdout);
            fputc('\n', stdout);
            fflush(stdout);
        } else if (strcmp(line, "TEST_VOICE") == 0) {
            // Silent programmatic loopback verification of 16kHz IMA-ADPCM framing + spatial panning
            int16_t synth_pcm[NEXUS_AUDIO_MIC_FRAME_SAMPLES];
            for (int si = 0; si < NEXUS_AUDIO_MIC_FRAME_SAMPLES; si++) {
                float t = (float)si / (float)NEXUS_MIC_SR;
                synth_pcm[si] = (int16_t)(sinf(6.2831853f * 440.0f * t) * 14000.0f);
            }
            size_t enc_len = nexus_native_push_voice_pcm(ctx, (uintptr_t)synth_pcm, sizeof(synth_pcm));
            uint8_t pkt_copy[512];
            size_t copy_len = enc_len < sizeof(pkt_copy) ? enc_len : sizeof(pkt_copy);
            const uint8_t *enc_ptr = (const uint8_t *)nexus_native_out_buf_ptr(ctx);
            if (enc_ptr && copy_len > 0) memcpy(pkt_copy, enc_ptr, copy_len);
            const char *peer_hex = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
            int inj_ok = nexus_native_inject_voice_packet(ctx, (uintptr_t)peer_hex, 64,
                                                          (uintptr_t)pkt_copy, copy_len);
            size_t dec_len = nexus_native_poll_remote_voice(ctx);
            float v_rms = nexus_native_remote_voice_meta(ctx, 3u);
            float gl_r = 0.0f, gr_r = 0.0f, gl_far = 0.0f, gr_far = 0.0f;
            nexus_audio_set_listener(&host->audio, 0.0f, 1.5f, 0.0f, 1.0f, 0.0f, 0.0f);
            nexus_audio_spatial_gains(&host->audio, 4.0f, 1.5f, 0.0f, 1.0f, &gl_r, &gr_r);
            nexus_audio_spatial_gains(&host->audio, 0.0f, 1.5f, -20.0f, 1.0f, &gl_far, &gr_far);
            printf("VOICE {\"encoded_bytes\":%zu,\"injected\":%d,\"decoded_bytes\":%zu,"
                   "\"rms\":%.3f,\"muted\":%d,\"dev\":%u,\"mic_dev\":%u,"
                   "\"gain_l_right\":%.3f,\"gain_r_right\":%.3f,\"gain_far\":%.3f}\n",
                   enc_len, inj_ok, dec_len, v_rms, host->audio.muted,
                   (unsigned)host->audio.dev, (unsigned)host->audio.mic_dev,
                   gl_r, gr_r, gl_far);
            fflush(stdout);
        } else if (strcmp(line, "JIT_TEST") == 0) {
            static const char *jit_src =
                "fn sum_10000() -> i64 {\n"
                "    let mut acc: i64 = 0;\n"
                "    for(1..10001) {\n"
                "        i => { acc = acc + i; }\n"
                "    }\n"
                "    return acc;\n"
                "}\n";
            static const char *jit_fn = "sum_10000";
            int64_t jst = nexus_native_jit_compile_source_and_run(
                ctx, (uintptr_t)jit_src, strlen(jit_src),
                (uintptr_t)jit_fn, strlen(jit_fn), 10000000);
            size_t jlen = nexus_native_jit_stats_json(ctx);
            const char *jptr = (const char *)nexus_native_out_buf_ptr(ctx);
            char jbuf[512];
            size_t copy_len = (jptr && jlen > 0)
                ? (jlen < sizeof(jbuf) - 1 ? jlen : sizeof(jbuf) - 1)
                : 0;
            if (copy_len > 0) memcpy(jbuf, jptr, copy_len);
            jbuf[copy_len] = '\0';
            int pass = (jst == 0 && copy_len > 0 && strstr(jbuf, "\"last_val\":50005000") != NULL);
            printf("JIT_TEST %s %s\n", pass ? "OK" : "ERR", copy_len > 0 ? jbuf : "{}");
            fflush(stdout);
        } else if (strcmp(line, "JIT_STATUS") == 0) {
            size_t jlen = nexus_native_jit_stats_json(ctx);
            const char *jptr = (const char *)nexus_native_out_buf_ptr(ctx);
            fputs("JIT_STATUS ", stdout);
            if (jptr && jlen > 0) fwrite(jptr, 1, jlen, stdout);
            else fputs("{}", stdout);
            fputc('\n', stdout);
            fflush(stdout);
        } else if (strncmp(line, "SHOT ", 5) == 0) {
            char sname[128] = {0};
            sscanf(line + 5, "%127s", sname);
            gl_renderer_render(renderer, ctx, epoch, draw_w, draw_h);
            int saved = drive_save_ppm(drive_dir, sname, draw_w, draw_h);
            SDL_GL_SwapWindow(win);
            printf("%s\n", saved ? "OK" : "ERR");
            fflush(stdout);
        } else {
            printf("ERR unknown_cmd\n");
            fflush(stdout);
        }
    }
    set_pointer_lock(win, &pointer_locked, 0, is_hidden);
}

extern int64_t nexus_native_jit_host_trampoline(
    void *host_ctx, uint32_t ext_id, const uint64_t *args,
    uint32_t argc, uint64_t *ret_out, int64_t *fuel_ptr
);
extern void nexus_jit_register_host_trampoline(void *fn);

int nexus_gl_host_main(void) {
    nexus_jit_register_host_trampoline((void *)nexus_native_jit_host_trampoline);
    uint32_t init_w = 1440, init_h = 900;
    char vrm_path[1024] = {0};
    char room_slug[128] = {0};
    char relay_url[512] = {0};
    char explicit_host_hex[128] = {0};
    int cli_offline = 0;
    int explicit_relay = 0;
    int cli_mute = 0;

    const char *vrm_env = getenv("NEXUS_VRM");
    const char *room_env = getenv("NEXUS_ROOM");
    const char *relay_env = getenv("NEXUS_RELAY_URL");
    const char *offline_env = getenv("NEXUS_OFFLINE");
    const char *w_env = getenv("NEXUS_WIDTH");
    const char *h_env = getenv("NEXUS_HEIGHT");
    const char *f_env = getenv("NEXUS_FRAMES");
    const char *hidden_env = getenv("NEXUS_HIDDEN");
    const char *drive_dir = getenv("NEXUS_DRIVE_DIR");
    const char *drive_stdin_env = getenv("NEXUS_DRIVE_STDIN");

    if (vrm_env && vrm_env[0]) snprintf(vrm_path, sizeof(vrm_path), "%s", vrm_env);
    if (room_env && room_env[0]) snprintf(room_slug, sizeof(room_slug), "%s", room_env);
    if (relay_env && relay_env[0]) {
        snprintf(relay_url, sizeof(relay_url), "%s", relay_env);
        explicit_relay = 1;
    }
    if (offline_env && atoi(offline_env) != 0) cli_offline = 1;

    parse_cli_args(room_slug, sizeof(room_slug), relay_url, sizeof(relay_url),
                   explicit_host_hex, sizeof(explicit_host_hex),
                   vrm_path, sizeof(vrm_path), &cli_offline, &explicit_relay, &cli_mute);

    if (!room_slug[0]) snprintf(room_slug, sizeof(room_slug), "sanctuary-01");
    if (!relay_url[0]) snprintf(relay_url, sizeof(relay_url), "%s", NEXUS_DEFAULT_IROH_RELAYS[0]);
    if (w_env) init_w = (uint32_t)atoi(w_env);
    if (h_env) init_h = (uint32_t)atoi(h_env);
    int max_frames = f_env ? atoi(f_env) : 0;
    int is_hidden = (hidden_env && atoi(hidden_env) != 0) ? 1 : 0;
    int drive_stdin = (drive_stdin_env && atoi(drive_stdin_env) != 0) ? 1 : 0;
    int drive_mode = (!drive_stdin && drive_dir && drive_dir[0]) ? 1 : 0;
    if (init_w < 320) init_w = 1440;
    if (init_h < 240) init_h = 900;

    // Hidden automated tests stay fast & offline-safe UNLESS --relay / NEXUS_RELAY_URL is explicit!
    int offline_mode = cli_offline || (is_hidden && !explicit_relay);

    if (is_hidden) {
        setenv("SDL_AUDIODRIVER", "dummy", 1);
    }
    curl_global_init(CURL_GLOBAL_DEFAULT);
    SDL_SetHint(SDL_HINT_VIDEO_ALLOW_SCREENSAVER, "1");
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS | SDL_INIT_TIMER) != 0) {
        fprintf(stderr, "SDL_Init failed: %s\n", SDL_GetError());
        curl_global_cleanup();
        return 1;
    }
    SDL_EventState(SDL_DROPFILE, SDL_ENABLE);

    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 24);

    Uint32 win_flags = SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE |
                       (is_hidden ? SDL_WINDOW_HIDDEN : SDL_WINDOW_SHOWN);
    SDL_Window *win = SDL_CreateWindow(
        "Nexus — All-Worldspace 3D Metaverse",
        SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
        (int)init_w, (int)init_h,
        win_flags
    );
    if (!win) {
        fprintf(stderr, "SDL_CreateWindow failed: %s\n", SDL_GetError());
        SDL_Quit();
        curl_global_cleanup();
        return 1;
    }

    SDL_GLContext gl_ctx = SDL_GL_CreateContext(win);
    if (!gl_ctx) {
        fprintf(stderr, "SDL_GL_CreateContext failed: %s\n", SDL_GetError());
        SDL_DestroyWindow(win);
        SDL_Quit();
        curl_global_cleanup();
        return 1;
    }
    SDL_GL_MakeCurrent(win, gl_ctx);
    SDL_GL_SetSwapInterval((is_hidden || drive_mode || drive_stdin) ? 0 : 1);

    printf("Nexus Native Desktop GL | Driver: %s | GPU: %s | OpenGL: %s | Hidden: %d | Offline: %d\n",
           SDL_GetCurrentVideoDriver(),
           (const char *)glGetString(GL_RENDERER),
           (const char *)glGetString(GL_VERSION),
           is_hidden, offline_mode);
    fflush(stdout);

    if (!load_gl_procs()) {
        SDL_GL_DeleteContext(gl_ctx);
        SDL_DestroyWindow(win);
        SDL_Quit();
        curl_global_cleanup();
        return 1;
    }

    GlRenderer renderer;
    if (!gl_renderer_init(&renderer)) {
        fprintf(stderr, "Failed to initialize OpenGL 3.3 Core renderer\n");
        SDL_GL_DeleteContext(gl_ctx);
        SDL_DestroyWindow(win);
        SDL_Quit();
        curl_global_cleanup();
        return 1;
    }

    int draw_w = (int)init_w, draw_h = (int)init_h;
    SDL_GL_GetDrawableSize(win, &draw_w, &draw_h);
    if (draw_w < 64 || draw_h < 48) {
        draw_w = (int)init_w;
        draw_h = (int)init_h;
    }

    NexusHostState host;
    memset(&host, 0, sizeof(host));
    host.renderer = &renderer;
    host.win = win;
    host.gl_ctx = gl_ctx;
    host.offline_mode = offline_mode;
    host.explicit_relay = explicit_relay;
    host.is_hidden = is_hidden;
    host.cli_mute = cli_mute;
    host.picker_pipe_fd = -1;
    snprintf(host.room_slug, sizeof(host.room_slug), "%s", room_slug);
    snprintf(host.relay_url, sizeof(host.relay_url), "%s", relay_url);
    snprintf(host.explicit_host_hex, sizeof(host.explicit_host_hex), "%s", explicit_host_hex);
    host_resolve_exe_dir(host.exe_dir, sizeof(host.exe_dir));
    nexus_resolve_data_dir(host.data_dir, sizeof(host.data_dir));
    nexus_ws_init(&host.ws);
    nexus_pkarr_init(&host.pkarr);
    nexus_screen_init(&host.screen, is_hidden);

    uintptr_t ctx = nexus_native_init((uint32_t)draw_w, (uint32_t)draw_h,
                                      (uintptr_t)vrm_path, strlen(vrm_path),
                                      (uintptr_t)room_slug, strlen(room_slug),
                                      (uintptr_t)host.exe_dir, strlen(host.exe_dir),
                                      offline_mode ? 1 : 0);
    if (!ctx) {
        fprintf(stderr, "nexus_native_init failed\n");
        nexus_screen_destroy(&host.screen);
        nexus_ws_destroy(&host.ws);
        nexus_pkarr_destroy(&host.pkarr);
        SDL_GL_DeleteContext(gl_ctx);
        SDL_DestroyWindow(win);
        SDL_Quit();
        curl_global_cleanup();
        return 1;
    }
    host.ctx = ctx;

    // Persistent desktop identity seed + auto-restore room NexusDb snapshot from disk
    uint8_t id_seed[32];
    nexus_load_or_create_identity_seed(host.data_dir, id_seed);
    nexus_native_set_identity_seed(ctx, (uintptr_t)id_seed, sizeof(id_seed));
    host_restore_snapshot(&host);

    // Initialize procedural SDL2 audio (100% muted / unopened when hidden, muted, or dummy!)
    nexus_audio_init(&host.audio, ctx, is_hidden, cli_mute,
                     nexus_native_synth_footstep_pcm, nexus_native_audio_buf_ptr);

    // Connect live to Iroh Relay unless offline
    if (!offline_mode) {
        host_connect_relay(&host, host.relay_url);
    }

    SDL_StartTextInput();

    if (drive_stdin) {
        int win_w_cur = (int)init_w, win_h_cur = (int)init_h;
        SDL_GetWindowSize(win, &win_w_cur, &win_h_cur);
        if (win_w_cur < 64) win_w_cur = (int)init_w;
        if (win_h_cur < 48) win_h_cur = (int)init_h;
        run_stdin_drive_loop(win, &host, drive_dir, win_w_cur, win_h_cur, draw_w, draw_h);
        host_save_snapshot(&host, 1);
        host_shutdown_openxr(&host);
        nexus_screen_destroy(&host.screen);
        nexus_audio_shutdown(&host.audio);
        nexus_ws_destroy(&host.ws);
        nexus_pkarr_destroy(&host.pkarr);
        gl_renderer_clear_custom_progs(&renderer);
        free(renderer.custom_progs);
        nexus_native_destroy(ctx);
        SDL_GL_DeleteContext(gl_ctx);
        SDL_DestroyWindow(win);
        SDL_Quit();
        curl_global_cleanup();
        return 0;
    }

    FILE *drive_log = NULL;
    if (drive_mode) {
        char log_path[1024];
        snprintf(log_path, sizeof(log_path), "%s/telemetry.log", drive_dir);
        drive_log = fopen(log_path, "w");
        while (glGetError() != GL_NO_ERROR) {}
    }

    int running = 1;
    int pointer_locked = 0;
    int rmb_down = 0, lmb_world_held = 0;
    float rmb_start_x = 0.0f, rmb_start_y = 0.0f, rmb_moved = 0.0f;
    Uint64 perf_freq = SDL_GetPerformanceFrequency();
    Uint64 last_tick = SDL_GetPerformanceCounter();
    double title_timer = 0.0;
    int frame_count = 0;
    int win_w = (int)init_w, win_h = (int)init_h;
    int drive_failures = 0;
    int drive_mcp_wait_started = 0;
    Uint64 drive_mcp_wait_start = 0;
    uint32_t pre_swap_meshes = 0, pre_swap_textures = 0;

    while (running) {
        Uint64 now = SDL_GetPerformanceCounter();
        float dt = drive_mode ? (1.0f / 60.0f)
                              : (float)((double)(now - last_tick) / (double)perf_freq);
        last_tick = now;
        if (dt < 0.0005f || dt > 0.1f) dt = 1.0f / 60.0f;

        float mouse_dx = 0.0f, mouse_dy = 0.0f, wheel_delta = 0.0f;
        uint32_t actions = 0u;
        uint32_t drive_keys = 0u;

        SDL_GetWindowSize(win, &win_w, &win_h);
        SDL_GL_GetDrawableSize(win, &draw_w, &draw_h);
        if (win_w < 64) win_w = (int)init_w;
        if (win_h < 48) win_h = (int)init_h;
        if (draw_w < 64) draw_w = (int)init_w;
        if (draw_h < 48) draw_h = (int)init_h;

        EventCtx ec = {
            win, ctx, &host, is_hidden, &running, &pointer_locked, &rmb_down, &lmb_world_held,
            &rmb_start_x, &rmb_start_y, &rmb_moved, &win_w, &win_h, &draw_w, &draw_h,
            &mouse_dx, &mouse_dy, &wheel_delta, &actions
        };

        // Coalesce high-polling-rate SDL_MOUSEMOTION bursts to a single pointer-move
        // dispatch per frame (flushed immediately before any click/wheel/key event).
        int has_mm = 0;
        float mm_nx = 0.5f, mm_ny = 0.5f;
        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            if (ev.type == SDL_MOUSEMOTION) {
                if (pointer_locked) {
                    mouse_dx += (float)ev.motion.xrel;
                    mouse_dy += (float)ev.motion.yrel;
                    mm_nx = 0.5f;
                    mm_ny = 0.5f;
                    has_mm = 1;
                } else {
                    mm_nx = (float)ev.motion.x / (float)win_w;
                    mm_ny = (float)ev.motion.y / (float)win_h;
                    has_mm = 1;
                    if (rmb_down) {
                        mouse_dx += (float)ev.motion.xrel;
                        mouse_dy += (float)ev.motion.yrel;
                        float ddx = (float)ev.motion.x - rmb_start_x;
                        float ddy = (float)ev.motion.y - rmb_start_y;
                        float dist = sqrtf(ddx * ddx + ddy * ddy);
                        if (dist > rmb_moved) rmb_moved = dist;
                    }
                }
                continue;
            }
            if (has_mm) {
                nexus_native_ws_ui_pointer_move(ctx, mm_nx, mm_ny);
                has_mm = 0;
            }
            handle_sdl_event(&ev, &ec);
        }
        if (has_mm) {
            nexus_native_ws_ui_pointer_move(ctx, mm_nx, mm_ny);
        }

        // Scripted drive events routed directly through `handle_sdl_event` (exact same
        // production SDL event logic, avoiding sdl2-compat SDL_PushEvent(SDL_TEXTINPUT) quirk).
        if (drive_mode) {
            if (frame_count == 20) {
                // Synthetic LMB click on empty viewport -> capture cursor
                drive_emit_mouse_click(&ec, SDL_BUTTON_LEFT, win_w / 2, win_h / 2);
            } else if (frame_count >= 22 && frame_count <= 27) {
                // Synthetic mouse-look deltas totaling (+120, -25)
                int dy = (frame_count == 27) ? -5 : -4;
                drive_emit_mouse_move(&ec, win_w / 2, win_h / 2, 20, dy);
            } else if (frame_count >= 28 && frame_count <= 52) {
                // Synthetic WASD walk (W + slight D)
                drive_keys = KEY_W | ((frame_count >= 40) ? KEY_D : 0u);
            } else if (frame_count == 55) {
                // Release cursor via Escape
                drive_emit_key(&ec, SDLK_ESCAPE, 0);
            } else if (frame_count == 58) {
                // Re-capture cursor so we verify Tab auto-releases cursor!
                drive_emit_mouse_click(&ec, SDL_BUTTON_LEFT, win_w / 2, win_h / 2);
            } else if (frame_count == 60) {
                // Press Tab -> open 3D Worldspace Curved Dash (Worlds tab)
                drive_emit_key(&ec, SDLK_TAB, 0);
            } else if (frame_count == 72) {
                // Click Avatar tab on Dash (calibrated to 3D Dash tab bar)
                pre_swap_meshes = nexus_native_mesh_count(ctx);
                pre_swap_textures = nexus_native_texture_count(ctx);
                drive_emit_mouse_click(&ec, SDL_BUTTON_LEFT, (int)(win_w * 0.522f), (int)(win_h * 0.228f));
            } else if (frame_count == 78) {
                // Click Kai VRM card (col 0, row 1 on Avatar tab -> live desktop VRM swap!)
                drive_emit_mouse_click(&ec, SDL_BUTTON_LEFT, (int)(win_w * 0.365f), (int)(win_h * 0.390f));
            } else if (frame_count == 98) {
                // Close Dash via Esc
                drive_emit_key(&ec, SDLK_ESCAPE, 0);
            } else if (frame_count == 104) {
                // Press ~ (backquote) -> open 3D Circular Radial Menu
                drive_emit_key(&ec, SDLK_BACKQUOTE, 0);
            } else if (frame_count == 113) {
                // Hover & click top wedge ("Tools >" at 12 o'clock) to open submenu
                drive_emit_mouse_move(&ec, (int)(win_w * 0.50f), (int)(win_h * 0.30f), 0, 0);
            } else if (frame_count == 115) {
                drive_emit_mouse_click(&ec, SDL_BUTTON_LEFT, (int)(win_w * 0.50f), (int)(win_h * 0.30f));
            } else if (frame_count == 125) {
                // Close Radial Menu via Esc
                drive_emit_key(&ec, SDLK_ESCAPE, 0);
            } else if (frame_count == 130) {
                // Press K -> open 3D Niri-Tiled Script-Graph
                drive_emit_key(&ec, SDLK_k, 0);
            } else if (frame_count == 145 || frame_count == 147 || frame_count == 149) {
                // Mouse wheel glides the Niri script rail
                drive_emit_wheel(&ec, -2);
            } else if (frame_count == 162) {
                // Click center code tile to focus text editing
                drive_emit_mouse_click(&ec, SDL_BUTTON_LEFT, (int)(win_w * 0.58f), (int)(win_h * 0.48f));
            } else if (frame_count == 165) {
                // Type text into focused code tile
                drive_emit_text(&ec, " // RTX3080");
            } else if (frame_count == 175) {
                // First Esc clears tile text focus (if focused)
                drive_emit_key(&ec, SDLK_ESCAPE, 0);
            } else if (frame_count == 178) {
                // Second Esc closes Script-Graph
                if (nexus_native_ws_ui_has_any_open(ctx)) {
                    drive_emit_key(&ec, SDLK_ESCAPE, 0);
                }
            } else if (frame_count == 184) {
                // Press Enter -> open 3D Floating Quick-Chat Pill
                drive_emit_key(&ec, SDLK_RETURN, 0);
            } else if (frame_count == 188) {
                // Insert chat message via SDL_TEXTINPUT
                drive_emit_text(&ec, "Hello from Native RTX 3080 Desktop!");
            } else if (frame_count == 196) {
                // Press Enter to send chat message & close pill
                drive_emit_key(&ec, SDLK_RETURN, 0);
            }
        }

        int ui_open = nexus_native_ws_ui_has_any_open(ctx);
        if (ui_open && pointer_locked) {
            set_pointer_lock(win, &pointer_locked, 0, is_hidden);
        }
        uint32_t keys = drive_mode ? (ui_open ? 0u : drive_keys) : poll_movement_keys(ui_open);
        if (lmb_world_held && !ui_open) keys |= KEY_PRIMARY_HELD;

        uint32_t epoch = nexus_native_step(ctx, dt, keys, mouse_dx, mouse_dy, wheel_delta, actions);
        host_tick_after_step(&host);
        host_render_openxr_frame(&host, epoch);

        gl_renderer_render(&renderer, ctx, epoch, draw_w, draw_h);

        // Drive assertions & screenshot captures BEFORE SDL_GL_SwapWindow so GL_BACK
        // holds the exact finished composite frame even on hidden windows.
        if (drive_mode) {
            if (frame_count == 15) {
                drive_save_ppm(drive_dir, "01_spawn", draw_w, draw_h);
                drive_log_telemetry(drive_log, ctx, "01_spawn", pointer_locked, draw_w, draw_h);
            } else if (frame_count == 21) {
                if (pointer_locked != 1) {
                    fprintf(stderr, "[DRIVE FAIL] Expected pointer_locked==1 after LMB on empty viewport, got %d\n", pointer_locked);
                    drive_failures++;
                } else {
                    printf("[DRIVE PASS] Cursor captured via LMB on empty viewport (pointer_locked=1)\n");
                }
            } else if (frame_count == 54) {
                drive_save_ppm(drive_dir, "02_walk_orbit", draw_w, draw_h);
                drive_log_telemetry(drive_log, ctx, "02_walk_orbit", pointer_locked, draw_w, draw_h);
            } else if (frame_count == 56) {
                if (pointer_locked != 0) {
                    fprintf(stderr, "[DRIVE FAIL] Expected pointer_locked==0 after Esc, got %d\n", pointer_locked);
                    drive_failures++;
                } else {
                    printf("[DRIVE PASS] Cursor released via Esc (pointer_locked=0)\n");
                }
            } else if (frame_count == 59) {
                if (pointer_locked != 1) {
                    fprintf(stderr, "[DRIVE FAIL] Expected pointer_locked==1 before Tab test, got %d\n", pointer_locked);
                    drive_failures++;
                }
            } else if (frame_count == 70) {
                int uo = nexus_native_ws_ui_has_any_open(ctx);
                if (pointer_locked != 0 || uo != 1) {
                    fprintf(stderr, "[DRIVE FAIL] Tab Dash expected pointer_locked==0 && ui_open==1, got locked=%d ui_open=%d\n",
                            pointer_locked, uo);
                    drive_failures++;
                } else {
                    printf("[DRIVE PASS] Tab Dash auto-released cursor (pointer_locked=0, ui_open=1)\n");
                }
                drive_save_ppm(drive_dir, "03_dash_worlds", draw_w, draw_h);
                drive_log_telemetry(drive_log, ctx, "03_dash_worlds", pointer_locked, draw_w, draw_h);
            } else if (frame_count == 95) {
                uint32_t post_m = nexus_native_mesh_count(ctx);
                uint32_t post_t = nexus_native_texture_count(ctx);
                if (post_m <= pre_swap_meshes && post_t <= pre_swap_textures) {
                    fprintf(stderr, "[DRIVE WARN] Avatar swap did not increase mesh/texture count (%u->%u, %u->%u)\n",
                            pre_swap_meshes, post_m, pre_swap_textures, post_t);
                } else {
                    printf("[DRIVE PASS] Live desktop VRM swap succeeded (meshes %u->%u, textures %u->%u)\n",
                           pre_swap_meshes, post_m, pre_swap_textures, post_t);
                }
                drive_save_ppm(drive_dir, "04_dash_avatar_swap", draw_w, draw_h);
                drive_log_telemetry(drive_log, ctx, "04_dash_avatar_swap", pointer_locked, draw_w, draw_h);
            } else if (frame_count == 112) {
                drive_save_ppm(drive_dir, "05a_radial_root", draw_w, draw_h);
                drive_log_telemetry(drive_log, ctx, "05a_radial_root", pointer_locked, draw_w, draw_h);
            } else if (frame_count == 123) {
                drive_save_ppm(drive_dir, "05b_radial_submenu", draw_w, draw_h);
                drive_log_telemetry(drive_log, ctx, "05b_radial_submenu", pointer_locked, draw_w, draw_h);
            } else if (frame_count == 142) {
                drive_save_ppm(drive_dir, "06a_script_graph", draw_w, draw_h);
                drive_log_telemetry(drive_log, ctx, "06a_script_graph", pointer_locked, draw_w, draw_h);
            } else if (frame_count == 172) {
                int tf = nexus_native_ws_ui_is_text_focused(ctx);
                printf("[DRIVE INFO] Script-Graph tile edit text_focused=%d\n", tf);
                drive_save_ppm(drive_dir, "06b_script_graph_edit", draw_w, draw_h);
                drive_log_telemetry(drive_log, ctx, "06b_script_graph_edit", pointer_locked, draw_w, draw_h);
            } else if (frame_count == 194) {
                int tf = nexus_native_ws_ui_is_text_focused(ctx);
                if (tf != 1) {
                    fprintf(stderr, "[DRIVE FAIL] Quick-Chat expected text_focused==1, got %d\n", tf);
                    drive_failures++;
                } else {
                    printf("[DRIVE PASS] Quick-Chat pill opened & focused (text_focused=1)\n");
                }
                drive_save_ppm(drive_dir, "07_quick_chat", draw_w, draw_h);
                drive_log_telemetry(drive_log, ctx, "07_quick_chat", pointer_locked, draw_w, draw_h);
            } else if (frame_count == 202) {
                int uo = nexus_native_ws_ui_has_any_open(ctx);
                int tf = nexus_native_ws_ui_is_text_focused(ctx);
                if (uo != 0 || tf != 0) {
                    fprintf(stderr, "[DRIVE FAIL] Quick-Chat Enter send expected ui_open==0 && text_focused==0, got %d/%d\n", uo, tf);
                    drive_failures++;
                } else {
                    printf("[DRIVE PASS] Quick-Chat sent & closed cleanly\n");
                }
                drive_save_ppm(drive_dir, "08_post_chat", draw_w, draw_h);
                drive_log_telemetry(drive_log, ctx, "08_post_chat", pointer_locked, draw_w, draw_h);

                // Signal external harness that MCP server is ready for live testing
                char ready_path[1024];
                snprintf(ready_path, sizeof(ready_path), "%s/ready.json", drive_dir);
                FILE *rf = fopen(ready_path, "w");
                if (rf) {
                    fprintf(rf, "{\"mcp_port\":%u,\"failures\":%d}\n",
                            nexus_native_mcp_port(ctx), drive_failures);
                    fclose(rf);
                }
                drive_mcp_wait_started = 1;
                drive_mcp_wait_start = SDL_GetPerformanceCounter();
                printf("[DRIVE] Waiting for MCP harness (<dir>/mcp_done) on port %u...\n",
                       nexus_native_mcp_port(ctx));
                fflush(stdout);
            } else if (drive_mcp_wait_started) {
                double elapsed = (double)(SDL_GetPerformanceCounter() - drive_mcp_wait_start) /
                                 (double)perf_freq;
                if (drive_file_exists(drive_dir, "mcp_done") || elapsed > 12.0) {
                    printf("[DRIVE] Done (elapsed=%.2fs, failures=%d)\n", elapsed, drive_failures);
                    fflush(stdout);
                    running = 0;
                } else {
                    SDL_Delay(5);
                }
            }
        }

        SDL_GL_SwapWindow(win);

        frame_count++;
        title_timer += (double)dt;
        if (!is_hidden && title_timer >= 0.5) {
            title_timer = 0.0;
            float fps = nexus_native_fps(ctx);
            const char *net_tag = offline_mode ? "Offline"
                : (nexus_native_relay_connected(ctx) ? "Live Relay" : "Connecting...");
            char title[256];
            snprintf(title, sizeof(title),
                     "Nexus 3D — %.0f FPS | %s | ?room=%s | %s | Tab Dash | ~ Radial | K Scripts",
                     fps > 0.5f ? fps : 60.0f,
                     net_tag,
                     host.room_slug,
                     pointer_locked ? "Esc release" : "Click lock");
            SDL_SetWindowTitle(win, title);
        }
        if (max_frames > 0 && frame_count >= max_frames) running = 0;
    }

    if (drive_log) fclose(drive_log);
    set_pointer_lock(win, &pointer_locked, 0, is_hidden);
    host_save_snapshot(&host, 1);
    host_shutdown_openxr(&host);
    nexus_screen_destroy(&host.screen);
    nexus_audio_shutdown(&host.audio);
    nexus_ws_destroy(&host.ws);
    nexus_pkarr_destroy(&host.pkarr);
    gl_renderer_clear_custom_progs(&renderer);
    free(renderer.custom_progs);

    nexus_native_destroy(ctx);
    SDL_GL_DeleteContext(gl_ctx);
    SDL_DestroyWindow(win);
    SDL_Quit();
    curl_global_cleanup();
    return drive_failures == 0 ? 0 : 2;
}
