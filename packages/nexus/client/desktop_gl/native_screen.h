// Nexus Native Desktop Screen Share Capture (`native_screen.h`):
// Non-blocking background capture thread producing 512x288 RGBA8 frames (~15 FPS)
// for the Sunken Lounge 3D Cinema screen with zero new mandatory link libraries
// (pure POSIX + pthread + optional `gst-launch-1.0` / `ffmpeg` subprocesses).
//
// Backends (auto-detected cleanly):
//   1. Headless / automated test mode (`NEXUS_HIDDEN=1` or `NEXUS_TEST_SCREEN=1`):
//      Deterministic animated RGBA test-card (scrolling SMPTE bars + live frame counter)
//      with zero OS portal popups and zero subprocesses.
//   2. Wayland (`WAYLAND_DISPLAY` + `gst-launch-1.0`):
//      `xdg-desktop-portal` ScreenCast + PipeWire (`pipewiresrc`) -> raw 512x288 RGBA.
//   3. X11 / XWayland (`DISPLAY` + `ffmpeg`):
//      `ffmpeg -f x11grab` -> raw 512x288 RGBA with stderr silenced.
//   4. Graceful fallback:
//      If the compositor refuses screen capture or tools are absent, seamlessly
//      switches to an animated diagnostic feed and emits a clear 3D status toast.

#ifndef NEXUS_NATIVE_SCREEN_H
#define NEXUS_NATIVE_SCREEN_H

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define NEXUS_SCREEN_W      512u
#define NEXUS_SCREEN_H      288u
#define NEXUS_SCREEN_FPS    15u
#define NEXUS_SCREEN_BYTES  ((size_t)NEXUS_SCREEN_W * (size_t)NEXUS_SCREEN_H * 4u)

typedef enum {
    NEXUS_SCREEN_BACKEND_NONE = 0,
    NEXUS_SCREEN_BACKEND_TESTCARD = 1,
    NEXUS_SCREEN_BACKEND_PORTAL_PIPEWIRE = 2,
    NEXUS_SCREEN_BACKEND_X11_FFMPEG = 3,
    NEXUS_SCREEN_BACKEND_DIAGNOSTIC = 4
} NexusScreenBackend;

typedef struct {
    pthread_mutex_t mu;
    int mu_init;
    pthread_t thread;
    int thread_started;
    int active;
    int stop_requested;
    int is_hidden;
    int backend;
    char backend_name[48];
    char status_note[160];
    int status_note_dirty;

    // Triple-buffered RGBA8 frame slots (writer -> ready -> reader, O(1) swap)
    uint8_t *buf[3];
    int write_idx;
    int ready_idx;
    int read_idx;
    int has_new_frame;
    uint64_t produced_frames;
    uint64_t consumed_frames;

    pid_t child_pid;
    int pipe_fd;
} NexusNativeScreen;

static uint64_t nexus_screen_now_ms(void) {
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (uint64_t)tv.tv_sec * 1000ULL + (uint64_t)(tv.tv_usec / 1000);
}

static void nexus_screen_sleep_ms(unsigned int ms) {
    struct timespec ts;
    ts.tv_sec = (time_t)(ms / 1000u);
    ts.tv_nsec = (long)(ms % 1000u) * 1000000L;
    nanosleep(&ts, NULL);
}

static int nexus_screen_should_stop(NexusNativeScreen *s) {
    int stop = 1;
    pthread_mutex_lock(&s->mu);
    stop = s->stop_requested;
    pthread_mutex_unlock(&s->mu);
    return stop;
}

static void nexus_screen_set_backend(NexusNativeScreen *s, int backend, const char *name) {
    pthread_mutex_lock(&s->mu);
    s->backend = backend;
    snprintf(s->backend_name, sizeof(s->backend_name), "%s", name ? name : "none");
    pthread_mutex_unlock(&s->mu);
}

static void nexus_screen_set_status_note(NexusNativeScreen *s, const char *note) {
    if (!note || !note[0]) return;
    pthread_mutex_lock(&s->mu);
    snprintf(s->status_note, sizeof(s->status_note), "%s", note);
    s->status_note_dirty = 1;
    pthread_mutex_unlock(&s->mu);
}

static void nexus_screen_publish_frame(NexusNativeScreen *s) {
    pthread_mutex_lock(&s->mu);
    int tmp = s->ready_idx;
    s->ready_idx = s->write_idx;
    s->write_idx = tmp;
    s->has_new_frame = 1;
    s->produced_frames++;
    pthread_mutex_unlock(&s->mu);
}

static int nexus_screen_cmd_exists(const char *cmd) {
    if (!cmd || !cmd[0]) return 0;
    const char *path = getenv("PATH");
    if (!path || !path[0]) path = "/usr/local/bin:/usr/bin:/bin";
    const char *p = path;
    char full[1024];
    while (*p) {
        const char *colon = strchr(p, ':');
        size_t dlen = colon ? (size_t)(colon - p) : strlen(p);
        if (dlen > 0 && dlen + 1 + strlen(cmd) + 1 < sizeof(full)) {
            memcpy(full, p, dlen);
            full[dlen] = '/';
            strcpy(full + dlen + 1, cmd);
            if (access(full, X_OK) == 0) return 1;
        }
        if (!colon) break;
        p = colon + 1;
    }
    return 0;
}

// =========================================================================
// Minimal 5x7 Pixel Font + Deterministic Animated Test-Card / Diagnostic Feed
// =========================================================================

static const uint8_t *nexus_screen_glyph(char ch) {
    static const uint8_t G_SPACE[7] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    static const uint8_t G_0[7]     = {0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E};
    static const uint8_t G_1[7]     = {0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E};
    static const uint8_t G_2[7]     = {0x0E, 0x11, 0x01, 0x06, 0x08, 0x10, 0x1F};
    static const uint8_t G_3[7]     = {0x1E, 0x01, 0x01, 0x0E, 0x01, 0x01, 0x1E};
    static const uint8_t G_4[7]     = {0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02};
    static const uint8_t G_5[7]     = {0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E};
    static const uint8_t G_6[7]     = {0x0E, 0x10, 0x1E, 0x11, 0x11, 0x11, 0x0E};
    static const uint8_t G_7[7]     = {0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08};
    static const uint8_t G_8[7]     = {0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E};
    static const uint8_t G_9[7]     = {0x0E, 0x11, 0x11, 0x0F, 0x01, 0x01, 0x0E};
    static const uint8_t G_A[7]     = {0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11};
    static const uint8_t G_C[7]     = {0x0E, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0E};
    static const uint8_t G_D[7]     = {0x1E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x1E};
    static const uint8_t G_E[7]     = {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F};
    static const uint8_t G_F[7]     = {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x10};
    static const uint8_t G_G[7]     = {0x0E, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0F};
    static const uint8_t G_I[7]     = {0x0E, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E};
    static const uint8_t G_L[7]     = {0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F};
    static const uint8_t G_M[7]     = {0x11, 0x1B, 0x15, 0x15, 0x11, 0x11, 0x11};
    static const uint8_t G_N[7]     = {0x11, 0x19, 0x15, 0x13, 0x11, 0x11, 0x11};
    static const uint8_t G_O[7]     = {0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E};
    static const uint8_t G_R[7]     = {0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11};
    static const uint8_t G_S[7]     = {0x0F, 0x10, 0x10, 0x0E, 0x01, 0x01, 0x1E};
    static const uint8_t G_T[7]     = {0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04};
    static const uint8_t G_U[7]     = {0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E};
    static const uint8_t G_V[7]     = {0x11, 0x11, 0x11, 0x11, 0x11, 0x0A, 0x04};
    static const uint8_t G_X[7]     = {0x11, 0x11, 0x0A, 0x04, 0x0A, 0x11, 0x11};
    static const uint8_t G_COLON[7] = {0x00, 0x04, 0x04, 0x00, 0x04, 0x04, 0x00};
    static const uint8_t G_DASH[7]  = {0x00, 0x00, 0x00, 0x1F, 0x00, 0x00, 0x00};
    if (ch >= 'a' && ch <= 'z') ch = (char)(ch - 'a' + 'A');
    switch (ch) {
        case '0': return G_0; case '1': return G_1; case '2': return G_2;
        case '3': return G_3; case '4': return G_4; case '5': return G_5;
        case '6': return G_6; case '7': return G_7; case '8': return G_8;
        case '9': return G_9; case 'A': return G_A; case 'C': return G_C;
        case 'D': return G_D; case 'E': return G_E; case 'F': return G_F;
        case 'G': return G_G; case 'I': return G_I; case 'L': return G_L;
        case 'M': return G_M; case 'N': return G_N; case 'O': return G_O;
        case 'R': return G_R; case 'S': return G_S; case 'T': return G_T;
        case 'U': return G_U; case 'V': return G_V; case 'X': return G_X;
        case ':': return G_COLON; case '-': return G_DASH;
        default:  return G_SPACE;
    }
}

static void nexus_screen_draw_text(uint8_t *rgba, uint32_t w, uint32_t h,
                                   uint32_t x0, uint32_t y0, uint32_t scale,
                                   const char *text, uint8_t r, uint8_t g, uint8_t b) {
    uint32_t cx = x0;
    for (const char *p = text; *p; p++) {
        const uint8_t *rows = nexus_screen_glyph(*p);
        for (uint32_t ry = 0; ry < 7u; ry++) {
            uint8_t bits = rows[ry];
            for (uint32_t rx = 0; rx < 5u; rx++) {
                if ((bits & (1u << (4u - rx))) == 0u) continue;
                for (uint32_t sy = 0; sy < scale; sy++) {
                    uint32_t py = y0 + ry * scale + sy;
                    if (py >= h) continue;
                    for (uint32_t sx = 0; sx < scale; sx++) {
                        uint32_t px = cx + rx * scale + sx;
                        if (px >= w) continue;
                        size_t off = ((size_t)py * (size_t)w + (size_t)px) * 4u;
                        rgba[off + 0] = r;
                        rgba[off + 1] = g;
                        rgba[off + 2] = b;
                        rgba[off + 3] = 255u;
                    }
                }
            }
        }
        cx += 6u * scale;
    }
}

static void nexus_screen_render_testcard(uint8_t *rgba, uint64_t frame_num, int is_diagnostic) {
    static const uint8_t BARS[8][3] = {
        {235, 235, 235}, {235, 210,  40}, { 40, 215, 225}, { 50, 210,  80},
        {215,  60, 215}, {225,  55,  55}, { 50,  90, 235}, { 28,  34,  48}
    };
    const uint32_t w = NEXUS_SCREEN_W;
    const uint32_t h = NEXUS_SCREEN_H;
    const uint32_t shift = (uint32_t)((frame_num * 4ULL) % w);
    const uint32_t pulse_x = (uint32_t)((frame_num * 9ULL) % w);

    for (uint32_t y = 0; y < h; y++) {
        uint8_t *row = rgba + (size_t)y * (size_t)w * 4u;
        if (y < 192u) {
            for (uint32_t x = 0; x < w; x++) {
                uint32_t sx = (x + shift) % w;
                uint32_t bi = (sx * 8u) / w;
                uint8_t r = BARS[bi][0];
                uint8_t g = BARS[bi][1];
                uint8_t b = BARS[bi][2];
                if (is_diagnostic) {
                    r = (uint8_t)((uint32_t)r * 7u / 10u);
                    g = (uint8_t)((uint32_t)g * 8u / 10u);
                }
                if ((y & 3u) == 0u) {
                    r = (uint8_t)((uint32_t)r * 92u / 100u);
                    g = (uint8_t)((uint32_t)g * 92u / 100u);
                    b = (uint8_t)((uint32_t)b * 92u / 100u);
                }
                row[x * 4u + 0u] = r;
                row[x * 4u + 1u] = g;
                row[x * 4u + 2u] = b;
                row[x * 4u + 3u] = 255u;
            }
        } else if (y < 248u) {
            for (uint32_t x = 0; x < w; x++) {
                uint8_t ramp = (uint8_t)((x * 255u) / w);
                row[x * 4u + 0u] = is_diagnostic ? (uint8_t)(ramp / 2u) : ramp;
                row[x * 4u + 1u] = ramp;
                row[x * 4u + 2u] = (uint8_t)(255u - ramp / 2u);
                row[x * 4u + 3u] = 255u;
            }
        } else {
            for (uint32_t x = 0; x < w; x++) {
                int dx = (int)x - (int)pulse_x;
                if (dx < 0) dx = -dx;
                int hit = (dx < 24) || (dx > (int)w - 24);
                row[x * 4u + 0u] = hit ? 70u : 18u;
                row[x * 4u + 1u] = hit ? 210u : 22u;
                row[x * 4u + 2u] = hit ? 255u : 32u;
                row[x * 4u + 3u] = 255u;
            }
        }
    }

    // Translucent dark badge behind status text
    for (uint32_t y = 84u; y < 174u; y++) {
        uint8_t *row = rgba + (size_t)y * (size_t)w * 4u;
        for (uint32_t x = 56u; x < 456u; x++) {
            row[x * 4u + 0u] = (uint8_t)(row[x * 4u + 0u] / 4u + 10u);
            row[x * 4u + 1u] = (uint8_t)(row[x * 4u + 1u] / 4u + 14u);
            row[x * 4u + 2u] = (uint8_t)(row[x * 4u + 2u] / 4u + 22u);
            row[x * 4u + 3u] = 255u;
        }
    }

    const char *hdr = is_diagnostic ? "NEXUS DIAGNOSTIC FEED" : "NEXUS CINEMA LIVE";
    nexus_screen_draw_text(rgba, w, h, 80u, 100u, 3u, hdr, 95u, 230u, 255u);
    char cnt[64];
    snprintf(cnt, sizeof(cnt), "FRAME %06llu", (unsigned long long)(frame_num + 1ULL));
    nexus_screen_draw_text(rgba, w, h, 80u, 136u, 3u, cnt, 245u, 248u, 255u);
}

// =========================================================================
// Subprocess Pipe Helpers (Zero Leaked Child Processes, Complete Stderr Silence)
// =========================================================================

static void nexus_screen_reap_child(NexusNativeScreen *s) {
    pid_t pid = 0;
    int fd = -1;
    pthread_mutex_lock(&s->mu);
    pid = s->child_pid;
    fd = s->pipe_fd;
    s->child_pid = 0;
    s->pipe_fd = -1;
    pthread_mutex_unlock(&s->mu);

    if (fd >= 0) close(fd);
    if (pid > 0) {
        (void)kill(-pid, SIGTERM);
        (void)kill(pid, SIGTERM);
        int status = 0;
        int reaped = 0;
        for (int i = 0; i < 12; i++) {
            pid_t r = waitpid(pid, &status, WNOHANG);
            if (r == pid || r < 0) {
                reaped = 1;
                break;
            }
            nexus_screen_sleep_ms(20u);
        }
        if (!reaped) {
            (void)kill(-pid, SIGKILL);
            (void)kill(pid, SIGKILL);
            (void)waitpid(pid, &status, 0);
        }
    }
}

static int nexus_screen_spawn_argv(NexusNativeScreen *s, char *const argv[]) {
    int pfd[2];
    if (pipe(pfd) != 0) return 0;

    pid_t pid = fork();
    if (pid < 0) {
        close(pfd[0]);
        close(pfd[1]);
        return 0;
    }
    if (pid == 0) {
        (void)setpgid(0, 0);
        close(pfd[0]);
        dup2(pfd[1], STDOUT_FILENO);
        close(pfd[1]);
        int devnull_r = open("/dev/null", O_RDONLY);
        if (devnull_r >= 0) {
            dup2(devnull_r, STDIN_FILENO);
            close(devnull_r);
        }
        int devnull_w = open("/dev/null", O_WRONLY);
        if (devnull_w >= 0) {
            dup2(devnull_w, STDERR_FILENO);
            close(devnull_w);
        }
        execvp(argv[0], argv);
        _exit(127);
    }

    close(pfd[1]);
    int fl = fcntl(pfd[0], F_GETFL, 0);
    if (fl >= 0) (void)fcntl(pfd[0], F_SETFL, fl | O_NONBLOCK);

    pthread_mutex_lock(&s->mu);
    s->child_pid = pid;
    s->pipe_fd = pfd[0];
    pthread_mutex_unlock(&s->mu);
    return 1;
}

static int nexus_screen_read_frame_poll(NexusNativeScreen *s, uint8_t *dst,
                                        uint64_t timeout_ms) {
    size_t got = 0;
    uint64_t start_ms = nexus_screen_now_ms();
    int fd = -1;
    pthread_mutex_lock(&s->mu);
    fd = s->pipe_fd;
    pthread_mutex_unlock(&s->mu);
    if (fd < 0) return 0;

    while (got < NEXUS_SCREEN_BYTES) {
        if (nexus_screen_should_stop(s)) return 0;
        uint64_t now = nexus_screen_now_ms();
        if (now >= start_ms + timeout_ms) return 0;

        struct pollfd pfd;
        pfd.fd = fd;
        pfd.events = POLLIN | POLLHUP | POLLERR;
        pfd.revents = 0;
        int pr = poll(&pfd, 1, 50);
        if (pr < 0) {
            if (errno == EINTR) continue;
            return 0;
        }
        if (pr == 0) continue;

        ssize_t n = read(fd, dst + got, NEXUS_SCREEN_BYTES - got);
        if (n > 0) {
            got += (size_t)n;
        } else if (n == 0) {
            return 0;
        } else {
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) continue;
            return 0;
        }
    }
    return 1;
}

static int nexus_screen_stream_from_child(NexusNativeScreen *s, uint64_t first_timeout_ms) {
    int streamed_any = 0;
    while (!nexus_screen_should_stop(s)) {
        uint8_t *dst = s->buf[s->write_idx];
        if (!dst) break;
        uint64_t tmo = streamed_any ? 3000ULL : first_timeout_ms;
        if (!nexus_screen_read_frame_poll(s, dst, tmo)) {
            break;
        }
        nexus_screen_publish_frame(s);
        streamed_any = 1;
    }
    nexus_screen_reap_child(s);
    return streamed_any;
}

static int nexus_screen_try_portal_pipewire(NexusNativeScreen *s) {
    const char *wl = getenv("WAYLAND_DISPLAY");
    const char *pw_node = getenv("NEXUS_SCREEN_PW_NODE");
    if ((!wl || !wl[0]) && (!pw_node || !pw_node[0])) return 0;
    if (!nexus_screen_cmd_exists("gst-launch-1.0")) return 0;

    if (pw_node && pw_node[0]) {
        char path_arg[128];
        snprintf(path_arg, sizeof(path_arg), "path=%s", pw_node);
        char *argv[] = {
            (char *)"gst-launch-1.0", (char *)"-q",
            (char *)"pipewiresrc", path_arg, (char *)"do-timestamp=true",
            (char *)"!", (char *)"videoconvert",
            (char *)"!", (char *)"videoscale",
            (char *)"!", (char *)"video/x-raw,format=RGBA,width=512,height=288,framerate=15/1",
            (char *)"!", (char *)"fdsink", (char *)"fd=1",
            NULL
        };
        if (nexus_screen_spawn_argv(s, argv)) {
            nexus_screen_set_backend(s, NEXUS_SCREEN_BACKEND_PORTAL_PIPEWIRE, "pipewire-portal");
            if (nexus_screen_stream_from_child(s, 3500ULL)) return 1;
        }
        return 0;
    }

    if (!nexus_screen_cmd_exists("python3")) return 0;

    // Negotiate `org.freedesktop.portal.ScreenCast` via PyGObject/Gio (zero C D-Bus link dep)
    // and exec `gst-launch-1.0 pipewiresrc` streaming raw 512x288 RGBA to stdout.
    static const char *PORTAL_SCRIPT =
        "import os, sys, uuid\n"
        "try:\n"
        "    import gi\n"
        "    gi.require_version('Gio', '2.0')\n"
        "    from gi.repository import Gio, GLib\n"
        "except Exception:\n"
        "    sys.exit(2)\n"
        "bus = Gio.bus_get_sync(Gio.BusType.SESSION, None)\n"
        "sender = bus.get_unique_name()[1:].replace('.', '_')\n"
        "loop = GLib.MainLoop()\n"
        "res_box = [None]\n"
        "def call_req(method, args, tmo=25000):\n"
        "    tok = 'nx_' + uuid.uuid4().hex[:10]\n"
        "    req_path = f'/org/freedesktop/portal/desktop/request/{sender}/{tok}'\n"
        "    res_box[0] = None\n"
        "    def on_sig(_c, _s, _p, _i, _sig, params):\n"
        "        res_box[0] = params.unpack()\n"
        "        loop.quit()\n"
        "    sub = bus.signal_subscribe('org.freedesktop.portal.Desktop',\n"
        "        'org.freedesktop.portal.Request', 'Response', req_path, None,\n"
        "        Gio.DBusSignalFlags.NO_MATCH_RULE, on_sig)\n"
        "    tid = GLib.timeout_add(tmo, lambda: (loop.quit(), False)[1])\n"
        "    args[-1]['handle_token'] = GLib.Variant('s', tok)\n"
        "    bus.call_sync('org.freedesktop.portal.Desktop', '/org/freedesktop/portal/desktop',\n"
        "        'org.freedesktop.portal.ScreenCast', method,\n"
        "        GLib.Variant('(' + ''.join(a[0] for a in args[:-1]) + 'a{sv})', "
        "tuple([a[1] for a in args[:-1]] + [args[-1]])), None, Gio.DBusCallFlags.NONE, 5000, None)\n"
        "    loop.run()\n"
        "    GLib.source_remove(tid)\n"
        "    bus.signal_unsubscribe(sub)\n"
        "    if not res_box[0] or res_box[0][0] != 0:\n"
        "        sys.exit(3)\n"
        "    return res_box[0][1]\n"
        "stok = 'nx_s_' + uuid.uuid4().hex[:10]\n"
        "r1 = call_req('CreateSession', [{'session_handle_token': GLib.Variant('s', stok)}], 5000)\n"
        "sh = r1['session_handle']\n"
        "call_req('SelectSources', [('o', sh), {'types': GLib.Variant('u', 3), 'multiple': GLib.Variant('b', False)}], 5000)\n"
        "r3 = call_req('Start', [('o', sh), ('s', ''), {}], 25000)\n"
        "streams = r3.get('streams', [])\n"
        "if not streams:\n"
        "    sys.exit(4)\n"
        "node_id = str(streams[0][0])\n"
        "res, fd_list = bus.call_with_unix_fd_list_sync('org.freedesktop.portal.Desktop',\n"
        "    '/org/freedesktop/portal/desktop', 'org.freedesktop.portal.ScreenCast',\n"
        "    'OpenPipeWireRemote', GLib.Variant('(oa{sv})', (sh, {})), None,\n"
        "    Gio.DBusCallFlags.NONE, 5000, None, None)\n"
        "pw_fd = fd_list.steal_fds()[res.unpack()[0]]\n"
        "os.set_inheritable(pw_fd, True)\n"
        "os.execvp('gst-launch-1.0', ['gst-launch-1.0', '-q', 'pipewiresrc',\n"
        "    f'fd={pw_fd}', f'path={node_id}', 'do-timestamp=true', '!', 'videoconvert',\n"
        "    '!', 'videoscale', '!', 'video/x-raw,format=RGBA,width=512,height=288,framerate=15/1',\n"
        "    '!', 'fdsink', 'fd=1'])\n";

    char *argv[] = { (char *)"python3", (char *)"-c", (char *)PORTAL_SCRIPT, NULL };
    if (nexus_screen_spawn_argv(s, argv)) {
        nexus_screen_set_backend(s, NEXUS_SCREEN_BACKEND_PORTAL_PIPEWIRE, "pipewire-portal");
        if (nexus_screen_stream_from_child(s, 26000ULL)) return 1;
    }
    return 0;
}

static int nexus_screen_try_x11_ffmpeg(NexusNativeScreen *s) {
    const char *disp = getenv("DISPLAY");
    if (!disp || !disp[0]) return 0;
    if (!nexus_screen_cmd_exists("ffmpeg")) return 0;

    char *argv[] = {
        (char *)"ffmpeg",
        (char *)"-hide_banner", (char *)"-loglevel", (char *)"quiet", (char *)"-nostdin",
        (char *)"-f", (char *)"x11grab",
        (char *)"-framerate", (char *)"15",
        (char *)"-i", (char *)disp,
        (char *)"-vf", (char *)"scale=512:288:flags=fast_bilinear,format=rgba",
        (char *)"-f", (char *)"rawvideo",
        (char *)"-pix_fmt", (char *)"rgba",
        (char *)"-",
        NULL
    };
    if (!nexus_screen_spawn_argv(s, argv)) return 0;
    nexus_screen_set_backend(s, NEXUS_SCREEN_BACKEND_X11_FFMPEG, "x11-ffmpeg");
    return nexus_screen_stream_from_child(s, 2500ULL);
}

static void nexus_screen_run_synthetic_loop(NexusNativeScreen *s, int is_diagnostic) {
    uint64_t fidx = 0;
    const unsigned int frame_ms = 1000u / NEXUS_SCREEN_FPS; // ~66ms
    while (!nexus_screen_should_stop(s)) {
        uint8_t *dst = s->buf[s->write_idx];
        if (!dst) break;
        nexus_screen_render_testcard(dst, fidx++, is_diagnostic);
        nexus_screen_publish_frame(s);
        // Sleep in small slices so stop wakes up within <= 12ms
        for (unsigned int waited = 0; waited < frame_ms; waited += 10u) {
            if (nexus_screen_should_stop(s)) break;
            unsigned int slice = (frame_ms - waited < 10u) ? (frame_ms - waited) : 10u;
            nexus_screen_sleep_ms(slice);
        }
    }
}

static void *nexus_screen_worker(void *arg) {
    NexusNativeScreen *s = (NexusNativeScreen *)arg;
    const char *test_env = getenv("NEXUS_TEST_SCREEN");
    int force_test = s->is_hidden || (test_env && atoi(test_env) != 0);

    if (force_test) {
        nexus_screen_set_backend(s, NEXUS_SCREEN_BACKEND_TESTCARD, "testcard");
        nexus_screen_run_synthetic_loop(s, 0);
        return NULL;
    }

    // Interactive desktop capture: try Wayland Portal+PipeWire first, then X11 ffmpeg,
    // and gracefully fall back to animated diagnostic card if compositor refuses capture.
    if (!nexus_screen_should_stop(s)) {
        if (nexus_screen_try_portal_pipewire(s)) {
            if (nexus_screen_should_stop(s)) return NULL;
        }
    }
    if (!nexus_screen_should_stop(s)) {
        if (nexus_screen_try_x11_ffmpeg(s)) {
            if (nexus_screen_should_stop(s)) return NULL;
        }
    }
    if (!nexus_screen_should_stop(s)) {
        nexus_screen_set_backend(s, NEXUS_SCREEN_BACKEND_DIAGNOSTIC, "diagnostic-fallback");
        nexus_screen_set_status_note(
            s, "Screen capture unavailable (compositor restricted) - showing diagnostic feed");
        nexus_screen_run_synthetic_loop(s, 1);
    }
    return NULL;
}

// =========================================================================
// Public Lifecycle & Non-Blocking Main-Thread Polling API
// =========================================================================

static void nexus_screen_init(NexusNativeScreen *s, int is_hidden) {
    if (!s) return;
    memset(s, 0, sizeof(*s));
    pthread_mutex_init(&s->mu, NULL);
    s->mu_init = 1;
    s->is_hidden = is_hidden ? 1 : 0;
    s->pipe_fd = -1;
    s->write_idx = 0;
    s->ready_idx = 1;
    s->read_idx = 2;
    snprintf(s->backend_name, sizeof(s->backend_name), "none");
}

static int nexus_screen_start(NexusNativeScreen *s) {
    if (!s || !s->mu_init) return 0;
    if (s->active) return 1;

    for (int i = 0; i < 3; i++) {
        if (!s->buf[i]) {
            s->buf[i] = (uint8_t *)calloc(1, NEXUS_SCREEN_BYTES);
            if (!s->buf[i]) return 0;
        }
    }

    pthread_mutex_lock(&s->mu);
    s->stop_requested = 0;
    s->has_new_frame = 0;
    s->status_note_dirty = 0;
    s->status_note[0] = '\0';
    s->write_idx = 0;
    s->ready_idx = 1;
    s->read_idx = 2;
    s->child_pid = 0;
    s->pipe_fd = -1;
    const char *test_env = getenv("NEXUS_TEST_SCREEN");
    if (s->is_hidden || (test_env && atoi(test_env) != 0)) {
        s->backend = NEXUS_SCREEN_BACKEND_TESTCARD;
        snprintf(s->backend_name, sizeof(s->backend_name), "testcard");
    } else {
        s->backend = NEXUS_SCREEN_BACKEND_NONE;
        snprintf(s->backend_name, sizeof(s->backend_name), "starting");
    }
    pthread_mutex_unlock(&s->mu);

    if (pthread_create(&s->thread, NULL, nexus_screen_worker, s) != 0) {
        return 0;
    }
    s->thread_started = 1;
    s->active = 1;
    return 1;
}

static void nexus_screen_stop(NexusNativeScreen *s) {
    if (!s || !s->mu_init) return;
    if (s->thread_started) {
        pid_t pid_to_poke = 0;
        pthread_mutex_lock(&s->mu);
        s->stop_requested = 1;
        pid_to_poke = s->child_pid;
        pthread_mutex_unlock(&s->mu);

        if (pid_to_poke > 0) {
            (void)kill(-pid_to_poke, SIGTERM);
            (void)kill(pid_to_poke, SIGTERM);
        }
        pthread_join(s->thread, NULL);
        s->thread_started = 0;
    }
    nexus_screen_reap_child(s);

    pthread_mutex_lock(&s->mu);
    s->active = 0;
    s->stop_requested = 0;
    s->has_new_frame = 0;
    s->status_note_dirty = 0;
    s->backend = NEXUS_SCREEN_BACKEND_NONE;
    snprintf(s->backend_name, sizeof(s->backend_name), "none");
    pthread_mutex_unlock(&s->mu);
}

static void nexus_screen_destroy(NexusNativeScreen *s) {
    if (!s) return;
    nexus_screen_stop(s);
    for (int i = 0; i < 3; i++) {
        free(s->buf[i]);
        s->buf[i] = NULL;
    }
    if (s->mu_init) {
        pthread_mutex_destroy(&s->mu);
        s->mu_init = 0;
    }
}

static int nexus_screen_toggle(NexusNativeScreen *s) {
    if (!s) return 0;
    if (s->active) {
        nexus_screen_stop(s);
        return 0;
    }
    return nexus_screen_start(s);
}

static int nexus_screen_is_active(NexusNativeScreen *s) {
    return (s && s->active) ? 1 : 0;
}

static const uint8_t *nexus_screen_acquire_frame(NexusNativeScreen *s,
                                                 uint32_t *out_w, uint32_t *out_h) {
    if (!s || !s->mu_init || !s->active) return NULL;
    const uint8_t *frame = NULL;
    pthread_mutex_lock(&s->mu);
    if (s->has_new_frame && s->buf[s->ready_idx]) {
        int tmp = s->read_idx;
        s->read_idx = s->ready_idx;
        s->ready_idx = tmp;
        s->has_new_frame = 0;
        s->consumed_frames++;
        frame = s->buf[s->read_idx];
        if (out_w) *out_w = NEXUS_SCREEN_W;
        if (out_h) *out_h = NEXUS_SCREEN_H;
    }
    pthread_mutex_unlock(&s->mu);
    return frame;
}

static int nexus_screen_take_status_note(NexusNativeScreen *s, char *out, size_t cap) {
    if (!s || !s->mu_init || !out || cap == 0) return 0;
    int got = 0;
    pthread_mutex_lock(&s->mu);
    if (s->status_note_dirty && s->status_note[0]) {
        snprintf(out, cap, "%s", s->status_note);
        s->status_note_dirty = 0;
        got = 1;
    }
    pthread_mutex_unlock(&s->mu);
    return got;
}

static void nexus_screen_get_backend_name(NexusNativeScreen *s, char *out, size_t cap) {
    if (!out || cap == 0) return;
    if (!s || !s->mu_init) {
        snprintf(out, cap, "none");
        return;
    }
    pthread_mutex_lock(&s->mu);
    snprintf(out, cap, "%s", s->backend_name);
    pthread_mutex_unlock(&s->mu);
}

static void nexus_screen_stats(NexusNativeScreen *s, uint64_t *produced, uint64_t *consumed) {
    if (!s || !s->mu_init) {
        if (produced) *produced = 0;
        if (consumed) *consumed = 0;
        return;
    }
    pthread_mutex_lock(&s->mu);
    if (produced) *produced = s->produced_frames;
    if (consumed) *consumed = s->consumed_frames;
    pthread_mutex_unlock(&s->mu);
}

#endif // NEXUS_NATIVE_SCREEN_H
