/*
 * Portable OS & struct-ABI shims for the Glorious standard library and driver
 * (`compiler/runtime/abi_shims.c`).
 *
 * Eliminates hardcoded x86-64 glibc byte offsets for `struct stat`, `struct dirent`,
 * `struct epoll_event`, `struct itimerspec`, `struct passwd`, `pthread_mutex_t`,
 * `pthread_cond_t`, and Linux-only syscalls (`memfd_create`, `fork`, `getrandom`,
 * `/proc/self/cmdline`, `/proc/self/exe`), enabling clean native builds across
 * x86-64/aarch64 Linux (glibc/musl/Android), macOS, and Windows (MinGW/UCRT).
 */

#if !defined(_WIN32)
#  if defined(__linux__) && !defined(_GNU_SOURCE)
#    define _GNU_SOURCE
#  endif
#  if !defined(_POSIX_C_SOURCE)
#    define _POSIX_C_SOURCE 200809L
#  endif
#  if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#    define _DARWIN_C_SOURCE
#  endif
#endif

#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <errno.h>

#if defined(_WIN32)
#  define WIN32_LEAN_AND_MEAN
#  define SECURITY_WIN32
#  include <winsock2.h>
#  include <ws2tcpip.h>
#  include <windows.h>
#  include <bcrypt.h>
#  include <sspi.h>
#  include <schannel.h>
#  include <wincrypt.h>
#  include <io.h>
#  include <fcntl.h>
#  include <direct.h>
#  include <sys/stat.h>
#else
#  include <unistd.h>
#  include <fcntl.h>
#  include <dirent.h>
#  include <signal.h>
#  include <time.h>
#  include <pwd.h>
#  include <poll.h>
#  include <pthread.h>
#  include <dlfcn.h>
#  if defined(__GLIBC__) || defined(__APPLE__)
#    include <execinfo.h>
#  endif
#  include <sys/types.h>
#  include <sys/stat.h>
#  include <sys/time.h>
#  include <sys/wait.h>
#  include <sys/socket.h>
#  include <netinet/in.h>
#  include <netinet/tcp.h>
#  include <netdb.h>
#  if defined(__linux__)
#    include <elf.h>
#    include <linux/futex.h>
#    include <sys/syscall.h>
#    include <sys/epoll.h>
#    include <sys/eventfd.h>
#    include <sys/timerfd.h>
#    include <sys/random.h>
#    include <sys/mman.h>
#  endif
#  if defined(__APPLE__)
#    include <mach-o/dyld.h>
#    include <crt_externs.h>
#  endif
extern char **environ;
#endif

/* ============================================================================
 * Platform detection & self executable path
 * ============================================================================ */

int32_t glo_abi_is_windows(void) {
#if defined(_WIN32)
    return 1;
#else
    return 0;
#endif
}

int32_t glo_abi_self_exe(char *buf, size_t cap) {
    if (!buf || cap < 2) return -1;
#if defined(_WIN32)
    DWORD n = GetModuleFileNameA(NULL, buf, (DWORD)(cap - 1));
    if (n == 0 || n >= (DWORD)(cap - 1)) return -1;
    buf[n] = '\0';
    return (int32_t)n;
#elif defined(__linux__)
    ssize_t n = readlink("/proc/self/exe", buf, cap - 1);
    if (n < 0) return -1;
    buf[n] = '\0';
    return (int32_t)n;
#elif defined(__APPLE__)
    uint32_t sz = (uint32_t)cap;
    if (_NSGetExecutablePath(buf, &sz) != 0) return -1;
    return (int32_t)strlen(buf);
#else
    (void)buf; (void)cap;
    return -1;
#endif
}

/* ============================================================================
 * Windows error helper
 * ============================================================================ */

#if defined(_WIN32)
static void glo_win_set_errno(DWORD err) {
    switch (err) {
        case ERROR_FILE_NOT_FOUND:
        case ERROR_PATH_NOT_FOUND:
            errno = ENOENT; break;
        case ERROR_ACCESS_DENIED:
        case ERROR_SHARING_VIOLATION:
            errno = EACCES; break;
        case ERROR_ALREADY_EXISTS:
        case ERROR_FILE_EXISTS:
            errno = EEXIST; break;
        case ERROR_DIRECTORY:
            errno = ENOTDIR; break;
        case ERROR_DIR_NOT_EMPTY:
            errno = ENOTEMPTY; break;
        case ERROR_INVALID_PARAMETER:
        case ERROR_INVALID_NAME:
            errno = EINVAL; break;
        case ERROR_NOT_ENOUGH_MEMORY:
        case ERROR_OUTOFMEMORY:
            errno = ENOMEM; break;
        default:
            errno = EIO; break;
    }
}

static int64_t glo_filetime_to_unix_ns(FILETIME ft) {
    uint64_t ticks = ((uint64_t)ft.dwHighDateTime << 32) | (uint64_t)ft.dwLowDateTime;
    const uint64_t EPOCH_DIFF = 116444736000000000ULL;
    if (ticks < EPOCH_DIFF) return 0;
    return (int64_t)((ticks - EPOCH_DIFF) * 100ULL);
}
#endif

/* ============================================================================
 * File, directory, metadata & copy shims
 * ============================================================================ */

int32_t glo_abi_open(const char *path, int32_t mode) {
#if defined(_WIN32)
    int flags = _O_BINARY;
    int pmode = _S_IREAD | _S_IWRITE;
    switch (mode) {
        case 0: flags |= _O_RDONLY; break;
        case 1: flags |= _O_WRONLY | _O_CREAT | _O_TRUNC; break;
        case 2: flags |= _O_RDWR; break;
        case 3: flags |= _O_WRONLY | _O_CREAT | _O_APPEND; break;
        default: flags |= _O_WRONLY | _O_CREAT | _O_EXCL; break;
    }
    return (int32_t)_open(path, flags, pmode);
#else
    int flags = 0;
    switch (mode) {
        case 0: flags = O_RDONLY; break;
        case 1: flags = O_WRONLY | O_CREAT | O_TRUNC; break;
        case 2: flags = O_RDWR; break;
        case 3: flags = O_WRONLY | O_CREAT | O_APPEND; break;
        default: flags = O_WRONLY | O_CREAT | O_EXCL; break;
    }
    return (int32_t)open(path, flags, 0644);
#endif
}

#if defined(_WIN32)
static int glo_win_rfd_is_synthetic(int32_t fd);
static int32_t glo_win_rfd_close(int32_t fd);
#endif

int32_t glo_abi_close(int32_t fd) {
#if defined(_WIN32)
    if (glo_win_rfd_is_synthetic(fd)) return glo_win_rfd_close(fd);
    return (int32_t)_close(fd);
#else
    return (int32_t)close(fd);
#endif
}

int64_t glo_abi_lseek(int32_t fd, int64_t offset, int32_t whence) {
#if defined(_WIN32)
    return (int64_t)_lseeki64(fd, offset, whence);
#else
    return (int64_t)lseek(fd, (off_t)offset, whence);
#endif
}

int32_t glo_abi_fsync(int32_t fd) {
#if defined(_WIN32)
    return (int32_t)_commit(fd);
#else
    return (int32_t)fsync(fd);
#endif
}

int32_t glo_abi_mkdir(const char *path) {
#if defined(_WIN32)
    return (int32_t)_mkdir(path);
#else
    return (int32_t)mkdir(path, 0755);
#endif
}

int32_t glo_abi_unlink(const char *path) {
#if defined(_WIN32)
    return (int32_t)_unlink(path);
#else
    return (int32_t)unlink(path);
#endif
}

int32_t glo_abi_rmdir(const char *path) {
#if defined(_WIN32)
    return (int32_t)_rmdir(path);
#else
    return (int32_t)rmdir(path);
#endif
}

int32_t glo_abi_rename(const char *from, const char *to) {
#if defined(_WIN32)
    if (MoveFileExA(from, to, MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED)) {
        return 0;
    }
    glo_win_set_errno(GetLastError());
    return -1;
#else
    return (int32_t)rename(from, to);
#endif
}

int32_t glo_abi_copy_file(const char *src, const char *dst) {
#if defined(_WIN32)
    if (CopyFileA(src, dst, FALSE)) return 0;
    glo_win_set_errno(GetLastError());
    return -1;
#else
    int in_fd = open(src, O_RDONLY);
    if (in_fd < 0) return -1;
    struct stat st;
    mode_t mode = 0644;
    if (fstat(in_fd, &st) == 0) {
        mode = st.st_mode & 0777;
    }
    int out_fd = open(dst, O_WRONLY | O_CREAT | O_TRUNC, mode);
    if (out_fd < 0) {
        int saved = errno;
        close(in_fd);
        errno = saved;
        return -1;
    }
    uint8_t buf[65536];
    int ok = 1;
    for (;;) {
        ssize_t n = read(in_fd, buf, sizeof(buf));
        if (n < 0) {
            if (errno == EINTR) continue;
            ok = 0;
            break;
        }
        if (n == 0) break;
        size_t off = 0;
        while (off < (size_t)n) {
            ssize_t w = write(out_fd, buf + off, (size_t)n - off);
            if (w < 0) {
                if (errno == EINTR) continue;
                ok = 0;
                break;
            }
            off += (size_t)w;
        }
        if (!ok) break;
    }
    int saved = errno;
    if (ok) (void)fchmod(out_fd, mode);
    close(in_fd);
    if (close(out_fd) < 0) {
        if (ok) { ok = 0; saved = errno; }
    }
    if (!ok) {
        errno = saved;
        return -1;
    }
    return 0;
#endif
}

/*
 * out6 layout (6 x int64_t = 48 bytes):
 *   out6[0]: kind (0=File, 1=Dir, 2=Symlink, 3=Other)
 *   out6[1]: size (bytes)
 *   out6[2]: mode (low 12 permission bits + file type bits)
 *   out6[3]: modified (ns since Unix epoch)
 *   out6[4]: accessed (ns since Unix epoch)
 *   out6[5]: changed  (ns since Unix epoch)
 */
int32_t glo_abi_stat(const char *path, int32_t follow, int64_t *out6) {
    if (!path || !out6) { errno = EINVAL; return -1; }
#if defined(_WIN32)
    WIN32_FILE_ATTRIBUTE_DATA data;
    if (!GetFileAttributesExA(path, GetFileExInfoStandard, &data)) {
        glo_win_set_errno(GetLastError());
        return -1;
    }
    int64_t kind = 3;
    int64_t mode = 0644;
    if (!follow && (data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
        kind = 2;
    } else if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
        kind = 1;
        mode = 0755;
    } else {
        kind = 0;
        mode = (data.dwFileAttributes & FILE_ATTRIBUTE_READONLY) ? 0444 : 0644;
    }
    uint64_t sz = ((uint64_t)data.nFileSizeHigh << 32) | (uint64_t)data.nFileSizeLow;
    out6[0] = kind;
    out6[1] = (int64_t)sz;
    out6[2] = mode;
    out6[3] = glo_filetime_to_unix_ns(data.ftLastWriteTime);
    out6[4] = glo_filetime_to_unix_ns(data.ftLastAccessTime);
    out6[5] = glo_filetime_to_unix_ns(data.ftCreationTime);
    return 0;
#else
    struct stat st;
    int r = follow ? stat(path, &st) : lstat(path, &st);
    if (r < 0) return -1;
    int64_t kind = 3;
    if (S_ISREG(st.st_mode)) kind = 0;
    else if (S_ISDIR(st.st_mode)) kind = 1;
    else if (S_ISLNK(st.st_mode)) kind = 2;
    out6[0] = kind;
    out6[1] = (int64_t)st.st_size;
    out6[2] = (int64_t)(st.st_mode & 07777);
#  if defined(__APPLE__)
    out6[3] = (int64_t)st.st_mtimespec.tv_sec * 1000000000LL + (int64_t)st.st_mtimespec.tv_nsec;
    out6[4] = (int64_t)st.st_atimespec.tv_sec * 1000000000LL + (int64_t)st.st_atimespec.tv_nsec;
    out6[5] = (int64_t)st.st_ctimespec.tv_sec * 1000000000LL + (int64_t)st.st_ctimespec.tv_nsec;
#  else
    out6[3] = (int64_t)st.st_mtim.tv_sec * 1000000000LL + (int64_t)st.st_mtim.tv_nsec;
    out6[4] = (int64_t)st.st_atim.tv_sec * 1000000000LL + (int64_t)st.st_atim.tv_nsec;
    out6[5] = (int64_t)st.st_ctim.tv_sec * 1000000000LL + (int64_t)st.st_ctim.tv_nsec;
#  endif
    return 0;
#endif
}

int32_t glo_abi_file_kind(const char *path) {
    if (!path) { errno = EINVAL; return -1; }
#if defined(_WIN32)
    DWORD attr = GetFileAttributesA(path);
    if (attr == INVALID_FILE_ATTRIBUTES) {
        glo_win_set_errno(GetLastError());
        return -1;
    }
    return (attr & FILE_ATTRIBUTE_DIRECTORY) ? 1 : 0;
#else
    struct stat st;
    if (stat(path, &st) < 0) return -1;
    return S_ISDIR(st.st_mode) ? 1 : 0;
#endif
}

#if defined(_WIN32)
typedef struct {
    HANDLE handle;
    WIN32_FIND_DATAA data;
    int first;
    int done;
} GloWinDir;

void *glo_abi_opendir(const char *path) {
    if (!path) { errno = EINVAL; return NULL; }
    size_t len = strlen(path);
    char *pat = (char *)malloc(len + 4);
    if (!pat) { errno = ENOMEM; return NULL; }
    memcpy(pat, path, len);
    if (len > 0 && pat[len - 1] != '/' && pat[len - 1] != '\\') {
        pat[len++] = '\\';
    }
    pat[len++] = '*';
    pat[len] = '\0';
    GloWinDir *d = (GloWinDir *)malloc(sizeof(GloWinDir));
    if (!d) { free(pat); errno = ENOMEM; return NULL; }
    d->handle = FindFirstFileA(pat, &d->data);
    free(pat);
    if (d->handle == INVALID_HANDLE_VALUE) {
        DWORD err = GetLastError();
        free(d);
        glo_win_set_errno(err);
        return NULL;
    }
    d->first = 1;
    d->done = 0;
    return (void *)d;
}

const char *glo_abi_readdir_name(void *dir) {
    GloWinDir *d = (GloWinDir *)dir;
    if (!d || d->done) return NULL;
    if (d->first) {
        d->first = 0;
        return d->data.cFileName;
    }
    if (!FindNextFileA(d->handle, &d->data)) {
        d->done = 1;
        return NULL;
    }
    return d->data.cFileName;
}

int32_t glo_abi_closedir(void *dir) {
    GloWinDir *d = (GloWinDir *)dir;
    if (!d) return 0;
    if (d->handle != INVALID_HANDLE_VALUE) FindClose(d->handle);
    free(d);
    return 0;
}
#else
void *glo_abi_opendir(const char *path) {
    return (void *)opendir(path);
}

const char *glo_abi_readdir_name(void *dir) {
    if (!dir) return NULL;
    struct dirent *ent = readdir((DIR *)dir);
    return ent ? ent->d_name : NULL;
}

int32_t glo_abi_closedir(void *dir) {
    if (!dir) return 0;
    return (int32_t)closedir((DIR *)dir);
}
#endif

/* ============================================================================
 * Clocks, sleep, and OS entropy
 * ============================================================================ */

int64_t glo_abi_clock_ns(int32_t which) {
#if defined(_WIN32)
    if (which == 0) {
        FILETIME ft;
        GetSystemTimeAsFileTime(&ft);
        return glo_filetime_to_unix_ns(ft);
    } else {
        static LARGE_INTEGER freq = {0};
        if (freq.QuadPart == 0) QueryPerformanceFrequency(&freq);
        LARGE_INTEGER ctr;
        QueryPerformanceCounter(&ctr);
        if (freq.QuadPart <= 0) return 0;
        int64_t secs = ctr.QuadPart / freq.QuadPart;
        int64_t rem = ctr.QuadPart % freq.QuadPart;
        return secs * 1000000000LL + (rem * 1000000000LL) / freq.QuadPart;
    }
#else
    struct timespec ts;
    ts.tv_sec = 0;
    ts.tv_nsec = 0;
    clockid_t clk = (which == 0) ? CLOCK_REALTIME : CLOCK_MONOTONIC;
    (void)clock_gettime(clk, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + (int64_t)ts.tv_nsec;
#endif
}

void glo_abi_sleep_ns(int64_t secs, int64_t nanos) {
    if (secs < 0) secs = 0;
    if (nanos < 0) nanos = 0;
#if defined(_WIN32)
    uint64_t ms = (uint64_t)secs * 1000ULL + ((uint64_t)nanos + 999999ULL) / 1000000ULL;
    while (ms > 0) {
        DWORD chunk = (ms > 0x7FFFFFFFULL) ? 0x7FFFFFFFUL : (DWORD)ms;
        Sleep(chunk);
        ms -= chunk;
    }
#else
    struct timespec req, rem;
    req.tv_sec = (time_t)secs;
    req.tv_nsec = (long)nanos;
    while (nanosleep(&req, &rem) < 0 && errno == EINTR) {
        req = rem;
    }
#endif
}

int64_t glo_abi_getrandom_once(void *buf, size_t n) {
    if (n == 0) return 0;
#if defined(_WIN32)
    size_t chunk = (n > 0x7FFFFFFFUL) ? 0x7FFFFFFFUL : n;
    NTSTATUS st = BCryptGenRandom(NULL, (PUCHAR)buf, (ULONG)chunk, BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    if (st < 0) {
        errno = EIO;
        return -1;
    }
    return (int64_t)chunk;
#elif defined(__linux__)
    ssize_t r = getrandom(buf, n, 0);
    return (int64_t)r;
#elif defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__) || defined(__NetBSD__)
    arc4random_buf(buf, n);
    return (int64_t)n;
#else
    int fd = open("/dev/urandom", O_RDONLY);
    if (fd < 0) return -1;
    ssize_t r = read(fd, buf, n);
    int saved = errno;
    close(fd);
    errno = saved;
    return (int64_t)r;
#endif
}

/* ============================================================================
 * Byte buffer helper for args, env_vars, and subprocess capture
 * ============================================================================ */

typedef struct {
    uint8_t *ptr;
    size_t len;
    size_t cap;
} GloBuf;

static int glo_buf_push(GloBuf *b, const void *data, size_t n) {
    if (n == 0) return 1;
    if (b->len + n > b->cap) {
        size_t ncap = b->cap ? b->cap * 2 : 256;
        while (ncap < b->len + n) ncap *= 2;
        uint8_t *np = (uint8_t *)realloc(b->ptr, ncap);
        if (!np) return 0;
        b->ptr = np;
        b->cap = ncap;
    }
    memcpy(b->ptr + b->len, data, n);
    b->len += n;
    return 1;
}

#if defined(_WIN32)
static int glo_buf_push_byte(GloBuf *b, uint8_t c) {
    return glo_buf_push(b, &c, 1);
}
#endif

/* ============================================================================
 * Process args, env, home_dir, cwd
 * ============================================================================ */

int32_t glo_abi_getcwd(char *buf, size_t cap) {
    if (!buf || cap == 0) { errno = EINVAL; return -1; }
#if defined(_WIN32)
    return _getcwd(buf, (int)cap) ? 0 : -1;
#else
    return getcwd(buf, cap) ? 0 : -1;
#endif
}

int32_t glo_abi_chdir(const char *path) {
#if defined(_WIN32)
    return (int32_t)_chdir(path);
#else
    return (int32_t)chdir(path);
#endif
}

int32_t glo_abi_set_env(const char *name, const char *value) {
    if (!name || name[0] == '\0' || strchr(name, '=') != NULL) {
        errno = EINVAL;
        return -1;
    }
#if defined(_WIN32)
    if (value == NULL) {
        return (_putenv_s(name, "") == 0) ? 0 : -1;
    }
    return (_putenv_s(name, value) == 0) ? 0 : -1;
#else
    if (value == NULL) return (int32_t)unsetenv(name);
    return (int32_t)setenv(name, value, 1);
#endif
}

int32_t glo_abi_get_args(uint8_t **out_buf, size_t *out_len) {
    if (!out_buf || !out_len) { errno = EINVAL; return -1; }
    *out_buf = NULL;
    *out_len = 0;
    GloBuf b = {NULL, 0, 0};
#if defined(_WIN32)
    const wchar_t *cmd = GetCommandLineW();
    if (!cmd) { errno = EIO; return -1; }
    int wlen = (int)wcslen(cmd);
    int ulen = WideCharToMultiByte(CP_UTF8, 0, cmd, wlen, NULL, 0, NULL, NULL);
    char *u8 = (char *)malloc((size_t)ulen + 1);
    if (!u8) { errno = ENOMEM; return -1; }
    WideCharToMultiByte(CP_UTF8, 0, cmd, wlen, u8, ulen, NULL, NULL);
    u8[ulen] = '\0';

    /* Standard Windows CRT argv parsing rules (supports argv[0] + quoted args). */
    size_t i = 0;
    size_t n = (size_t)ulen;
    int first = 1;
    while (i < n) {
        while (i < n && (u8[i] == ' ' || u8[i] == '\t')) i++;
        if (i >= n) break;
        if (first) {
            first = 0;
            int in_q = 0;
            while (i < n) {
                char c = u8[i++];
                if (c == '"') { in_q = !in_q; continue; }
                if (!in_q && (c == ' ' || c == '\t')) break;
                if (!glo_buf_push_byte(&b, (uint8_t)c)) { free(u8); free(b.ptr); errno = ENOMEM; return -1; }
            }
            if (!glo_buf_push_byte(&b, 0)) { free(u8); free(b.ptr); errno = ENOMEM; return -1; }
        } else {
            int in_q = 0;
            while (i < n) {
                char c = u8[i];
                if (!in_q && (c == ' ' || c == '\t')) break;
                if (c == '\\') {
                    size_t bs = 0;
                    while (i < n && u8[i] == '\\') { bs++; i++; }
                    if (i < n && u8[i] == '"') {
                        for (size_t k = 0; k < bs / 2; k++) {
                            if (!glo_buf_push_byte(&b, '\\')) { free(u8); free(b.ptr); errno = ENOMEM; return -1; }
                        }
                        if (bs % 2 == 1) {
                            if (!glo_buf_push_byte(&b, '"')) { free(u8); free(b.ptr); errno = ENOMEM; return -1; }
                            i++;
                        } else {
                            in_q = !in_q;
                            i++;
                        }
                    } else {
                        for (size_t k = 0; k < bs; k++) {
                            if (!glo_buf_push_byte(&b, '\\')) { free(u8); free(b.ptr); errno = ENOMEM; return -1; }
                        }
                    }
                } else if (c == '"') {
                    if (in_q && i + 1 < n && u8[i + 1] == '"') {
                        if (!glo_buf_push_byte(&b, '"')) { free(u8); free(b.ptr); errno = ENOMEM; return -1; }
                        i += 2;
                    } else {
                        in_q = !in_q;
                        i++;
                    }
                } else {
                    if (!glo_buf_push_byte(&b, (uint8_t)c)) { free(u8); free(b.ptr); errno = ENOMEM; return -1; }
                    i++;
                }
            }
            if (!glo_buf_push_byte(&b, 0)) { free(u8); free(b.ptr); errno = ENOMEM; return -1; }
        }
    }
    free(u8);
#elif defined(__linux__)
    int fd = open("/proc/self/cmdline", O_RDONLY);
    if (fd < 0) return -1;
    uint8_t chunk[4096];
    for (;;) {
        ssize_t r = read(fd, chunk, sizeof(chunk));
        if (r < 0) {
            if (errno == EINTR) continue;
            int saved = errno;
            close(fd);
            free(b.ptr);
            errno = saved;
            return -1;
        }
        if (r == 0) break;
        if (!glo_buf_push(&b, chunk, (size_t)r)) {
            close(fd);
            free(b.ptr);
            errno = ENOMEM;
            return -1;
        }
    }
    close(fd);
#elif defined(__APPLE__)
    int *argcp = _NSGetArgc();
    char ***argvp = _NSGetArgv();
    if (argcp && argvp && *argvp) {
        int argc = *argcp;
        char **argv = *argvp;
        for (int i = 0; i < argc; i++) {
            const char *s = argv[i] ? argv[i] : "";
            if (!glo_buf_push(&b, s, strlen(s) + 1)) {
                free(b.ptr);
                errno = ENOMEM;
                return -1;
            }
        }
    }
#endif
    *out_buf = b.ptr;
    *out_len = b.len;
    return 0;
}

int32_t glo_abi_env_vars(uint8_t **out_buf, size_t *out_len) {
    if (!out_buf || !out_len) { errno = EINVAL; return -1; }
    *out_buf = NULL;
    *out_len = 0;
    GloBuf b = {NULL, 0, 0};
#if defined(_WIN32)
    LPCH env = GetEnvironmentStringsA();
    if (!env) return 0;
    const char *p = env;
    while (*p) {
        size_t len = strlen(p);
        if (!glo_buf_push(&b, p, len + 1)) {
            FreeEnvironmentStringsA(env);
            free(b.ptr);
            errno = ENOMEM;
            return -1;
        }
        p += len + 1;
    }
    FreeEnvironmentStringsA(env);
#else
    if (environ) {
        for (char **ep = environ; *ep != NULL; ep++) {
            size_t len = strlen(*ep);
            if (!glo_buf_push(&b, *ep, len + 1)) {
                free(b.ptr);
                errno = ENOMEM;
                return -1;
            }
        }
    }
#endif
    *out_buf = b.ptr;
    *out_len = b.len;
    return 0;
}

int32_t glo_abi_home_dir(char **out_buf, size_t *out_len) {
    if (!out_buf || !out_len) return 1;
    *out_buf = NULL;
    *out_len = 0;
    const char *h = getenv("HOME");
#if defined(_WIN32)
    if (!h || h[0] == '\0') h = getenv("USERPROFILE");
#else
    if (!h || h[0] == '\0') {
        struct passwd *pw = getpwuid(getuid());
        if (pw && pw->pw_dir && pw->pw_dir[0] != '\0') h = pw->pw_dir;
    }
#endif
    if (!h || h[0] == '\0') return 1;
    size_t len = strlen(h);
    char *copy = (char *)malloc(len + 1);
    if (!copy) return 1;
    memcpy(copy, h, len + 1);
    *out_buf = copy;
    *out_len = len;
    return 0;
}

/* ============================================================================
 * Subprocess execution (`run_process` and `ChildProcess`)
 * ============================================================================ */

#if defined(_WIN32)
typedef struct {
    HANDLE h;
    GloBuf buf;
    int ok;
} GloWinPipeReader;

static DWORD WINAPI glo_win_read_pipe_thread(LPVOID param) {
    GloWinPipeReader *r = (GloWinPipeReader *)param;
    uint8_t tmp[65536];
    DWORD got = 0;
    r->ok = 1;
    while (ReadFile(r->h, tmp, sizeof(tmp), &got, NULL) && got > 0) {
        if (!glo_buf_push(&r->buf, tmp, (size_t)got)) {
            r->ok = 0;
            break;
        }
    }
    return 0;
}

static int glo_win_append_arg(GloBuf *cmd, const char *arg, int is_prog) {
    if (cmd->len > 0) {
        if (!glo_buf_push_byte(cmd, ' ')) return 0;
    }
    int need_quote = (arg[0] == '\0');
    for (const char *p = arg; *p; p++) {
        if (*p == ' ' || *p == '\t' || *p == '"' || *p == '\n' || *p == '\r') {
            need_quote = 1;
            break;
        }
    }
    if (!need_quote) {
        for (const char *p = arg; *p; p++) {
            char c = (is_prog && *p == '/') ? '\\' : *p;
            if (!glo_buf_push_byte(cmd, (uint8_t)c)) return 0;
        }
        return 1;
    }
    if (!glo_buf_push_byte(cmd, '"')) return 0;
    size_t bs = 0;
    for (const char *p = arg; *p; p++) {
        char c = (is_prog && *p == '/') ? '\\' : *p;
        if (c == '\\') {
            bs++;
        } else if (c == '"') {
            for (size_t k = 0; k < bs * 2 + 1; k++) {
                if (!glo_buf_push_byte(cmd, '\\')) return 0;
            }
            if (!glo_buf_push_byte(cmd, '"')) return 0;
            bs = 0;
        } else {
            for (size_t k = 0; k < bs; k++) {
                if (!glo_buf_push_byte(cmd, '\\')) return 0;
            }
            bs = 0;
            if (!glo_buf_push_byte(cmd, (uint8_t)c)) return 0;
        }
    }
    for (size_t k = 0; k < bs * 2; k++) {
        if (!glo_buf_push_byte(cmd, '\\')) return 0;
    }
    return glo_buf_push_byte(cmd, '"');
}

int32_t glo_abi_run_process(
    const char *program,
    const char *const *argv,
    size_t argc,
    const uint8_t *in_buf,
    size_t in_len,
    int32_t *out_code,
    uint8_t **out_stdout,
    size_t *out_stdout_len,
    uint8_t **out_stderr,
    size_t *out_stderr_len
) {
    if (!program || !out_code || !out_stdout || !out_stdout_len || !out_stderr || !out_stderr_len) {
        errno = EINVAL;
        return -1;
    }
    *out_code = -1;
    *out_stdout = NULL; *out_stdout_len = 0;
    *out_stderr = NULL; *out_stderr_len = 0;

    GloBuf cmd = {NULL, 0, 0};
    if (!glo_win_append_arg(&cmd, program, 1)) { free(cmd.ptr); errno = ENOMEM; return -1; }
    for (size_t i = 0; i < argc; i++) {
        if (!glo_win_append_arg(&cmd, argv[i] ? argv[i] : "", 0)) {
            free(cmd.ptr);
            errno = ENOMEM;
            return -1;
        }
    }
    if (!glo_buf_push_byte(&cmd, 0)) { free(cmd.ptr); errno = ENOMEM; return -1; }

    SECURITY_ATTRIBUTES sa;
    sa.nLength = sizeof(sa);
    sa.lpSecurityDescriptor = NULL;
    sa.bInheritHandle = TRUE;

    HANDLE in_r = NULL, in_w = NULL;
    HANDLE out_r = NULL, out_w = NULL;
    HANDLE err_r = NULL, err_w = NULL;
    if (!CreatePipe(&in_r, &in_w, &sa, 0) ||
        !CreatePipe(&out_r, &out_w, &sa, 0) ||
        !CreatePipe(&err_r, &err_w, &sa, 0)) {
        DWORD e = GetLastError();
        if (in_r) CloseHandle(in_r); if (in_w) CloseHandle(in_w);
        if (out_r) CloseHandle(out_r); if (out_w) CloseHandle(out_w);
        if (err_r) CloseHandle(err_r); if (err_w) CloseHandle(err_w);
        free(cmd.ptr);
        glo_win_set_errno(e);
        return -1;
    }
    SetHandleInformation(in_w, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(out_r, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(err_r, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof(si));
    memset(&pi, 0, sizeof(pi));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = in_r;
    si.hStdOutput = out_w;
    si.hStdError = err_w;

    BOOL started = CreateProcessA(
        NULL,
        (LPSTR)cmd.ptr,
        NULL,
        NULL,
        TRUE,
        0,
        NULL,
        NULL,
        &si,
        &pi
    );
    DWORD start_err = started ? 0 : GetLastError();
    free(cmd.ptr);
    CloseHandle(in_r);
    CloseHandle(out_w);
    CloseHandle(err_w);

    if (!started) {
        CloseHandle(in_w);
        CloseHandle(out_r);
        CloseHandle(err_r);
        glo_win_set_errno(start_err);
        return -1;
    }

    GloWinPipeReader r_out = { out_r, {NULL, 0, 0}, 1 };
    GloWinPipeReader r_err = { err_r, {NULL, 0, 0}, 1 };
    HANDLE t_out = CreateThread(NULL, 0, glo_win_read_pipe_thread, &r_out, 0, NULL);
    HANDLE t_err = CreateThread(NULL, 0, glo_win_read_pipe_thread, &r_err, 0, NULL);

    size_t off = 0;
    while (off < in_len) {
        DWORD chunk = ((in_len - off) > 65536) ? 65536 : (DWORD)(in_len - off);
        DWORD written = 0;
        if (!WriteFile(in_w, in_buf + off, chunk, &written, NULL) || written == 0) break;
        off += (size_t)written;
    }
    CloseHandle(in_w);

    if (t_out) { WaitForSingleObject(t_out, INFINITE); CloseHandle(t_out); }
    else { glo_win_read_pipe_thread(&r_out); }
    if (t_err) { WaitForSingleObject(t_err, INFINITE); CloseHandle(t_err); }
    else { glo_win_read_pipe_thread(&r_err); }

    CloseHandle(out_r);
    CloseHandle(err_r);

    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD exit_code = 0;
    GetExitCodeProcess(pi.hProcess, &exit_code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    *out_code = (int32_t)exit_code;
    *out_stdout = r_out.buf.ptr;
    *out_stdout_len = r_out.buf.len;
    *out_stderr = r_err.buf.ptr;
    *out_stderr_len = r_err.buf.len;
    return 0;
}

typedef struct {
    int32_t pid;
    HANDLE h;
} GloWinChildEntry;

static SRWLOCK glo_win_child_lock = SRWLOCK_INIT;
static GloWinChildEntry *glo_win_children = NULL;
static size_t glo_win_children_len = 0;
static size_t glo_win_children_cap = 0;

static int glo_win_child_register(int32_t pid, HANDLE h) {
    AcquireSRWLockExclusive(&glo_win_child_lock);
    if (glo_win_children_len == glo_win_children_cap) {
        size_t ncap = glo_win_children_cap ? glo_win_children_cap * 2 : 16;
        GloWinChildEntry *np = (GloWinChildEntry *)realloc(glo_win_children, ncap * sizeof(GloWinChildEntry));
        if (!np) {
            ReleaseSRWLockExclusive(&glo_win_child_lock);
            return 0;
        }
        glo_win_children = np;
        glo_win_children_cap = ncap;
    }
    glo_win_children[glo_win_children_len].pid = pid;
    glo_win_children[glo_win_children_len].h = h;
    glo_win_children_len++;
    ReleaseSRWLockExclusive(&glo_win_child_lock);
    return 1;
}

static HANDLE glo_win_child_find(int32_t pid, int remove_entry) {
    AcquireSRWLockExclusive(&glo_win_child_lock);
    HANDLE found = NULL;
    for (size_t i = 0; i < glo_win_children_len; i++) {
        if (glo_win_children[i].pid == pid) {
            found = glo_win_children[i].h;
            if (remove_entry) {
                glo_win_children[i] = glo_win_children[glo_win_children_len - 1];
                glo_win_children_len--;
            }
            break;
        }
    }
    ReleaseSRWLockExclusive(&glo_win_child_lock);
    return found;
}

static int glo_win_child_make_stream(
    int mode,
    int is_input,
    DWORD std_id,
    HANDLE *child_h,
    int *child_owned,
    int *parent_fd
) {
    *child_h = NULL;
    *child_owned = 0;
    *parent_fd = -1;

    SECURITY_ATTRIBUTES sa;
    sa.nLength = sizeof(sa);
    sa.lpSecurityDescriptor = NULL;
    sa.bInheritHandle = TRUE;

    if (mode == 1) {
        HANDLE r = NULL, w = NULL;
        if (!CreatePipe(&r, &w, &sa, 0)) {
            glo_win_set_errno(GetLastError());
            return -1;
        }
        HANDLE ch = is_input ? r : w;
        HANDLE ph = is_input ? w : r;
        SetHandleInformation(ph, HANDLE_FLAG_INHERIT, 0);
        int fd = _open_osfhandle((intptr_t)ph, is_input ? (_O_WRONLY | _O_BINARY) : (_O_RDONLY | _O_BINARY));
        if (fd < 0) {
            CloseHandle(ch);
            CloseHandle(ph);
            errno = EMFILE;
            return -1;
        }
        *child_h = ch;
        *child_owned = 1;
        *parent_fd = fd;
        return 0;
    }
    if (mode == 2) {
        HANDLE nul = CreateFileA(
            "NUL",
            is_input ? GENERIC_READ : GENERIC_WRITE,
            FILE_SHARE_READ | FILE_SHARE_WRITE,
            &sa,
            OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL,
            NULL
        );
        if (nul == INVALID_HANDLE_VALUE) {
            glo_win_set_errno(GetLastError());
            return -1;
        }
        *child_h = nul;
        *child_owned = 1;
        return 0;
    }
    HANDLE h = GetStdHandle(std_id);
    if (h != NULL && h != INVALID_HANDLE_VALUE) {
        *child_h = h;
    }
    return 0;
}

int32_t glo_abi_child_spawn(const char *program, const char *const *argv, size_t argc, int32_t modes, int32_t *out4) {
    if (!program || !out4) { errno = EINVAL; return -1; }

    HANDLE ci = NULL, co = NULL, ce = NULL;
    int ci_own = 0, co_own = 0, ce_own = 0;
    int pi_fd = -1, po_fd = -1, pe_fd = -1;

    if (glo_win_child_make_stream(modes & 3, 1, STD_INPUT_HANDLE, &ci, &ci_own, &pi_fd) < 0 ||
        glo_win_child_make_stream((modes >> 2) & 3, 0, STD_OUTPUT_HANDLE, &co, &co_own, &po_fd) < 0 ||
        glo_win_child_make_stream((modes >> 4) & 3, 0, STD_ERROR_HANDLE, &ce, &ce_own, &pe_fd) < 0) {
        int saved = errno;
        if (ci_own && ci) CloseHandle(ci);
        if (co_own && co) CloseHandle(co);
        if (ce_own && ce) CloseHandle(ce);
        if (pi_fd >= 0) _close(pi_fd);
        if (po_fd >= 0) _close(po_fd);
        if (pe_fd >= 0) _close(pe_fd);
        errno = saved;
        return -1;
    }

    GloBuf cmd = {NULL, 0, 0};
    if (!glo_win_append_arg(&cmd, program, 1)) {
        free(cmd.ptr);
        if (ci_own && ci) CloseHandle(ci);
        if (co_own && co) CloseHandle(co);
        if (ce_own && ce) CloseHandle(ce);
        if (pi_fd >= 0) _close(pi_fd);
        if (po_fd >= 0) _close(po_fd);
        if (pe_fd >= 0) _close(pe_fd);
        errno = ENOMEM;
        return -1;
    }
    for (size_t i = 0; i < argc; i++) {
        if (!glo_win_append_arg(&cmd, argv[i] ? argv[i] : "", 0)) {
            free(cmd.ptr);
            if (ci_own && ci) CloseHandle(ci);
            if (co_own && co) CloseHandle(co);
            if (ce_own && ce) CloseHandle(ce);
            if (pi_fd >= 0) _close(pi_fd);
            if (po_fd >= 0) _close(po_fd);
            if (pe_fd >= 0) _close(pe_fd);
            errno = ENOMEM;
            return -1;
        }
    }
    if (!glo_buf_push_byte(&cmd, 0)) {
        free(cmd.ptr);
        if (ci_own && ci) CloseHandle(ci);
        if (co_own && co) CloseHandle(co);
        if (ce_own && ce) CloseHandle(ce);
        if (pi_fd >= 0) _close(pi_fd);
        if (po_fd >= 0) _close(po_fd);
        if (pe_fd >= 0) _close(pe_fd);
        errno = ENOMEM;
        return -1;
    }

    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof(si));
    memset(&pi, 0, sizeof(pi));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = ci;
    si.hStdOutput = co;
    si.hStdError = ce;

    BOOL started = CreateProcessA(
        NULL,
        (LPSTR)cmd.ptr,
        NULL,
        NULL,
        TRUE,
        0,
        NULL,
        NULL,
        &si,
        &pi
    );
    DWORD start_err = started ? 0 : GetLastError();
    free(cmd.ptr);
    if (ci_own && ci) CloseHandle(ci);
    if (co_own && co) CloseHandle(co);
    if (ce_own && ce) CloseHandle(ce);

    if (!started) {
        if (pi_fd >= 0) _close(pi_fd);
        if (po_fd >= 0) _close(po_fd);
        if (pe_fd >= 0) _close(pe_fd);
        glo_win_set_errno(start_err);
        return -1;
    }

    CloseHandle(pi.hThread);
    int32_t pid = (int32_t)pi.dwProcessId;
    if (!glo_win_child_register(pid, pi.hProcess)) {
        TerminateProcess(pi.hProcess, 1);
        CloseHandle(pi.hProcess);
        if (pi_fd >= 0) _close(pi_fd);
        if (po_fd >= 0) _close(po_fd);
        if (pe_fd >= 0) _close(pe_fd);
        errno = ENOMEM;
        return -1;
    }

    out4[0] = pid;
    out4[1] = (int32_t)pi_fd;
    out4[2] = (int32_t)po_fd;
    out4[3] = (int32_t)pe_fd;
    return 0;
}

int32_t glo_abi_child_wait(int32_t pid, int32_t block, int32_t *out_has, int32_t *out_code) {
    if (!out_has || !out_code) { errno = EINVAL; return -1; }
    HANDLE h = glo_win_child_find(pid, 0);
    if (!h) {
        errno = ECHILD;
        return -1;
    }
    DWORD w = WaitForSingleObject(h, block ? INFINITE : 0);
    if (w == WAIT_TIMEOUT) {
        *out_has = 0;
        *out_code = 0;
        return 0;
    }
    if (w != WAIT_OBJECT_0) {
        glo_win_set_errno(GetLastError());
        return -1;
    }
    DWORD code = 0;
    GetExitCodeProcess(h, &code);
    HANDLE removed = glo_win_child_find(pid, 1);
    if (removed) CloseHandle(removed);
    *out_has = 1;
    *out_code = (int32_t)code;
    return 0;
}

int32_t glo_abi_child_kill(int32_t pid, int32_t sig) {
    HANDLE h = glo_win_child_find(pid, 0);
    if (!h) {
        errno = ESRCH;
        return -1;
    }
    UINT code = (sig == 9) ? 137U : 143U;
    if (!TerminateProcess(h, code)) {
        DWORD e = GetLastError();
        DWORD exit_code = 0;
        if (GetExitCodeProcess(h, &exit_code) && exit_code != STILL_ACTIVE) {
            return 0;
        }
        glo_win_set_errno(e);
        return -1;
    }
    return 0;
}

typedef struct {
    int fd;
    GloBuf buf;
    int ok;
    int saved_errno;
} GloWinFdReader;

static DWORD WINAPI glo_win_read_fd_thread(LPVOID param) {
    GloWinFdReader *r = (GloWinFdReader *)param;
    uint8_t tmp[65536];
    r->ok = 1;
    r->saved_errno = 0;
    if (r->fd < 0) return 0;
    for (;;) {
        int n = _read(r->fd, tmp, (unsigned int)sizeof(tmp));
        if (n > 0) {
            if (!glo_buf_push(&r->buf, tmp, (size_t)n)) {
                r->ok = 0;
                r->saved_errno = ENOMEM;
                break;
            }
        } else if (n == 0) {
            break;
        } else {
            if (errno == EINTR) continue;
            r->ok = 0;
            r->saved_errno = errno;
            break;
        }
    }
    _close(r->fd);
    r->fd = -1;
    return 0;
}

int32_t glo_abi_child_collect(int32_t out_fd, int32_t err_fd, uint8_t **out_a, size_t *out_a_len, uint8_t **out_b, size_t *out_b_len) {
    if (!out_a || !out_a_len || !out_b || !out_b_len) { errno = EINVAL; return -1; }
    *out_a = NULL; *out_a_len = 0;
    *out_b = NULL; *out_b_len = 0;

    GloWinFdReader ra = { out_fd, {NULL, 0, 0}, 1, 0 };
    GloWinFdReader rb = { err_fd, {NULL, 0, 0}, 1, 0 };
    HANDLE tb = NULL;
    if (err_fd >= 0) {
        tb = CreateThread(NULL, 0, glo_win_read_fd_thread, &rb, 0, NULL);
    }
    if (out_fd >= 0) {
        glo_win_read_fd_thread(&ra);
    }
    if (tb) {
        WaitForSingleObject(tb, INFINITE);
        CloseHandle(tb);
    } else if (err_fd >= 0) {
        glo_win_read_fd_thread(&rb);
    }

    if (!ra.ok || !rb.ok) {
        free(ra.buf.ptr);
        free(rb.buf.ptr);
        errno = !ra.ok ? ra.saved_errno : rb.saved_errno;
        return -1;
    }
    *out_a = ra.buf.ptr;
    *out_a_len = ra.buf.len;
    *out_b = rb.buf.ptr;
    *out_b_len = rb.buf.len;
    return 0;
}

#else

static int glo_posix_pipe_cloexec(int fds[2]) {
#if defined(__linux__)
    return pipe2(fds, O_CLOEXEC);
#else
    if (pipe(fds) < 0) return -1;
    (void)fcntl(fds[0], F_SETFD, FD_CLOEXEC);
    (void)fcntl(fds[1], F_SETFD, FD_CLOEXEC);
    return 0;
#endif
}

int32_t glo_abi_run_process(
    const char *program,
    const char *const *argv,
    size_t argc,
    const uint8_t *in_buf,
    size_t in_len,
    int32_t *out_code,
    uint8_t **out_stdout,
    size_t *out_stdout_len,
    uint8_t **out_stderr,
    size_t *out_stderr_len
) {
    if (!program || !out_code || !out_stdout || !out_stdout_len || !out_stderr || !out_stderr_len) {
        errno = EINVAL;
        return -1;
    }
    *out_code = -1;
    *out_stdout = NULL; *out_stdout_len = 0;
    *out_stderr = NULL; *out_stderr_len = 0;

    char **c_argv = (char **)malloc((argc + 2) * sizeof(char *));
    if (!c_argv) { errno = ENOMEM; return -1; }
    c_argv[0] = (char *)program;
    for (size_t i = 0; i < argc; i++) c_argv[i + 1] = (char *)(argv[i] ? argv[i] : "");
    c_argv[argc + 1] = NULL;

    int in_p[2] = {-1, -1}, out_p[2] = {-1, -1}, err_p[2] = {-1, -1};
    if (glo_posix_pipe_cloexec(in_p) < 0 ||
        glo_posix_pipe_cloexec(out_p) < 0 ||
        glo_posix_pipe_cloexec(err_p) < 0) {
        int saved = errno;
        if (in_p[0] >= 0) close(in_p[0]); if (in_p[1] >= 0) close(in_p[1]);
        if (out_p[0] >= 0) close(out_p[0]); if (out_p[1] >= 0) close(out_p[1]);
        if (err_p[0] >= 0) close(err_p[0]); if (err_p[1] >= 0) close(err_p[1]);
        free(c_argv);
        errno = saved;
        return -1;
    }

    (void)signal(SIGPIPE, SIG_IGN);
    pid_t pid = fork();
    if (pid == 0) {
        (void)dup2(in_p[0], 0);
        (void)dup2(out_p[1], 1);
        (void)dup2(err_p[1], 2);
        close(in_p[0]); close(in_p[1]);
        close(out_p[0]); close(out_p[1]);
        close(err_p[0]); close(err_p[1]);
        (void)signal(SIGPIPE, SIG_DFL);
        execvp(program, c_argv);
        _exit(127);
    }
    int fork_err = errno;
    free(c_argv);
    close(in_p[0]);
    close(out_p[1]);
    close(err_p[1]);
    if (pid < 0) {
        close(in_p[1]);
        close(out_p[0]);
        close(err_p[0]);
        errno = fork_err;
        return -1;
    }

    /* Non-blocking stdin write + stdout/stderr poll loop (deadlock-free on all POSIX). */
    if (in_len == 0) {
        close(in_p[1]);
        in_p[1] = -1;
    } else {
        int fl = fcntl(in_p[1], F_GETFL, 0);
        if (fl >= 0) (void)fcntl(in_p[1], F_SETFL, fl | O_NONBLOCK);
    }
    int fl_out = fcntl(out_p[0], F_GETFL, 0);
    if (fl_out >= 0) (void)fcntl(out_p[0], F_SETFL, fl_out | O_NONBLOCK);
    int fl_err = fcntl(err_p[0], F_GETFL, 0);
    if (fl_err >= 0) (void)fcntl(err_p[0], F_SETFL, fl_err | O_NONBLOCK);

    GloBuf b_out = {NULL, 0, 0};
    GloBuf b_err = {NULL, 0, 0};
    size_t in_off = 0;
    int io_ok = 1;
    uint8_t tmp[65536];

    while (in_p[1] >= 0 || out_p[0] >= 0 || err_p[0] >= 0) {
        struct pollfd pfds[3];
        pfds[0].fd = in_p[1];  pfds[0].events = POLLOUT; pfds[0].revents = 0;
        pfds[1].fd = out_p[0]; pfds[1].events = POLLIN;  pfds[1].revents = 0;
        pfds[2].fd = err_p[0]; pfds[2].events = POLLIN;  pfds[2].revents = 0;
        int pr = poll(pfds, 3, -1);
        if (pr < 0) {
            if (errno == EINTR) continue;
            io_ok = 0;
            break;
        }
        if (in_p[1] >= 0 && (pfds[0].revents & (POLLOUT | POLLERR | POLLHUP))) {
            ssize_t w = write(in_p[1], in_buf + in_off, in_len - in_off);
            if (w > 0) {
                in_off += (size_t)w;
                if (in_off >= in_len) { close(in_p[1]); in_p[1] = -1; }
            } else if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
                /* retry */
            } else {
                close(in_p[1]);
                in_p[1] = -1;
            }
        }
        if (out_p[0] >= 0 && (pfds[1].revents & (POLLIN | POLLHUP | POLLERR))) {
            ssize_t n = read(out_p[0], tmp, sizeof(tmp));
            if (n > 0) {
                if (!glo_buf_push(&b_out, tmp, (size_t)n)) { io_ok = 0; break; }
            } else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
                /* retry */
            } else {
                close(out_p[0]);
                out_p[0] = -1;
            }
        }
        if (err_p[0] >= 0 && (pfds[2].revents & (POLLIN | POLLHUP | POLLERR))) {
            ssize_t n = read(err_p[0], tmp, sizeof(tmp));
            if (n > 0) {
                if (!glo_buf_push(&b_err, tmp, (size_t)n)) { io_ok = 0; break; }
            } else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
                /* retry */
            } else {
                close(err_p[0]);
                err_p[0] = -1;
            }
        }
    }

    if (in_p[1] >= 0) close(in_p[1]);
    if (out_p[0] >= 0) close(out_p[0]);
    if (err_p[0] >= 0) close(err_p[0]);

    int status = 0;
    pid_t w;
    do {
        w = waitpid(pid, &status, 0);
    } while (w < 0 && errno == EINTR);
    if (w < 0 || !io_ok) {
        int saved = errno;
        free(b_out.ptr);
        free(b_err.ptr);
        errno = saved;
        return -1;
    }

    int code = WIFEXITED(status) ? WEXITSTATUS(status) : (WIFSIGNALED(status) ? 128 + WTERMSIG(status) : 1);
    *out_code = (int32_t)code;
    *out_stdout = b_out.ptr;
    *out_stdout_len = b_out.len;
    *out_stderr = b_err.ptr;
    *out_stderr_len = b_err.len;
    return 0;
}

static int glo_child_make_stream(int mode, int is_input, int *child_fd, int *parent_fd) {
    *child_fd = -1;
    *parent_fd = -1;
    if (mode == 1) {
        int p[2];
        if (glo_posix_pipe_cloexec(p) < 0) return -1;
        if (is_input) { *child_fd = p[0]; *parent_fd = p[1]; }
        else { *child_fd = p[1]; *parent_fd = p[0]; }
        return 0;
    }
    if (mode == 2) {
        int fd = open("/dev/null", O_RDWR | O_CLOEXEC);
        if (fd < 0) return -1;
        *child_fd = fd;
        return 0;
    }
    return 0;
}

static void glo_child_dup(int fd, int target) {
    if (fd >= 0) {
        if (fd == target) (void)fcntl(fd, F_SETFD, 0);
        else (void)dup2(fd, target);
    }
}

int32_t glo_abi_child_spawn(const char *program, const char *const *argv, size_t argc, int32_t modes, int32_t *out4) {
    int ci = -1, pi_fd = -1, co = -1, po_fd = -1, ce = -1, pe_fd = -1;
    int errp[2] = {-1, -1};
    if (glo_child_make_stream(modes & 3, 1, &ci, &pi_fd) < 0 ||
        glo_child_make_stream((modes >> 2) & 3, 0, &co, &po_fd) < 0 ||
        glo_child_make_stream((modes >> 4) & 3, 0, &ce, &pe_fd) < 0 ||
        glo_posix_pipe_cloexec(errp) < 0) {
        int saved = errno;
        if (ci >= 0) close(ci); if (pi_fd >= 0) close(pi_fd);
        if (co >= 0) close(co); if (po_fd >= 0) close(po_fd);
        if (ce >= 0) close(ce); if (pe_fd >= 0) close(pe_fd);
        if (errp[0] >= 0) close(errp[0]); if (errp[1] >= 0) close(errp[1]);
        errno = saved;
        return -1;
    }

    char **c_argv = (char **)malloc((argc + 2) * sizeof(char *));
    if (!c_argv) {
        if (ci >= 0) close(ci); if (pi_fd >= 0) close(pi_fd);
        if (co >= 0) close(co); if (po_fd >= 0) close(po_fd);
        if (ce >= 0) close(ce); if (pe_fd >= 0) close(pe_fd);
        close(errp[0]); close(errp[1]);
        errno = ENOMEM;
        return -1;
    }
    c_argv[0] = (char *)program;
    for (size_t i = 0; i < argc; i++) c_argv[i + 1] = (char *)(argv[i] ? argv[i] : "");
    c_argv[argc + 1] = NULL;

    (void)signal(SIGPIPE, SIG_IGN);
    pid_t pid = fork();
    if (pid == 0) {
        glo_child_dup(ci, 0);
        glo_child_dup(co, 1);
        glo_child_dup(ce, 2);
        (void)signal(SIGPIPE, SIG_DFL);
        execvp(program, c_argv);
        int e = errno;
        (void)write(errp[1], &e, sizeof(e));
        _exit(127);
    }
    int fork_err = errno;
    free(c_argv);
    if (ci >= 0) close(ci);
    if (co >= 0) close(co);
    if (ce >= 0) close(ce);
    close(errp[1]);

    if (pid < 0) {
        close(errp[0]);
        if (pi_fd >= 0) close(pi_fd);
        if (po_fd >= 0) close(po_fd);
        if (pe_fd >= 0) close(pe_fd);
        errno = fork_err;
        return -1;
    }

    int child_err = 0;
    size_t got = 0;
    while (got < sizeof(child_err)) {
        ssize_t n = read(errp[0], ((uint8_t *)&child_err) + got, sizeof(child_err) - got);
        if (n > 0) got += (size_t)n;
        else if (n < 0 && errno == EINTR) continue;
        else break;
    }
    close(errp[0]);

    if (got == sizeof(child_err)) {
        int st = 0;
        while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
        if (pi_fd >= 0) close(pi_fd);
        if (po_fd >= 0) close(po_fd);
        if (pe_fd >= 0) close(pe_fd);
        errno = child_err;
        return -1;
    }

    out4[0] = (int32_t)pid;
    out4[1] = (int32_t)pi_fd;
    out4[2] = (int32_t)po_fd;
    out4[3] = (int32_t)pe_fd;
    return 0;
}

int32_t glo_abi_child_wait(int32_t pid, int32_t block, int32_t *out_has, int32_t *out_code) {
    int status = 0;
    pid_t w;
    do {
        w = waitpid((pid_t)pid, &status, block ? 0 : WNOHANG);
    } while (w < 0 && errno == EINTR);
    if (w < 0) return -1;
    if (w == 0) {
        *out_has = 0;
        *out_code = 0;
        return 0;
    }
    *out_has = 1;
    *out_code = WIFEXITED(status) ? WEXITSTATUS(status) : (WIFSIGNALED(status) ? 128 + WTERMSIG(status) : 1);
    return 0;
}

int32_t glo_abi_child_kill(int32_t pid, int32_t sig) {
    int s = (sig == 9) ? SIGKILL : SIGTERM;
    return (int32_t)kill((pid_t)pid, s);
}

int32_t glo_abi_child_collect(int32_t out_fd, int32_t err_fd, uint8_t **out_a, size_t *out_a_len, uint8_t **out_b, size_t *out_b_len) {
    *out_a = NULL; *out_a_len = 0;
    *out_b = NULL; *out_b_len = 0;
    struct pollfd pfds[2];
    pfds[0].fd = out_fd; pfds[0].events = POLLIN; pfds[0].revents = 0;
    pfds[1].fd = err_fd; pfds[1].events = POLLIN; pfds[1].revents = 0;
    GloBuf a = {NULL, 0, 0};
    GloBuf b = {NULL, 0, 0};
    uint8_t tmp[65536];
    int failed = 0;
    int saved = 0;

    while (!failed && (pfds[0].fd >= 0 || pfds[1].fd >= 0)) {
        int r = poll(pfds, 2, -1);
        if (r < 0) {
            if (errno == EINTR) continue;
            failed = 1; saved = errno; break;
        }
        for (int j = 0; j < 2; j++) {
            if (pfds[j].fd >= 0 && pfds[j].revents != 0) {
                ssize_t k = read(pfds[j].fd, tmp, sizeof(tmp));
                if (k > 0) {
                    if (!glo_buf_push(j == 0 ? &a : &b, tmp, (size_t)k)) {
                        failed = 1; saved = ENOMEM; break;
                    }
                } else if (k < 0 && errno == EINTR) {
                    continue;
                } else {
                    if (k < 0) { failed = 1; saved = errno; }
                    close(pfds[j].fd);
                    pfds[j].fd = -1;
                }
            }
        }
    }
    if (pfds[0].fd >= 0) close(pfds[0].fd);
    if (pfds[1].fd >= 0) close(pfds[1].fd);
    if (failed) {
        free(a.ptr);
        free(b.ptr);
        errno = saved;
        return -1;
    }
    *out_a = a.ptr; *out_a_len = a.len;
    *out_b = b.ptr; *out_b_len = b.len;
    return 0;
}
#endif

/* ============================================================================
 * Buffered `std::host::read_line` carry-over buffer (thread-safe)
 * ============================================================================ */

#if defined(_WIN32)
static SRWLOCK glo_stdin_lock = SRWLOCK_INIT;
#define GLO_STDIN_LOCK() AcquireSRWLockExclusive(&glo_stdin_lock)
#define GLO_STDIN_UNLOCK() ReleaseSRWLockExclusive(&glo_stdin_lock)
#else
static pthread_mutex_t glo_stdin_lock = PTHREAD_MUTEX_INITIALIZER;
#define GLO_STDIN_LOCK() pthread_mutex_lock(&glo_stdin_lock)
#define GLO_STDIN_UNLOCK() pthread_mutex_unlock(&glo_stdin_lock)
#endif

static uint8_t *glo_stdin_carry = NULL;
static size_t glo_stdin_carry_len = 0;

size_t glo_abi_stdin_buf_take(uint8_t *dst, size_t cap) {
    GLO_STDIN_LOCK();
    size_t n = glo_stdin_carry_len;
    if (n > cap) n = cap;
    if (n > 0 && dst && glo_stdin_carry) {
        memcpy(dst, glo_stdin_carry, n);
        size_t rem = glo_stdin_carry_len - n;
        if (rem > 0) {
            memmove(glo_stdin_carry, glo_stdin_carry + n, rem);
            glo_stdin_carry_len = rem;
        } else {
            free(glo_stdin_carry);
            glo_stdin_carry = NULL;
            glo_stdin_carry_len = 0;
        }
    }
    GLO_STDIN_UNLOCK();
    return n;
}

void glo_abi_stdin_buf_put(const uint8_t *src, size_t len) {
    if (!src || len == 0) return;
    GLO_STDIN_LOCK();
    uint8_t *nb = (uint8_t *)malloc(len + glo_stdin_carry_len);
    if (nb) {
        memcpy(nb, src, len);
        if (glo_stdin_carry_len > 0 && glo_stdin_carry) {
            memcpy(nb + len, glo_stdin_carry, glo_stdin_carry_len);
        }
        free(glo_stdin_carry);
        glo_stdin_carry = nb;
        glo_stdin_carry_len += len;
    }
    GLO_STDIN_UNLOCK();
}

/* ============================================================================
 * Reactor ABI shims (`epoll`, `eventfd`, `timerfd`, `O_NONBLOCK`)
 * Uses exact target-native struct layouts (`struct epoll_event` is 12B packed
 * on x86-64 Linux, 16B aligned on aarch64 Linux!) and provides a native
 * Win32 (`WSAPoll` + loopback wake socket + QPC timer) implementation on Windows.
 * ============================================================================ */

#if defined(_WIN32)
static int glo_net_ensure_init(void);
static int32_t glo_wsa_to_errno(int wsa);

#define GLO_WIN_RFD_BASE      0x40000000
#define GLO_WIN_RFD_MAX       65536

#define GLO_WIN_RFD_NONE      0u
#define GLO_WIN_RFD_EPOLL     1u
#define GLO_WIN_RFD_EVENTFD   2u
#define GLO_WIN_RFD_TIMERFD   3u

#define GLO_EPOLLIN           1u
#define GLO_EPOLLOUT          4u
#define GLO_EPOLLERR          8u
#define GLO_EPOLLHUP          16u
#define GLO_EPOLL_CTL_ADD     1
#define GLO_EPOLL_CTL_DEL     2
#define GLO_EPOLL_CTL_MOD     3

typedef struct {
    uint8_t kind;
    volatile LONG refcnt;
} GloWinRfdHdr;

typedef struct {
    int32_t fd;
    uint32_t events;
    uint64_t token;
} GloWinEpollEntry;

typedef struct {
    GloWinRfdHdr hdr;
    SRWLOCK lock;
    SRWLOCK wake_lock;
    SOCKET wake_r;
    SOCKET wake_w;
    int32_t wake_pending;
    int32_t closed;
    GloWinEpollEntry *entries;
    size_t len;
    size_t cap;
} GloWinEpoll;

typedef struct {
    GloWinRfdHdr hdr;
    SRWLOCK lock;
    CONDITION_VARIABLE cv;
    uint64_t counter;
    int32_t nonblocking;
    int32_t closed;
    int32_t *watchers;
    size_t watch_len;
    size_t watch_cap;
} GloWinEventFd;

typedef struct {
    GloWinRfdHdr hdr;
    SRWLOCK lock;
    int32_t armed;
    int32_t closed;
    int64_t deadline_ns;
    int32_t *watchers;
    size_t watch_len;
    size_t watch_cap;
} GloWinTimerFd;

typedef struct {
    GloWinRfdHdr *obj;
    uint8_t closing;
} GloWinRfdSlot;

static SRWLOCK glo_win_rfd_lock = SRWLOCK_INIT;
static GloWinRfdSlot *glo_win_rfd_tab = NULL;
static size_t glo_win_rfd_cap = 0;

static int glo_win_rfd_is_synthetic(int32_t fd) {
    return (fd >= GLO_WIN_RFD_BASE) && ((fd - GLO_WIN_RFD_BASE) < GLO_WIN_RFD_MAX);
}

static int glo_win_sockaddr_in_eq(const struct sockaddr_in *a, const struct sockaddr_in *b) {
    return a->sin_family == AF_INET &&
           b->sin_family == AF_INET &&
           a->sin_addr.s_addr == b->sin_addr.s_addr &&
           a->sin_port == b->sin_port;
}

static int glo_win_socketpair(SOCKET *out_r, SOCKET *out_w) {
    if (glo_net_ensure_init() < 0) return -1;
    SOCKET listener = WSASocketA(AF_INET, SOCK_STREAM, IPPROTO_TCP, NULL, 0, WSA_FLAG_NO_HANDLE_INHERIT);
    if (listener == INVALID_SOCKET) return -1;

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;

    if (bind(listener, (struct sockaddr *)&addr, (int)sizeof(addr)) != 0 ||
        listen(listener, 1) != 0) {
        closesocket(listener);
        return -1;
    }

    int alen = (int)sizeof(addr);
    if (getsockname(listener, (struct sockaddr *)&addr, &alen) != 0) {
        closesocket(listener);
        return -1;
    }

    SOCKET w = WSASocketA(AF_INET, SOCK_STREAM, IPPROTO_TCP, NULL, 0, WSA_FLAG_NO_HANDLE_INHERIT);
    if (w == INVALID_SOCKET) {
        closesocket(listener);
        return -1;
    }

    if (connect(w, (struct sockaddr *)&addr, (int)sizeof(addr)) != 0) {
        closesocket(w);
        closesocket(listener);
        return -1;
    }

    SOCKET r = accept(listener, NULL, NULL);
    closesocket(listener);
    if (r == INVALID_SOCKET) {
        closesocket(w);
        return -1;
    }
    (void)SetHandleInformation((HANDLE)r, HANDLE_FLAG_INHERIT, 0);

    /* Verify both endpoints match to prevent local connection hijacking. */
    struct sockaddr_in w_local, w_peer, r_local, r_peer;
    int wl_len = (int)sizeof(w_local), wp_len = (int)sizeof(w_peer);
    int rl_len = (int)sizeof(r_local), rp_len = (int)sizeof(r_peer);
    if (getsockname(w, (struct sockaddr *)&w_local, &wl_len) != 0 ||
        getpeername(w, (struct sockaddr *)&w_peer, &wp_len) != 0 ||
        getsockname(r, (struct sockaddr *)&r_local, &rl_len) != 0 ||
        getpeername(r, (struct sockaddr *)&r_peer, &rp_len) != 0 ||
        !glo_win_sockaddr_in_eq(&w_local, &r_peer) ||
        !glo_win_sockaddr_in_eq(&r_local, &w_peer)) {
        closesocket(r);
        closesocket(w);
        return -1;
    }

    int one = 1;
    (void)setsockopt(r, IPPROTO_TCP, TCP_NODELAY, (const char *)&one, (int)sizeof(one));
    (void)setsockopt(w, IPPROTO_TCP, TCP_NODELAY, (const char *)&one, (int)sizeof(one));
    u_long nb = 1UL;
    (void)ioctlsocket(r, FIONBIO, &nb);
    (void)ioctlsocket(w, FIONBIO, &nb);

    *out_r = r;
    *out_w = w;
    return 0;
}

static void glo_win_rfd_release(GloWinRfdHdr *hdr) {
    if (!hdr) return;
    if (InterlockedDecrement(&hdr->refcnt) != 0) return;
    if (hdr->kind == GLO_WIN_RFD_EPOLL) {
        GloWinEpoll *ep = (GloWinEpoll *)hdr;
        if (ep->wake_r != INVALID_SOCKET) closesocket(ep->wake_r);
        if (ep->wake_w != INVALID_SOCKET) closesocket(ep->wake_w);
        free(ep->entries);
        free(ep);
    } else if (hdr->kind == GLO_WIN_RFD_EVENTFD) {
        GloWinEventFd *efd = (GloWinEventFd *)hdr;
        free(efd->watchers);
        free(efd);
    } else if (hdr->kind == GLO_WIN_RFD_TIMERFD) {
        GloWinTimerFd *tfd = (GloWinTimerFd *)hdr;
        free(tfd->watchers);
        free(tfd);
    } else {
        free(hdr);
    }
}

static int32_t glo_win_rfd_alloc(GloWinRfdHdr *hdr) {
    AcquireSRWLockExclusive(&glo_win_rfd_lock);
    for (size_t i = 0; i < glo_win_rfd_cap; i++) {
        if (glo_win_rfd_tab[i].obj == NULL && !glo_win_rfd_tab[i].closing) {
            glo_win_rfd_tab[i].obj = hdr;
            ReleaseSRWLockExclusive(&glo_win_rfd_lock);
            return GLO_WIN_RFD_BASE + (int32_t)i;
        }
    }
    size_t ncap = (glo_win_rfd_cap == 0) ? 64 : glo_win_rfd_cap * 2;
    if (ncap > (size_t)GLO_WIN_RFD_MAX) {
        ReleaseSRWLockExclusive(&glo_win_rfd_lock);
        errno = EMFILE;
        return -1;
    }
    GloWinRfdSlot *ntab = (GloWinRfdSlot *)realloc(glo_win_rfd_tab, ncap * sizeof(GloWinRfdSlot));
    if (!ntab) {
        ReleaseSRWLockExclusive(&glo_win_rfd_lock);
        errno = ENOMEM;
        return -1;
    }
    memset(ntab + glo_win_rfd_cap, 0, (ncap - glo_win_rfd_cap) * sizeof(GloWinRfdSlot));
    size_t idx = glo_win_rfd_cap;
    glo_win_rfd_tab = ntab;
    glo_win_rfd_cap = ncap;
    glo_win_rfd_tab[idx].obj = hdr;
    ReleaseSRWLockExclusive(&glo_win_rfd_lock);
    return GLO_WIN_RFD_BASE + (int32_t)idx;
}

static GloWinRfdHdr *glo_win_rfd_acquire(int32_t fd, uint8_t expected_kind) {
    if (!glo_win_rfd_is_synthetic(fd)) return NULL;
    size_t idx = (size_t)(fd - GLO_WIN_RFD_BASE);
    AcquireSRWLockShared(&glo_win_rfd_lock);
    GloWinRfdHdr *hdr = (idx < glo_win_rfd_cap && !glo_win_rfd_tab[idx].closing)
        ? glo_win_rfd_tab[idx].obj : NULL;
    if (hdr && (expected_kind == GLO_WIN_RFD_NONE || hdr->kind == expected_kind)) {
        InterlockedIncrement(&hdr->refcnt);
    } else {
        hdr = NULL;
    }
    ReleaseSRWLockShared(&glo_win_rfd_lock);
    return hdr;
}

static void glo_win_epoll_signal(GloWinEpoll *ep) {
    if (!ep) return;
    AcquireSRWLockExclusive(&ep->wake_lock);
    if (!ep->wake_pending) {
        char b = 1;
        int n = send(ep->wake_w, &b, 1, 0);
        if (n == 1 || (n < 0 && WSAGetLastError() == WSAEWOULDBLOCK)) {
            ep->wake_pending = 1;
        }
    }
    ReleaseSRWLockExclusive(&ep->wake_lock);
}

static void glo_win_epoll_drain_wake(GloWinEpoll *ep) {
    if (!ep) return;
    AcquireSRWLockExclusive(&ep->wake_lock);
    char buf[64];
    while (recv(ep->wake_r, buf, (int)sizeof(buf), 0) > 0) {}
    ep->wake_pending = 0;
    ReleaseSRWLockExclusive(&ep->wake_lock);
}

static int glo_win_watcher_add(int32_t **arr, size_t *len, size_t *cap, int32_t epfd) {
    for (size_t i = 0; i < *len; i++) {
        if ((*arr)[i] == epfd) return 0;
    }
    if (*len >= *cap) {
        size_t ncap = (*cap == 0) ? 4 : (*cap * 2);
        int32_t *na = (int32_t *)realloc(*arr, ncap * sizeof(int32_t));
        if (!na) return -1;
        *arr = na;
        *cap = ncap;
    }
    (*arr)[(*len)++] = epfd;
    return 0;
}

static void glo_win_watcher_del(int32_t *arr, size_t *len, int32_t epfd) {
    for (size_t i = 0; i < *len; i++) {
        if (arr[i] == epfd) {
            arr[i] = arr[*len - 1];
            (*len)--;
            return;
        }
    }
}

static void glo_win_signal_epfds(const int32_t *epfds, size_t count) {
    for (size_t i = 0; i < count; i++) {
        GloWinEpoll *ep = (GloWinEpoll *)glo_win_rfd_acquire(epfds[i], GLO_WIN_RFD_EPOLL);
        if (ep) {
            glo_win_epoll_signal(ep);
            glo_win_rfd_release(&ep->hdr);
        }
    }
}

static void glo_win_detach_from_child(int32_t epfd, int32_t child_fd) {
    GloWinRfdHdr *ch = glo_win_rfd_acquire(child_fd, GLO_WIN_RFD_NONE);
    if (!ch) return;
    if (ch->kind == GLO_WIN_RFD_EVENTFD) {
        GloWinEventFd *efd = (GloWinEventFd *)ch;
        AcquireSRWLockExclusive(&efd->lock);
        glo_win_watcher_del(efd->watchers, &efd->watch_len, epfd);
        ReleaseSRWLockExclusive(&efd->lock);
    } else if (ch->kind == GLO_WIN_RFD_TIMERFD) {
        GloWinTimerFd *tfd = (GloWinTimerFd *)ch;
        AcquireSRWLockExclusive(&tfd->lock);
        glo_win_watcher_del(tfd->watchers, &tfd->watch_len, epfd);
        ReleaseSRWLockExclusive(&tfd->lock);
    }
    glo_win_rfd_release(ch);
}

static void glo_win_detach_from_epfds(int32_t child_fd, const int32_t *epfds, size_t count) {
    for (size_t i = 0; i < count; i++) {
        GloWinEpoll *ep = (GloWinEpoll *)glo_win_rfd_acquire(epfds[i], GLO_WIN_RFD_EPOLL);
        if (!ep) continue;
        AcquireSRWLockExclusive(&ep->lock);
        for (size_t j = 0; j < ep->len; j++) {
            if (ep->entries[j].fd == child_fd) {
                ep->entries[j] = ep->entries[ep->len - 1];
                ep->len--;
                break;
            }
        }
        ReleaseSRWLockExclusive(&ep->lock);
        glo_win_rfd_release(&ep->hdr);
    }
}

static int32_t glo_win_rfd_close(int32_t fd) {
    if (!glo_win_rfd_is_synthetic(fd)) {
        errno = EBADF;
        return -1;
    }
    size_t idx = (size_t)(fd - GLO_WIN_RFD_BASE);
    AcquireSRWLockExclusive(&glo_win_rfd_lock);
    GloWinRfdHdr *hdr = NULL;
    if (idx < glo_win_rfd_cap && glo_win_rfd_tab[idx].obj != NULL && !glo_win_rfd_tab[idx].closing) {
        hdr = glo_win_rfd_tab[idx].obj;
        glo_win_rfd_tab[idx].closing = 1;
    }
    ReleaseSRWLockExclusive(&glo_win_rfd_lock);
    if (!hdr) {
        errno = EBADF;
        return -1;
    }
    if (hdr->kind == GLO_WIN_RFD_EVENTFD) {
        GloWinEventFd *efd = (GloWinEventFd *)hdr;
        int32_t stack_w[16];
        int32_t *wcopy = stack_w;
        size_t wlen = 0;
        AcquireSRWLockExclusive(&efd->lock);
        efd->closed = 1;
        WakeAllConditionVariable(&efd->cv);
        wlen = efd->watch_len;
        if (wlen > 16) {
            wcopy = (int32_t *)malloc(wlen * sizeof(int32_t));
        }
        if (wcopy && wlen > 0) {
            memcpy(wcopy, efd->watchers, wlen * sizeof(int32_t));
        } else {
            wlen = 0;
        }
        efd->watch_len = 0;
        ReleaseSRWLockExclusive(&efd->lock);
        glo_win_detach_from_epfds(fd, wcopy, wlen);
        if (wcopy && wcopy != stack_w) free(wcopy);
    } else if (hdr->kind == GLO_WIN_RFD_TIMERFD) {
        GloWinTimerFd *tfd = (GloWinTimerFd *)hdr;
        int32_t stack_w[16];
        int32_t *wcopy = stack_w;
        size_t wlen = 0;
        AcquireSRWLockExclusive(&tfd->lock);
        tfd->closed = 1;
        tfd->armed = 0;
        wlen = tfd->watch_len;
        if (wlen > 16) {
            wcopy = (int32_t *)malloc(wlen * sizeof(int32_t));
        }
        if (wcopy && wlen > 0) {
            memcpy(wcopy, tfd->watchers, wlen * sizeof(int32_t));
        } else {
            wlen = 0;
        }
        tfd->watch_len = 0;
        ReleaseSRWLockExclusive(&tfd->lock);
        glo_win_detach_from_epfds(fd, wcopy, wlen);
        if (wcopy && wcopy != stack_w) free(wcopy);
    } else if (hdr->kind == GLO_WIN_RFD_EPOLL) {
        GloWinEpoll *ep = (GloWinEpoll *)hdr;
        int32_t stack_children[32];
        int32_t *children = stack_children;
        size_t n_ch = 0;
        AcquireSRWLockExclusive(&ep->lock);
        ep->closed = 1;
        if (ep->len > 32) {
            children = (int32_t *)malloc(ep->len * sizeof(int32_t));
        }
        if (children) {
            for (size_t i = 0; i < ep->len; i++) {
                if (glo_win_rfd_is_synthetic(ep->entries[i].fd)) {
                    children[n_ch++] = ep->entries[i].fd;
                }
            }
        }
        ep->len = 0;
        ReleaseSRWLockExclusive(&ep->lock);
        for (size_t i = 0; i < n_ch; i++) {
            glo_win_detach_from_child(fd, children[i]);
        }
        if (children && children != stack_children) free(children);
        glo_win_epoll_signal(ep);
    }
    AcquireSRWLockExclusive(&glo_win_rfd_lock);
    glo_win_rfd_tab[idx].obj = NULL;
    glo_win_rfd_tab[idx].closing = 0;
    ReleaseSRWLockExclusive(&glo_win_rfd_lock);
    glo_win_rfd_release(hdr);
    return 0;
}

static int32_t glo_win_rfd_set_nonblocking(int32_t fd, int32_t on) {
    GloWinRfdHdr *hdr = glo_win_rfd_acquire(fd, GLO_WIN_RFD_NONE);
    if (!hdr) {
        errno = EBADF;
        return -1;
    }
    if (hdr->kind == GLO_WIN_RFD_EVENTFD) {
        GloWinEventFd *efd = (GloWinEventFd *)hdr;
        AcquireSRWLockExclusive(&efd->lock);
        efd->nonblocking = on ? 1 : 0;
        ReleaseSRWLockExclusive(&efd->lock);
    }
    glo_win_rfd_release(hdr);
    return 0;
}

static intptr_t glo_win_rfd_read(int32_t fd, void *buf, size_t n) {
    if (!buf || n < 8) {
        errno = EINVAL;
        return -1;
    }
    GloWinRfdHdr *hdr = glo_win_rfd_acquire(fd, GLO_WIN_RFD_NONE);
    if (!hdr) {
        errno = EBADF;
        return -1;
    }
    if (hdr->kind == GLO_WIN_RFD_EVENTFD) {
        GloWinEventFd *efd = (GloWinEventFd *)hdr;
        AcquireSRWLockExclusive(&efd->lock);
        while (efd->counter == 0) {
            if (efd->closed) {
                ReleaseSRWLockExclusive(&efd->lock);
                glo_win_rfd_release(hdr);
                errno = EBADF;
                return -1;
            }
            if (efd->nonblocking) {
                ReleaseSRWLockExclusive(&efd->lock);
                glo_win_rfd_release(hdr);
                errno = 11; /* EAGAIN */
                return -1;
            }
            SleepConditionVariableSRW(&efd->cv, &efd->lock, INFINITE, 0);
        }
        uint64_t val = efd->counter;
        efd->counter = 0;
        ReleaseSRWLockExclusive(&efd->lock);
        glo_win_rfd_release(hdr);
        memcpy(buf, &val, 8);
        return 8;
    } else if (hdr->kind == GLO_WIN_RFD_TIMERFD) {
        GloWinTimerFd *tfd = (GloWinTimerFd *)hdr;
        int64_t now_ns = glo_abi_clock_ns(1);
        AcquireSRWLockExclusive(&tfd->lock);
        if (tfd->closed) {
            ReleaseSRWLockExclusive(&tfd->lock);
            glo_win_rfd_release(hdr);
            errno = EBADF;
            return -1;
        }
        if (!tfd->armed || now_ns < tfd->deadline_ns) {
            ReleaseSRWLockExclusive(&tfd->lock);
            glo_win_rfd_release(hdr);
            errno = 11; /* EAGAIN */
            return -1;
        }
        tfd->armed = 0;
        ReleaseSRWLockExclusive(&tfd->lock);
        glo_win_rfd_release(hdr);
        uint64_t exp = 1;
        memcpy(buf, &exp, 8);
        return 8;
    }
    glo_win_rfd_release(hdr);
    errno = EINVAL;
    return -1;
}

static intptr_t glo_win_rfd_write(int32_t fd, const void *buf, size_t n) {
    if (!buf || n < 8) {
        errno = EINVAL;
        return -1;
    }
    GloWinRfdHdr *hdr = glo_win_rfd_acquire(fd, GLO_WIN_RFD_EVENTFD);
    if (!hdr) {
        errno = EBADF;
        return -1;
    }
    uint64_t inc = 0;
    memcpy(&inc, buf, 8);
    if (inc == 0) {
        glo_win_rfd_release(hdr);
        return 8;
    }
    GloWinEventFd *efd = (GloWinEventFd *)hdr;
    int32_t stack_w[16];
    int32_t *wcopy = stack_w;
    size_t wlen = 0;
    AcquireSRWLockExclusive(&efd->lock);
    if (efd->closed) {
        ReleaseSRWLockExclusive(&efd->lock);
        glo_win_rfd_release(hdr);
        errno = EBADF;
        return -1;
    }
    efd->counter += inc;
    WakeAllConditionVariable(&efd->cv);
    wlen = efd->watch_len;
    if (wlen > 16) {
        wcopy = (int32_t *)malloc(wlen * sizeof(int32_t));
    }
    if (wcopy && wlen > 0) {
        memcpy(wcopy, efd->watchers, wlen * sizeof(int32_t));
    } else {
        wlen = 0;
    }
    ReleaseSRWLockExclusive(&efd->lock);
    glo_win_signal_epfds(wcopy, wlen);
    if (wcopy && wcopy != stack_w) free(wcopy);
    glo_win_rfd_release(hdr);
    return 8;
}
#endif

int32_t glo_abi_set_nonblocking(int32_t fd, int32_t on) {
#if defined(_WIN32)
    if (glo_win_rfd_is_synthetic(fd)) return glo_win_rfd_set_nonblocking(fd, on);
    u_long mode = on ? 1UL : 0UL;
    if (ioctlsocket((SOCKET)(intptr_t)fd, FIONBIO, &mode) != 0) {
        errno = EIO;
        return -1;
    }
    return 0;
#else
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0) return -1;
    int next = on ? (flags | O_NONBLOCK) : (flags & ~O_NONBLOCK);
    return (fcntl(fd, F_SETFL, next) < 0) ? -1 : 0;
#endif
}

intptr_t glo_abi_reactor_read(int32_t fd, void *buf, size_t n) {
#if defined(_WIN32)
    if (glo_win_rfd_is_synthetic(fd)) return glo_win_rfd_read(fd, buf, n);
    return (intptr_t)_read(fd, buf, (unsigned int)n);
#else
    return (intptr_t)read(fd, buf, n);
#endif
}

intptr_t glo_abi_reactor_write(int32_t fd, const void *buf, size_t n) {
#if defined(_WIN32)
    if (glo_win_rfd_is_synthetic(fd)) return glo_win_rfd_write(fd, buf, n);
    return (intptr_t)_write(fd, buf, (unsigned int)n);
#else
    return (intptr_t)write(fd, buf, n);
#endif
}

int32_t glo_abi_epoll_create(void) {
#if defined(__linux__)
    return (int32_t)epoll_create1(EPOLL_CLOEXEC);
#elif defined(_WIN32)
    SOCKET wr = INVALID_SOCKET, ww = INVALID_SOCKET;
    if (glo_win_socketpair(&wr, &ww) < 0) {
        errno = EIO;
        return -1;
    }
    GloWinEpoll *ep = (GloWinEpoll *)calloc(1, sizeof(GloWinEpoll));
    if (!ep) {
        closesocket(wr);
        closesocket(ww);
        errno = ENOMEM;
        return -1;
    }
    ep->hdr.kind = GLO_WIN_RFD_EPOLL;
    ep->hdr.refcnt = 1;
    InitializeSRWLock(&ep->lock);
    InitializeSRWLock(&ep->wake_lock);
    ep->wake_r = wr;
    ep->wake_w = ww;
    ep->wake_pending = 0;
    ep->closed = 0;
    int32_t fd = glo_win_rfd_alloc(&ep->hdr);
    if (fd < 0) {
        glo_win_rfd_release(&ep->hdr);
        return -1;
    }
    return fd;
#else
    errno = ENOSYS;
    return -1;
#endif
}

int32_t glo_abi_epoll_ctl(int32_t epfd, int32_t op, int32_t fd, uint32_t events, uint64_t token) {
#if defined(__linux__)
    if (op == EPOLL_CTL_DEL) {
        return (int32_t)epoll_ctl(epfd, EPOLL_CTL_DEL, fd, NULL);
    }
    struct epoll_event ev;
    memset(&ev, 0, sizeof(ev));
    ev.events = events;
    ev.data.u64 = token;
    return (int32_t)epoll_ctl(epfd, op, fd, &ev);
#elif defined(_WIN32)
    if (fd < 0 || fd == epfd) {
        errno = (fd < 0) ? EBADF : EINVAL;
        return -1;
    }
    GloWinEpoll *ep = (GloWinEpoll *)glo_win_rfd_acquire(epfd, GLO_WIN_RFD_EPOLL);
    if (!ep) {
        errno = EBADF;
        return -1;
    }
    GloWinRfdHdr *child = NULL;
    if (glo_win_rfd_is_synthetic(fd)) {
        child = glo_win_rfd_acquire(fd, GLO_WIN_RFD_NONE);
        if (op == GLO_EPOLL_CTL_DEL) {
            if (child && child->kind != GLO_WIN_RFD_EVENTFD && child->kind != GLO_WIN_RFD_TIMERFD) {
                glo_win_rfd_release(child);
                glo_win_rfd_release(&ep->hdr);
                errno = EBADF;
                return -1;
            }
        } else if (!child || (child->kind != GLO_WIN_RFD_EVENTFD && child->kind != GLO_WIN_RFD_TIMERFD)) {
            if (child) glo_win_rfd_release(child);
            glo_win_rfd_release(&ep->hdr);
            errno = EBADF;
            return -1;
        }
    } else if (op == GLO_EPOLL_CTL_ADD) {
        if (glo_net_ensure_init() < 0) {
            glo_win_rfd_release(&ep->hdr);
            errno = EIO;
            return -1;
        }
        int so_type = 0;
        int optlen = (int)sizeof(so_type);
        if (getsockopt((SOCKET)(intptr_t)fd, SOL_SOCKET, SO_TYPE, (char *)&so_type, &optlen) != 0) {
            glo_win_rfd_release(&ep->hdr);
            errno = EBADF;
            return -1;
        }
    }

    int32_t rc = 0;

    /* Lock order: ep->lock -> child->lock (matches glo_abi_epoll_wait). */
    AcquireSRWLockExclusive(&ep->lock);
    if (ep->closed) {
        errno = EBADF;
        rc = -1;
    } else {
        size_t found = (size_t)-1;
        for (size_t i = 0; i < ep->len; i++) {
            if (ep->entries[i].fd == fd) {
                found = i;
                break;
            }
        }
        if (op == GLO_EPOLL_CTL_ADD) {
            if (found != (size_t)-1) {
                errno = EEXIST;
                rc = -1;
            } else {
                if (ep->len >= ep->cap) {
                    size_t ncap = (ep->cap == 0) ? 16 : ep->cap * 2;
                    GloWinEpollEntry *ne = (GloWinEpollEntry *)realloc(ep->entries, ncap * sizeof(GloWinEpollEntry));
                    if (!ne) {
                        errno = ENOMEM;
                        rc = -1;
                    } else {
                        ep->entries = ne;
                        ep->cap = ncap;
                    }
                }
                if (rc == 0 && child) {
                    if (child->kind == GLO_WIN_RFD_EVENTFD) {
                        GloWinEventFd *efd = (GloWinEventFd *)child;
                        AcquireSRWLockExclusive(&efd->lock);
                        if (efd->closed) {
                            errno = EBADF;
                            rc = -1;
                        } else if (glo_win_watcher_add(&efd->watchers, &efd->watch_len, &efd->watch_cap, epfd) < 0) {
                            errno = ENOMEM;
                            rc = -1;
                        }
                        ReleaseSRWLockExclusive(&efd->lock);
                    } else if (child->kind == GLO_WIN_RFD_TIMERFD) {
                        GloWinTimerFd *tfd = (GloWinTimerFd *)child;
                        AcquireSRWLockExclusive(&tfd->lock);
                        if (tfd->closed) {
                            errno = EBADF;
                            rc = -1;
                        } else if (glo_win_watcher_add(&tfd->watchers, &tfd->watch_len, &tfd->watch_cap, epfd) < 0) {
                            errno = ENOMEM;
                            rc = -1;
                        }
                        ReleaseSRWLockExclusive(&tfd->lock);
                    }
                }
                if (rc == 0) {
                    ep->entries[ep->len].fd = fd;
                    ep->entries[ep->len].events = events;
                    ep->entries[ep->len].token = token;
                    ep->len++;
                }
            }
        } else if (op == GLO_EPOLL_CTL_MOD) {
            if (found == (size_t)-1) {
                errno = ENOENT;
                rc = -1;
            } else {
                if (child) {
                    if (child->kind == GLO_WIN_RFD_EVENTFD) {
                        GloWinEventFd *efd = (GloWinEventFd *)child;
                        AcquireSRWLockShared(&efd->lock);
                        if (efd->closed) { errno = EBADF; rc = -1; }
                        ReleaseSRWLockShared(&efd->lock);
                    } else if (child->kind == GLO_WIN_RFD_TIMERFD) {
                        GloWinTimerFd *tfd = (GloWinTimerFd *)child;
                        AcquireSRWLockShared(&tfd->lock);
                        if (tfd->closed) { errno = EBADF; rc = -1; }
                        ReleaseSRWLockShared(&tfd->lock);
                    }
                }
                if (rc == 0) {
                    ep->entries[found].events = events;
                    ep->entries[found].token = token;
                }
            }
        } else if (op == GLO_EPOLL_CTL_DEL) {
            if (found == (size_t)-1) {
                errno = ENOENT;
                rc = -1;
            } else {
                ep->entries[found] = ep->entries[ep->len - 1];
                ep->len--;
                if (child) {
                    if (child->kind == GLO_WIN_RFD_EVENTFD) {
                        GloWinEventFd *efd = (GloWinEventFd *)child;
                        AcquireSRWLockExclusive(&efd->lock);
                        glo_win_watcher_del(efd->watchers, &efd->watch_len, epfd);
                        ReleaseSRWLockExclusive(&efd->lock);
                    } else if (child->kind == GLO_WIN_RFD_TIMERFD) {
                        GloWinTimerFd *tfd = (GloWinTimerFd *)child;
                        AcquireSRWLockExclusive(&tfd->lock);
                        glo_win_watcher_del(tfd->watchers, &tfd->watch_len, epfd);
                        ReleaseSRWLockExclusive(&tfd->lock);
                    }
                }
            }
        } else {
            errno = EINVAL;
            rc = -1;
        }
    }
    ReleaseSRWLockExclusive(&ep->lock);

    if (rc == 0) glo_win_epoll_signal(ep);
    if (child) glo_win_rfd_release(child);
    glo_win_rfd_release(&ep->hdr);
    return rc;
#else
    (void)epfd; (void)op; (void)fd; (void)events; (void)token;
    errno = ENOSYS;
    return -1;
#endif
}

int32_t glo_abi_epoll_wait(int32_t epfd, uint32_t *out_events, uint64_t *out_tokens, int32_t maxevents, int32_t timeout_ms) {
#if defined(__linux__)
    if (maxevents <= 0) return 0;
    struct epoll_event stack_evs[64];
    struct epoll_event *evs = stack_evs;
    if (maxevents > 64) {
        evs = (struct epoll_event *)malloc((size_t)maxevents * sizeof(struct epoll_event));
        if (!evs) { errno = ENOMEM; return -1; }
    }
    int n;
    do {
        n = epoll_wait(epfd, evs, maxevents, timeout_ms);
    } while (n < 0 && errno == EINTR);
    if (n > 0) {
        for (int i = 0; i < n; i++) {
            out_events[i] = evs[i].events;
            out_tokens[i] = evs[i].data.u64;
        }
    }
    if (evs != stack_evs) free(evs);
    return (int32_t)n;
#elif defined(_WIN32)
    if (maxevents <= 0) return 0;
    GloWinEpoll *ep = (GloWinEpoll *)glo_win_rfd_acquire(epfd, GLO_WIN_RFD_EPOLL);
    if (!ep) {
        errno = EBADF;
        return -1;
    }

    int64_t overall_deadline_ns = -1;
    if (timeout_ms >= 0) {
        overall_deadline_ns = glo_abi_clock_ns(1) + (int64_t)timeout_ms * 1000000LL;
    }

    WSAPOLLFD stack_pfds[65];
    uint64_t stack_toks[65];
    WSAPOLLFD *pfds = stack_pfds;
    uint64_t *sock_toks = stack_toks;
    size_t pfd_cap = 65;

    int32_t result = 0;
    for (;;) {
        int32_t ready = 0;
        int64_t now_ns = glo_abi_clock_ns(1);
        int64_t earliest_timer_ns = -1;
        size_t nfds = 1;

        AcquireSRWLockShared(&ep->lock);
        if (ep->closed) {
            ReleaseSRWLockShared(&ep->lock);
            errno = EBADF;
            result = -1;
            break;
        }
        if (ep->len + 1 > pfd_cap) {
            size_t ncap = ep->len + 1;
            WSAPOLLFD *np = (WSAPOLLFD *)malloc(ncap * sizeof(WSAPOLLFD));
            uint64_t *nt = (uint64_t *)malloc(ncap * sizeof(uint64_t));
            if (!np || !nt) {
                free(np);
                free(nt);
                ReleaseSRWLockShared(&ep->lock);
                errno = ENOMEM;
                result = -1;
                break;
            }
            if (pfds != stack_pfds) { free(pfds); free(sock_toks); }
            pfds = np;
            sock_toks = nt;
            pfd_cap = ncap;
        }

        pfds[0].fd = ep->wake_r;
        pfds[0].events = POLLRDNORM;
        pfds[0].revents = 0;
        sock_toks[0] = 0;

        for (size_t i = 0; i < ep->len; i++) {
            GloWinEpollEntry ent = ep->entries[i];
            if (glo_win_rfd_is_synthetic(ent.fd)) {
                GloWinRfdHdr *ch = glo_win_rfd_acquire(ent.fd, GLO_WIN_RFD_NONE);
                if (!ch) continue;
                if (ch->kind == GLO_WIN_RFD_EVENTFD) {
                    GloWinEventFd *efd = (GloWinEventFd *)ch;
                    AcquireSRWLockShared(&efd->lock);
                    int is_ready = (efd->counter > 0);
                    ReleaseSRWLockShared(&efd->lock);
                    if (is_ready && (ent.events & GLO_EPOLLIN) && ready < maxevents) {
                        out_events[ready] = GLO_EPOLLIN;
                        out_tokens[ready] = ent.token;
                        ready++;
                    }
                } else if (ch->kind == GLO_WIN_RFD_TIMERFD) {
                    GloWinTimerFd *tfd = (GloWinTimerFd *)ch;
                    AcquireSRWLockShared(&tfd->lock);
                    int armed = tfd->armed;
                    int64_t dl = tfd->deadline_ns;
                    ReleaseSRWLockShared(&tfd->lock);
                    if (armed) {
                        if (now_ns >= dl) {
                            if ((ent.events & GLO_EPOLLIN) && ready < maxevents) {
                                out_events[ready] = GLO_EPOLLIN;
                                out_tokens[ready] = ent.token;
                                ready++;
                            }
                        } else if (earliest_timer_ns < 0 || dl < earliest_timer_ns) {
                            earliest_timer_ns = dl;
                        }
                    }
                }
                glo_win_rfd_release(ch);
            } else {
                short wev = 0;
                if (ent.events & GLO_EPOLLIN)  wev |= POLLRDNORM;
                if (ent.events & GLO_EPOLLOUT) wev |= POLLWRNORM;
                pfds[nfds].fd = (SOCKET)(intptr_t)ent.fd;
                pfds[nfds].events = wev;
                pfds[nfds].revents = 0;
                sock_toks[nfds] = ent.token;
                nfds++;
            }
        }
        ReleaseSRWLockShared(&ep->lock);

        int poll_ms = 0;
        if (ready > 0) {
            poll_ms = 0;
        } else {
            int64_t wait_target = -1;
            if (overall_deadline_ns >= 0) wait_target = overall_deadline_ns;
            if (earliest_timer_ns >= 0 && (wait_target < 0 || earliest_timer_ns < wait_target)) {
                wait_target = earliest_timer_ns;
            }
            if (wait_target < 0) {
                poll_ms = -1;
            } else {
                int64_t diff_ns = wait_target - now_ns;
                if (diff_ns <= 0) {
                    poll_ms = 0;
                } else {
                    int64_t ms = (diff_ns + 999999LL) / 1000000LL;
                    poll_ms = (ms > 2147483647LL) ? 2147483647 : (int)ms;
                }
            }
        }

        /* Only poll sockets if either we need to sleep or there are user sockets to check. */
        if (ready == 0 || (nfds > 1 && ready < maxevents)) {
            int prc = WSAPoll(pfds, (ULONG)nfds, poll_ms);
            if (prc < 0) {
                errno = glo_wsa_to_errno(WSAGetLastError());
                result = -1;
                break;
            }
            if (prc > 0) {
                if (pfds[0].revents & POLLRDNORM) {
                    glo_win_epoll_drain_wake(ep);
                }
                for (size_t k = 1; k < nfds && ready < maxevents; k++) {
                    short rev = pfds[k].revents;
                    if (rev == 0) continue;
                    uint32_t ev = 0;
                    if (rev & POLLRDNORM) ev |= GLO_EPOLLIN;
                    if (rev & POLLWRNORM) ev |= GLO_EPOLLOUT;
                    if (rev & POLLERR)    ev |= GLO_EPOLLERR;
                    if (rev & POLLHUP)    ev |= GLO_EPOLLHUP;
                    if (rev & POLLNVAL)   ev |= (GLO_EPOLLERR | GLO_EPOLLHUP);
                    if (ev != 0) {
                        out_events[ready] = ev;
                        out_tokens[ready] = sock_toks[k];
                        ready++;
                    }
                }
            }
        }

        if (ready > 0) {
            result = ready;
            break;
        }
        if (timeout_ms == 0) {
            result = 0;
            break;
        }
        if (overall_deadline_ns >= 0) {
            int64_t after_ns = glo_abi_clock_ns(1);
            if (after_ns >= overall_deadline_ns) {
                /* Final scan of synthetic EventFd/TimerFd so expirations at deadline aren't dropped. */
                AcquireSRWLockShared(&ep->lock);
                if (ep->closed) {
                    ReleaseSRWLockShared(&ep->lock);
                    errno = EBADF;
                    result = -1;
                    break;
                }
                for (size_t i = 0; i < ep->len && ready < maxevents; i++) {
                    GloWinEpollEntry ent = ep->entries[i];
                    if (!glo_win_rfd_is_synthetic(ent.fd)) continue;
                    GloWinRfdHdr *ch = glo_win_rfd_acquire(ent.fd, GLO_WIN_RFD_NONE);
                    if (!ch) continue;
                    if (ch->kind == GLO_WIN_RFD_EVENTFD) {
                        GloWinEventFd *efd = (GloWinEventFd *)ch;
                        AcquireSRWLockShared(&efd->lock);
                        int is_r = (efd->counter > 0);
                        ReleaseSRWLockShared(&efd->lock);
                        if (is_r && (ent.events & GLO_EPOLLIN)) {
                            out_events[ready] = GLO_EPOLLIN;
                            out_tokens[ready] = ent.token;
                            ready++;
                        }
                    } else if (ch->kind == GLO_WIN_RFD_TIMERFD) {
                        GloWinTimerFd *tfd = (GloWinTimerFd *)ch;
                        AcquireSRWLockShared(&tfd->lock);
                        int expired = (tfd->armed && after_ns >= tfd->deadline_ns);
                        ReleaseSRWLockShared(&tfd->lock);
                        if (expired && (ent.events & GLO_EPOLLIN)) {
                            out_events[ready] = GLO_EPOLLIN;
                            out_tokens[ready] = ent.token;
                            ready++;
                        }
                    }
                    glo_win_rfd_release(ch);
                }
                ReleaseSRWLockShared(&ep->lock);
                result = ready;
                break;
            }
        }
    }

    if (pfds != stack_pfds) {
        free(pfds);
        free(sock_toks);
    }
    glo_win_rfd_release(&ep->hdr);
    return result;
#else
    (void)epfd; (void)out_events; (void)out_tokens; (void)maxevents; (void)timeout_ms;
    errno = ENOSYS;
    return -1;
#endif
}

int32_t glo_abi_eventfd_create(uint32_t initval, int32_t nonblocking) {
#if defined(__linux__)
    int flags = EFD_CLOEXEC | (nonblocking ? EFD_NONBLOCK : 0);
    return (int32_t)eventfd(initval, flags);
#elif defined(_WIN32)
    GloWinEventFd *efd = (GloWinEventFd *)calloc(1, sizeof(GloWinEventFd));
    if (!efd) {
        errno = ENOMEM;
        return -1;
    }
    efd->hdr.kind = GLO_WIN_RFD_EVENTFD;
    efd->hdr.refcnt = 1;
    InitializeSRWLock(&efd->lock);
    InitializeConditionVariable(&efd->cv);
    efd->counter = (uint64_t)initval;
    efd->nonblocking = nonblocking ? 1 : 0;
    int32_t fd = glo_win_rfd_alloc(&efd->hdr);
    if (fd < 0) {
        glo_win_rfd_release(&efd->hdr);
        return -1;
    }
    return fd;
#else
    (void)initval; (void)nonblocking;
    errno = ENOSYS;
    return -1;
#endif
}

int32_t glo_abi_timerfd_create(void) {
#if defined(__linux__)
    return (int32_t)timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
#elif defined(_WIN32)
    GloWinTimerFd *tfd = (GloWinTimerFd *)calloc(1, sizeof(GloWinTimerFd));
    if (!tfd) {
        errno = ENOMEM;
        return -1;
    }
    tfd->hdr.kind = GLO_WIN_RFD_TIMERFD;
    tfd->hdr.refcnt = 1;
    InitializeSRWLock(&tfd->lock);
    int32_t fd = glo_win_rfd_alloc(&tfd->hdr);
    if (fd < 0) {
        glo_win_rfd_release(&tfd->hdr);
        return -1;
    }
    return fd;
#else
    errno = ENOSYS;
    return -1;
#endif
}

int32_t glo_abi_timerfd_settime(int32_t fd, int32_t abstime, int64_t secs, int64_t nanos) {
#if defined(__linux__)
    struct itimerspec spec;
    memset(&spec, 0, sizeof(spec));
    spec.it_value.tv_sec = (time_t)secs;
    spec.it_value.tv_nsec = (long)nanos;
    return (int32_t)timerfd_settime(fd, abstime ? TFD_TIMER_ABSTIME : 0, &spec, NULL);
#elif defined(_WIN32)
    GloWinTimerFd *tfd = (GloWinTimerFd *)glo_win_rfd_acquire(fd, GLO_WIN_RFD_TIMERFD);
    if (!tfd) {
        errno = EBADF;
        return -1;
    }
    int32_t stack_w[16];
    int32_t *wcopy = stack_w;
    size_t wlen = 0;
    AcquireSRWLockExclusive(&tfd->lock);
    if (tfd->closed) {
        ReleaseSRWLockExclusive(&tfd->lock);
        glo_win_rfd_release(&tfd->hdr);
        errno = EBADF;
        return -1;
    }
    if (secs == 0 && nanos == 0) {
        tfd->armed = 0;
        tfd->deadline_ns = 0;
    } else {
        int64_t val_ns = secs * 1000000000LL + nanos;
        tfd->deadline_ns = abstime ? val_ns : (glo_abi_clock_ns(1) + val_ns);
        tfd->armed = 1;
    }
    wlen = tfd->watch_len;
    if (wlen > 16) {
        wcopy = (int32_t *)malloc(wlen * sizeof(int32_t));
    }
    if (wcopy && wlen > 0) {
        memcpy(wcopy, tfd->watchers, wlen * sizeof(int32_t));
    } else {
        wlen = 0;
    }
    ReleaseSRWLockExclusive(&tfd->lock);
    glo_win_signal_epfds(wcopy, wlen);
    if (wcopy && wcopy != stack_w) free(wcopy);
    glo_win_rfd_release(&tfd->hdr);
    return 0;
#else
    (void)fd; (void)abstime; (void)secs; (void)nanos;
    errno = ENOSYS;
    return -1;
#endif
}

/* ============================================================================
 * Task pool sync & completion event ABI shims (`std::task`)
 * Uses exact target-native `pthread_mutex_t` / `pthread_cond_t` (or Win32
 * SRWLOCK + CONDITION_VARIABLE + Event on Windows) with zero hardcoded offsets.
 * ============================================================================ */

typedef struct {
#if defined(_WIN32)
    SRWLOCK mu;
    CONDITION_VARIABLE cv;
#else
    pthread_mutex_t mu;
    pthread_cond_t cv;
#endif
    int64_t epoch;
    int64_t shutdown;
} GloPoolSync;

void *glo_abi_pool_sync_new(void) {
    GloPoolSync *s = (GloPoolSync *)calloc(1, sizeof(GloPoolSync));
    if (!s) return NULL;
#if defined(_WIN32)
    InitializeSRWLock(&s->mu);
    InitializeConditionVariable(&s->cv);
#else
    (void)pthread_mutex_init(&s->mu, NULL);
    (void)pthread_cond_init(&s->cv, NULL);
#endif
    return (void *)s;
}

void glo_abi_pool_sync_destroy(void *p) {
    GloPoolSync *s = (GloPoolSync *)p;
    if (!s) return;
#if !defined(_WIN32)
    (void)pthread_cond_destroy(&s->cv);
    (void)pthread_mutex_destroy(&s->mu);
#endif
    free(s);
}

int64_t glo_abi_pool_sync_read_epoch(void *p) {
    GloPoolSync *s = (GloPoolSync *)p;
#if defined(_WIN32)
    AcquireSRWLockExclusive(&s->mu);
    int64_t ep = s->epoch;
    ReleaseSRWLockExclusive(&s->mu);
    return ep;
#else
    (void)pthread_mutex_lock(&s->mu);
    int64_t ep = s->epoch;
    (void)pthread_mutex_unlock(&s->mu);
    return ep;
#endif
}

void glo_abi_pool_sync_notify_one(void *p) {
    GloPoolSync *s = (GloPoolSync *)p;
#if defined(_WIN32)
    AcquireSRWLockExclusive(&s->mu);
    s->epoch += 1;
    WakeConditionVariable(&s->cv);
    ReleaseSRWLockExclusive(&s->mu);
#else
    (void)pthread_mutex_lock(&s->mu);
    s->epoch += 1;
    (void)pthread_cond_signal(&s->cv);
    (void)pthread_mutex_unlock(&s->mu);
#endif
}

void glo_abi_pool_sync_shutdown_all(void *p) {
    GloPoolSync *s = (GloPoolSync *)p;
#if defined(_WIN32)
    AcquireSRWLockExclusive(&s->mu);
    s->epoch += 1;
    s->shutdown = 1;
    WakeAllConditionVariable(&s->cv);
    ReleaseSRWLockExclusive(&s->mu);
#else
    (void)pthread_mutex_lock(&s->mu);
    s->epoch += 1;
    s->shutdown = 1;
    (void)pthread_cond_broadcast(&s->cv);
    (void)pthread_mutex_unlock(&s->mu);
#endif
}

int32_t glo_abi_pool_sync_wait_if_unchanged(void *p, int64_t seen_epoch) {
    GloPoolSync *s = (GloPoolSync *)p;
#if defined(_WIN32)
    AcquireSRWLockExclusive(&s->mu);
    while (s->epoch == seen_epoch && s->shutdown == 0) {
        SleepConditionVariableSRW(&s->cv, &s->mu, INFINITE, 0);
    }
    int32_t sd = (s->shutdown != 0) ? 1 : 0;
    ReleaseSRWLockExclusive(&s->mu);
    return sd;
#else
    (void)pthread_mutex_lock(&s->mu);
    while (s->epoch == seen_epoch && s->shutdown == 0) {
        (void)pthread_cond_wait(&s->cv, &s->mu);
    }
    int32_t sd = (s->shutdown != 0) ? 1 : 0;
    (void)pthread_mutex_unlock(&s->mu);
    return sd;
#endif
}

typedef struct {
#if defined(_WIN32)
    HANDLE ev;
#elif defined(__linux__)
    int fd;
#else
    pthread_mutex_t mu;
    pthread_cond_t cv;
    int signaled;
#endif
} GloTaskEvent;

void *glo_abi_task_event_new(void) {
    GloTaskEvent *e = (GloTaskEvent *)calloc(1, sizeof(GloTaskEvent));
    if (!e) return NULL;
#if defined(_WIN32)
    e->ev = CreateEventA(NULL, TRUE, FALSE, NULL);
    if (!e->ev) { free(e); return NULL; }
#elif defined(__linux__)
    e->fd = eventfd(0, EFD_CLOEXEC);
    if (e->fd < 0) { free(e); return NULL; }
#else
    (void)pthread_mutex_init(&e->mu, NULL);
    (void)pthread_cond_init(&e->cv, NULL);
    e->signaled = 0;
#endif
    return (void *)e;
}

void glo_abi_task_event_signal(void *ev) {
    GloTaskEvent *e = (GloTaskEvent *)ev;
    if (!e) return;
#if defined(_WIN32)
    SetEvent(e->ev);
#elif defined(__linux__)
    if (e->fd >= 0) {
        uint64_t one = 1;
        ssize_t ignored = write(e->fd, &one, sizeof(one));
        (void)ignored;
    }
#else
    (void)pthread_mutex_lock(&e->mu);
    e->signaled = 1;
    (void)pthread_cond_broadcast(&e->cv);
    (void)pthread_mutex_unlock(&e->mu);
#endif
}

void glo_abi_task_event_wait(void *ev) {
    GloTaskEvent *e = (GloTaskEvent *)ev;
    if (!e) return;
#if defined(_WIN32)
    WaitForSingleObject(e->ev, INFINITE);
#elif defined(__linux__)
    if (e->fd >= 0) {
        uint64_t val = 0;
        while (read(e->fd, &val, sizeof(val)) < 0 && errno == EINTR) {}
    }
#else
    (void)pthread_mutex_lock(&e->mu);
    while (!e->signaled) {
        (void)pthread_cond_wait(&e->cv, &e->mu);
    }
    (void)pthread_mutex_unlock(&e->mu);
#endif
}

void glo_abi_task_event_destroy(void *ev) {
    GloTaskEvent *e = (GloTaskEvent *)ev;
    if (!e) return;
#if defined(_WIN32)
    if (e->ev) CloseHandle(e->ev);
#elif defined(__linux__)
    if (e->fd >= 0) close(e->fd);
#else
    (void)pthread_cond_destroy(&e->cv);
    (void)pthread_mutex_destroy(&e->mu);
#endif
    free(e);
}

/* ============================================================================
 * Portable networking ABI shims (`std::net`)
 *
 * Canonical 20-byte address layout (`addr20`):
 *   [0]      family: 4 (IPv4) or 6 (IPv6)
 *   [1]      reserved (0)
 *   [2..3]   port (big-endian u16)
 *   [4..7]   IPv4 octets (when family == 4)
 *   [4..19]  IPv6 octets (when family == 6)
 *
 * Eliminates Linux-only `AF_INET6=10`, `SOL_SOCKET=1`, `SOCK_CLOEXEC`,
 * `accept4`, `MSG_NOSIGNAL`, `struct sockaddr_in6`, `struct timeval`, and
 * `struct addrinfo` offsets across Linux, macOS, and Windows (Winsock2).
 * ============================================================================ */

#if defined(_WIN32)
static INIT_ONCE glo_wsa_once = INIT_ONCE_STATIC_INIT;
static int glo_wsa_status = 0;

static BOOL CALLBACK glo_wsa_init_cb(PINIT_ONCE once, PVOID param, PVOID *ctx) {
    (void)once; (void)param; (void)ctx;
    WSADATA wsa;
    glo_wsa_status = WSAStartup(MAKEWORD(2, 2), &wsa);
    return TRUE;
}

static int glo_net_ensure_init(void) {
    InitOnceExecuteOnce(&glo_wsa_once, glo_wsa_init_cb, NULL, NULL);
    return glo_wsa_status == 0 ? 0 : -1;
}

static int32_t glo_wsa_to_errno(int wsa) {
    switch (wsa) {
        case 0:                return 0;
        case WSAEINTR:         return 4;   /* EINTR */
        case WSAEBADF:         return 9;   /* EBADF */
        case WSAEACCES:        return 13;  /* EACCES */
        case WSAEFAULT:        return 14;  /* EFAULT */
        case WSAEINVAL:        return 22;  /* EINVAL */
        case WSAEMFILE:        return 24;  /* EMFILE */
        case WSAEWOULDBLOCK:   return 11;  /* EAGAIN */
        case WSAEINPROGRESS:
        case WSAEALREADY:      return 115; /* EINPROGRESS */
        case WSAEMSGSIZE:      return 90;  /* EMSGSIZE */
        case WSAEADDRINUSE:    return 98;  /* EADDRINUSE */
        case WSAEADDRNOTAVAIL: return 99;  /* EADDRNOTAVAIL */
        case WSAENETDOWN:      return 100; /* ENETDOWN */
        case WSAENETUNREACH:   return 101; /* ENETUNREACH */
        case WSAECONNABORTED:  return 103; /* ECONNABORTED */
        case WSAECONNRESET:
        case WSAESHUTDOWN:     return 104; /* ECONNRESET */
        case WSAENOBUFS:       return 105; /* ENOBUFS */
        case WSAEISCONN:       return 106; /* EISCONN */
        case WSAENOTCONN:      return 107; /* ENOTCONN */
        case WSAETIMEDOUT:     return 110; /* ETIMEDOUT */
        case WSAECONNREFUSED:  return 111; /* ECONNREFUSED */
        case WSAEHOSTUNREACH:  return 113; /* EHOSTUNREACH */
        default:               return 5;   /* EIO */
    }
}

static int32_t glo_net_set_last_err(int wsa) {
    int32_t code = glo_wsa_to_errno(wsa);
    errno = code;
    return code;
}
#else
static int glo_net_ensure_init(void) { return 0; }

static int32_t glo_posix_norm_errno(int e) {
    if (e == EAGAIN || e == EWOULDBLOCK) return 11;
    if (e == EINPROGRESS) return 115;
    if (e == ETIMEDOUT) return 110;
    if (e == EINTR) return 4;
    return (int32_t)e;
}
#endif

int32_t glo_abi_net_last_error(void) {
#if defined(_WIN32)
    return (int32_t)errno;
#else
    return glo_posix_norm_errno(errno);
#endif
}

static socklen_t glo_net_pack_addr(const uint8_t *addr20, struct sockaddr_storage *ss) {
    memset(ss, 0, sizeof(*ss));
    uint16_t port = (uint16_t)(((uint16_t)addr20[2] << 8) | (uint16_t)addr20[3]);
    if (addr20[0] == 6) {
        struct sockaddr_in6 *s6 = (struct sockaddr_in6 *)ss;
        s6->sin6_family = AF_INET6;
        s6->sin6_port = htons(port);
        memcpy(&s6->sin6_addr, addr20 + 4, 16);
        return (socklen_t)sizeof(struct sockaddr_in6);
    } else {
        struct sockaddr_in *s4 = (struct sockaddr_in *)ss;
        s4->sin_family = AF_INET;
        s4->sin_port = htons(port);
        memcpy(&s4->sin_addr, addr20 + 4, 4);
        return (socklen_t)sizeof(struct sockaddr_in);
    }
}

static void glo_net_unpack_addr(const struct sockaddr *sa, uint8_t *addr20) {
    memset(addr20, 0, 20);
    if (!sa) {
        addr20[0] = 4;
        return;
    }
    if (sa->sa_family == AF_INET) {
        const struct sockaddr_in *s4 = (const struct sockaddr_in *)sa;
        uint16_t port = ntohs(s4->sin_port);
        addr20[0] = 4;
        addr20[2] = (uint8_t)(port >> 8);
        addr20[3] = (uint8_t)(port & 0xFF);
        memcpy(addr20 + 4, &s4->sin_addr, 4);
    } else if (sa->sa_family == AF_INET6) {
        const struct sockaddr_in6 *s6 = (const struct sockaddr_in6 *)sa;
        uint16_t port = ntohs(s6->sin6_port);
        addr20[0] = 6;
        addr20[2] = (uint8_t)(port >> 8);
        addr20[3] = (uint8_t)(port & 0xFF);
        memcpy(addr20 + 4, &s6->sin6_addr, 16);
    } else {
        addr20[0] = 4;
    }
}

int32_t glo_abi_net_socket(int32_t family, int32_t kind, int32_t nonblock) {
    if (glo_net_ensure_init() < 0) { errno = EIO; return -1; }
    int af = (family == 6) ? AF_INET6 : AF_INET;
    int stype = (kind == 2) ? SOCK_DGRAM : SOCK_STREAM;
#if defined(_WIN32)
    SOCKET s = WSASocketA(af, stype, 0, NULL, 0, WSA_FLAG_NO_HANDLE_INHERIT);
    if (s == INVALID_SOCKET) {
        glo_net_set_last_err(WSAGetLastError());
        return -1;
    }
    if (stype == SOCK_DGRAM) {
        /* Disable Windows-specific WSAECONNRESET on unconnected UDP sockets
         * (RFC 1122 / POSIX parity; re-enabled on connect()). */
        BOOL connreset = FALSE;
        DWORD br = 0;
        (void)WSAIoctl(s, (DWORD)0x9800000C /* SIO_UDP_CONNRESET */,
                       &connreset, (DWORD)sizeof(connreset), NULL, 0, &br, NULL, NULL);
    }
    if (nonblock) {
        u_long mode = 1UL;
        if (ioctlsocket(s, FIONBIO, &mode) != 0) {
            int wsa = WSAGetLastError();
            closesocket(s);
            glo_net_set_last_err(wsa);
            return -1;
        }
    }
    return (int32_t)(intptr_t)s;
#else
    int flags = stype;
#  if defined(SOCK_CLOEXEC)
    flags |= SOCK_CLOEXEC;
#  endif
#  if defined(SOCK_NONBLOCK)
    if (nonblock) flags |= SOCK_NONBLOCK;
#  endif
    int fd = socket(af, flags, 0);
    if (fd < 0) return -1;
#  if !defined(SOCK_CLOEXEC)
    (void)fcntl(fd, F_SETFD, FD_CLOEXEC);
#  endif
#  if !defined(SOCK_NONBLOCK)
    if (nonblock) {
        int fl = fcntl(fd, F_GETFL, 0);
        if (fl >= 0) (void)fcntl(fd, F_SETFL, fl | O_NONBLOCK);
    }
#  endif
#  if defined(SO_NOSIGPIPE)
    int one = 1;
    (void)setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#  endif
    return (int32_t)fd;
#endif
}

int32_t glo_abi_net_close(int32_t fd) {
    if (fd < 0) return 0;
#if defined(_WIN32)
    if (closesocket((SOCKET)(intptr_t)fd) != 0) {
        glo_net_set_last_err(WSAGetLastError());
        return -1;
    }
    return 0;
#else
    return (int32_t)close(fd);
#endif
}

int32_t glo_abi_net_bind(int32_t fd, const uint8_t *addr20, int32_t reuse_addr) {
    struct sockaddr_storage ss;
    socklen_t slen = glo_net_pack_addr(addr20, &ss);
#if defined(_WIN32)
    SOCKET s = (SOCKET)(intptr_t)fd;
    if (reuse_addr) {
        int one = 1;
        (void)setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char *)&one, (int)sizeof(one));
    }
    if (bind(s, (const struct sockaddr *)&ss, (int)slen) != 0) {
        glo_net_set_last_err(WSAGetLastError());
        return -1;
    }
    return 0;
#else
    if (reuse_addr) {
        int one = 1;
        (void)setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    }
    return (bind(fd, (const struct sockaddr *)&ss, slen) < 0) ? -1 : 0;
#endif
}

int32_t glo_abi_net_listen(int32_t fd, int32_t backlog) {
#if defined(_WIN32)
    if (listen((SOCKET)(intptr_t)fd, backlog) != 0) {
        glo_net_set_last_err(WSAGetLastError());
        return -1;
    }
    return 0;
#else
    return (listen(fd, backlog) < 0) ? -1 : 0;
#endif
}

int32_t glo_abi_net_accept(int32_t fd, uint8_t *out_addr20, int32_t nonblock) {
    struct sockaddr_storage ss;
    socklen_t slen = (socklen_t)sizeof(ss);
#if defined(_WIN32)
    int wlen = (int)slen;
    SOCKET c = accept((SOCKET)(intptr_t)fd, (struct sockaddr *)&ss, &wlen);
    if (c == INVALID_SOCKET) {
        glo_net_set_last_err(WSAGetLastError());
        return -1;
    }
    SetHandleInformation((HANDLE)c, HANDLE_FLAG_INHERIT, 0);
    if (nonblock) {
        u_long mode = 1UL;
        if (ioctlsocket(c, FIONBIO, &mode) != 0) {
            int wsa = WSAGetLastError();
            closesocket(c);
            glo_net_set_last_err(wsa);
            return -1;
        }
    }
    if (out_addr20) glo_net_unpack_addr((const struct sockaddr *)&ss, out_addr20);
    return (int32_t)(intptr_t)c;
#else
    int c;
#  if defined(__linux__)
    int aflags = SOCK_CLOEXEC | (nonblock ? SOCK_NONBLOCK : 0);
    do {
        slen = (socklen_t)sizeof(ss);
        c = accept4(fd, (struct sockaddr *)&ss, &slen, aflags);
    } while (c < 0 && errno == EINTR);
#  else
    do {
        slen = (socklen_t)sizeof(ss);
        c = accept(fd, (struct sockaddr *)&ss, &slen);
    } while (c < 0 && errno == EINTR);
    if (c >= 0) {
        (void)fcntl(c, F_SETFD, FD_CLOEXEC);
        if (nonblock) {
            int fl = fcntl(c, F_GETFL, 0);
            if (fl >= 0) (void)fcntl(c, F_SETFL, fl | O_NONBLOCK);
        }
#    if defined(SO_NOSIGPIPE)
        int one = 1;
        (void)setsockopt(c, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#    endif
    }
#  endif
    if (c < 0) return -1;
    if (out_addr20) glo_net_unpack_addr((const struct sockaddr *)&ss, out_addr20);
    return (int32_t)c;
#endif
}

int32_t glo_abi_net_connect(int32_t fd, const uint8_t *addr20) {
    struct sockaddr_storage ss;
    socklen_t slen = glo_net_pack_addr(addr20, &ss);
#if defined(_WIN32)
    SOCKET s = (SOCKET)(intptr_t)fd;
    if (connect(s, (const struct sockaddr *)&ss, (int)slen) != 0) {
        int wsa = WSAGetLastError();
        if (wsa == WSAEWOULDBLOCK || wsa == WSAEINPROGRESS) {
            errno = 115; /* EINPROGRESS */
        } else {
            glo_net_set_last_err(wsa);
        }
        return -1;
    }
    int stype = 0;
    int stlen = (int)sizeof(stype);
    if (getsockopt(s, SOL_SOCKET, SO_TYPE, (char *)&stype, &stlen) == 0 && stype == SOCK_DGRAM) {
        BOOL connreset = TRUE;
        DWORD br = 0;
        (void)WSAIoctl(s, (DWORD)0x9800000C /* SIO_UDP_CONNRESET */,
                       &connreset, (DWORD)sizeof(connreset), NULL, 0, &br, NULL, NULL);
    }
    return 0;
#else
    if (connect(fd, (const struct sockaddr *)&ss, slen) < 0) return -1;
    return 0;
#endif
}

int32_t glo_abi_net_so_error(int32_t fd) {
    int err = 0;
#if defined(_WIN32)
    int len = (int)sizeof(err);
    if (getsockopt((SOCKET)(intptr_t)fd, SOL_SOCKET, SO_ERROR, (char *)&err, &len) != 0) {
        glo_net_set_last_err(WSAGetLastError());
        return -1;
    }
    return glo_wsa_to_errno(err);
#else
    socklen_t len = (socklen_t)sizeof(err);
    if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len) < 0) return -1;
    return glo_posix_norm_errno(err);
#endif
}

int32_t glo_abi_net_connect_timeout(int32_t fd, const uint8_t *addr20, int32_t timeout_ms) {
    struct sockaddr_storage ss;
    socklen_t slen = glo_net_pack_addr(addr20, &ss);
    if (timeout_ms <= 0) timeout_ms = 1;
#if defined(_WIN32)
    SOCKET s = (SOCKET)(intptr_t)fd;
    u_long nb = 1UL;
    if (ioctlsocket(s, FIONBIO, &nb) != 0) {
        glo_net_set_last_err(WSAGetLastError());
        return -1;
    }
    int r = connect(s, (const struct sockaddr *)&ss, (int)slen);
    int out_rc = 0;
    int saved_err = 0;
    if (r != 0) {
        int wsa = WSAGetLastError();
        if (wsa != WSAEWOULDBLOCK && wsa != WSAEINPROGRESS) {
            out_rc = -1;
            saved_err = glo_wsa_to_errno(wsa);
        } else {
            WSAPOLLFD pfd;
            pfd.fd = s;
            pfd.events = POLLWRNORM;
            pfd.revents = 0;
            int pn = WSAPoll(&pfd, 1, timeout_ms);
            if (pn < 0) {
                out_rc = -1;
                saved_err = glo_wsa_to_errno(WSAGetLastError());
            } else if (pn == 0) {
                out_rc = -1;
                saved_err = 110; /* ETIMEDOUT */
            } else {
                int soe = glo_abi_net_so_error(fd);
                if (soe < 0) {
                    out_rc = -1;
                    saved_err = errno;
                } else if (soe != 0) {
                    out_rc = -1;
                    saved_err = soe;
                }
            }
        }
    }
    nb = 0UL;
    (void)ioctlsocket(s, FIONBIO, &nb);
    if (out_rc < 0) errno = saved_err;
    return out_rc;
#else
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0) return -1;
    (void)fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    int r = connect(fd, (const struct sockaddr *)&ss, slen);
    int out_rc = 0;
    int saved_err = 0;
    if (r < 0) {
        if (errno != EINPROGRESS) {
            out_rc = -1;
            saved_err = errno;
        } else {
            struct pollfd pfd;
            pfd.fd = fd;
            pfd.events = POLLOUT;
            pfd.revents = 0;
            int pn;
            do {
                pn = poll(&pfd, 1, timeout_ms);
            } while (pn < 0 && errno == EINTR);
            if (pn < 0) {
                out_rc = -1;
                saved_err = errno;
            } else if (pn == 0) {
                out_rc = -1;
                saved_err = ETIMEDOUT;
            } else {
                int soe = 0;
                socklen_t sl = sizeof(soe);
                if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &soe, &sl) < 0) {
                    out_rc = -1;
                    saved_err = errno;
                } else if (soe != 0) {
                    out_rc = -1;
                    saved_err = soe;
                }
            }
        }
    }
    (void)fcntl(fd, F_SETFL, flags);
    if (out_rc < 0) errno = saved_err;
    return out_rc;
#endif
}

intptr_t glo_abi_net_recv(int32_t fd, uint8_t *buf, size_t len, int32_t peek, int32_t nonblock) {
#if defined(_WIN32)
    (void)nonblock;
    int flags = peek ? MSG_PEEK : 0;
    int n = (len > (size_t)INT32_MAX) ? INT32_MAX : (int)len;
    int k = recv((SOCKET)(intptr_t)fd, (char *)buf, n, flags);
    if (k < 0) {
        glo_net_set_last_err(WSAGetLastError());
        return -1;
    }
    return (intptr_t)k;
#else
    int flags = (peek ? MSG_PEEK : 0);
#  if defined(MSG_DONTWAIT)
    if (nonblock) flags |= MSG_DONTWAIT;
#  else
    (void)nonblock;
#  endif
    ssize_t k;
    do {
        k = recv(fd, buf, len, flags);
    } while (k < 0 && errno == EINTR);
    return (intptr_t)k;
#endif
}

intptr_t glo_abi_net_send(int32_t fd, const uint8_t *buf, size_t len, int32_t nonblock) {
#if defined(_WIN32)
    (void)nonblock;
    int n = (len > (size_t)INT32_MAX) ? INT32_MAX : (int)len;
    int k = send((SOCKET)(intptr_t)fd, (const char *)buf, n, 0);
    if (k < 0) {
        glo_net_set_last_err(WSAGetLastError());
        return -1;
    }
    return (intptr_t)k;
#else
    int flags = 0;
#  if defined(MSG_NOSIGNAL)
    flags |= MSG_NOSIGNAL;
#  endif
#  if defined(MSG_DONTWAIT)
    if (nonblock) flags |= MSG_DONTWAIT;
#  else
    (void)nonblock;
#  endif
    ssize_t k;
    do {
        k = send(fd, buf, len, flags);
    } while (k < 0 && errno == EINTR);
    return (intptr_t)k;
#endif
}

intptr_t glo_abi_net_recv_from(int32_t fd, uint8_t *buf, size_t len, int32_t peek, int32_t nonblock, uint8_t *out_addr20) {
    struct sockaddr_storage ss;
#if defined(_WIN32)
    (void)nonblock;
    int flags = peek ? MSG_PEEK : 0;
    int n = (len > (size_t)INT32_MAX) ? INT32_MAX : (int)len;
    int slen = (int)sizeof(ss);
    int k = recvfrom((SOCKET)(intptr_t)fd, (char *)buf, n, flags, (struct sockaddr *)&ss, &slen);
    if (k < 0) {
        glo_net_set_last_err(WSAGetLastError());
        return -1;
    }
    if (out_addr20) glo_net_unpack_addr((const struct sockaddr *)&ss, out_addr20);
    return (intptr_t)k;
#else
    int flags = (peek ? MSG_PEEK : 0);
#  if defined(MSG_DONTWAIT)
    if (nonblock) flags |= MSG_DONTWAIT;
#  else
    (void)nonblock;
#  endif
    socklen_t slen = (socklen_t)sizeof(ss);
    ssize_t k;
    do {
        slen = (socklen_t)sizeof(ss);
        k = recvfrom(fd, buf, len, flags, (struct sockaddr *)&ss, &slen);
    } while (k < 0 && errno == EINTR);
    if (k < 0) return -1;
    if (out_addr20) glo_net_unpack_addr((const struct sockaddr *)&ss, out_addr20);
    return (intptr_t)k;
#endif
}

intptr_t glo_abi_net_send_to(int32_t fd, const uint8_t *buf, size_t len, int32_t nonblock, const uint8_t *addr20) {
    struct sockaddr_storage ss;
    socklen_t slen = glo_net_pack_addr(addr20, &ss);
#if defined(_WIN32)
    (void)nonblock;
    int n = (len > (size_t)INT32_MAX) ? INT32_MAX : (int)len;
    int k = sendto((SOCKET)(intptr_t)fd, (const char *)buf, n, 0, (const struct sockaddr *)&ss, (int)slen);
    if (k < 0) {
        glo_net_set_last_err(WSAGetLastError());
        return -1;
    }
    return (intptr_t)k;
#else
    int flags = 0;
#  if defined(MSG_NOSIGNAL)
    flags |= MSG_NOSIGNAL;
#  endif
#  if defined(MSG_DONTWAIT)
    if (nonblock) flags |= MSG_DONTWAIT;
#  else
    (void)nonblock;
#  endif
    ssize_t k;
    do {
        k = sendto(fd, buf, len, flags, (const struct sockaddr *)&ss, slen);
    } while (k < 0 && errno == EINTR);
    return (intptr_t)k;
#endif
}

int32_t glo_abi_net_shutdown(int32_t fd, int32_t how) {
#if defined(_WIN32)
    int h = (how == 0) ? SD_RECEIVE : ((how == 1) ? SD_SEND : SD_BOTH);
    if (shutdown((SOCKET)(intptr_t)fd, h) != 0) {
        glo_net_set_last_err(WSAGetLastError());
        return -1;
    }
    return 0;
#else
    int h = (how == 0) ? SHUT_RD : ((how == 1) ? SHUT_WR : SHUT_RDWR);
    return (shutdown(fd, h) < 0) ? -1 : 0;
#endif
}

int32_t glo_abi_net_addr(int32_t fd, int32_t peer, uint8_t *out_addr20) {
    struct sockaddr_storage ss;
#if defined(_WIN32)
    int slen = (int)sizeof(ss);
    SOCKET s = (SOCKET)(intptr_t)fd;
    int r = peer ? getpeername(s, (struct sockaddr *)&ss, &slen)
                 : getsockname(s, (struct sockaddr *)&ss, &slen);
    if (r != 0) {
        glo_net_set_last_err(WSAGetLastError());
        return -1;
    }
    if (out_addr20) glo_net_unpack_addr((const struct sockaddr *)&ss, out_addr20);
    return 0;
#else
    socklen_t slen = (socklen_t)sizeof(ss);
    int r = peer ? getpeername(fd, (struct sockaddr *)&ss, &slen)
                 : getsockname(fd, (struct sockaddr *)&ss, &slen);
    if (r < 0) return -1;
    if (out_addr20) glo_net_unpack_addr((const struct sockaddr *)&ss, out_addr20);
    return 0;
#endif
}

int32_t glo_abi_net_set_option(int32_t fd, int32_t opt, int64_t val1, int64_t val2) {
#if defined(_WIN32)
    SOCKET s = (SOCKET)(intptr_t)fd;
    int r = 0;
    if (opt == 1) { /* NoDelay */
        int v = val1 ? 1 : 0;
        r = setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char *)&v, (int)sizeof(v));
    } else if (opt == 2) { /* Broadcast */
        int v = val1 ? 1 : 0;
        r = setsockopt(s, SOL_SOCKET, SO_BROADCAST, (const char *)&v, (int)sizeof(v));
    } else if (opt == 3) { /* Ttl */
        struct sockaddr_storage ss;
        int slen = (int)sizeof(ss);
        int v = (int)val1;
        if (getsockname(s, (struct sockaddr *)&ss, &slen) == 0 && ss.ss_family == AF_INET6) {
            r = setsockopt(s, IPPROTO_IPV6, IPV6_UNICAST_HOPS, (const char *)&v, (int)sizeof(v));
        } else {
            r = setsockopt(s, IPPROTO_IP, IP_TTL, (const char *)&v, (int)sizeof(v));
        }
    } else if (opt == 4 || opt == 5) { /* ReadTimeout / WriteTimeout */
        DWORD ms = 0;
        if (val1 >= 0) {
            int64_t total = val1 * 1000 + (val2 + 999) / 1000;
            if (total <= 0) total = 1;
            if (total > (int64_t)UINT32_MAX) total = (int64_t)UINT32_MAX;
            ms = (DWORD)total;
        }
        r = setsockopt(s, SOL_SOCKET, (opt == 4) ? SO_RCVTIMEO : SO_SNDTIMEO, (const char *)&ms, (int)sizeof(ms));
    } else {
        errno = EINVAL;
        return -1;
    }
    if (r != 0) {
        glo_net_set_last_err(WSAGetLastError());
        return -1;
    }
    return 0;
#else
    int r = 0;
    if (opt == 1) { /* NoDelay */
        int v = val1 ? 1 : 0;
        r = setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &v, sizeof(v));
    } else if (opt == 2) { /* Broadcast */
        int v = val1 ? 1 : 0;
        r = setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &v, sizeof(v));
    } else if (opt == 3) { /* Ttl */
        struct sockaddr_storage ss;
        socklen_t slen = (socklen_t)sizeof(ss);
        int v = (int)val1;
        if (getsockname(fd, (struct sockaddr *)&ss, &slen) == 0 && ss.ss_family == AF_INET6) {
            r = setsockopt(fd, IPPROTO_IPV6, IPV6_UNICAST_HOPS, &v, sizeof(v));
        } else {
            r = setsockopt(fd, IPPROTO_IP, IP_TTL, &v, sizeof(v));
        }
    } else if (opt == 4 || opt == 5) { /* ReadTimeout / WriteTimeout */
        struct timeval tv;
        if (val1 < 0) {
            tv.tv_sec = 0;
            tv.tv_usec = 0;
        } else {
            tv.tv_sec = (time_t)val1;
            tv.tv_usec = (suseconds_t)((val1 == 0 && val2 == 0) ? 1 : val2);
        }
        r = setsockopt(fd, SOL_SOCKET, (opt == 4) ? SO_RCVTIMEO : SO_SNDTIMEO, &tv, sizeof(tv));
    } else {
        errno = EINVAL;
        return -1;
    }
    return (r < 0) ? -1 : 0;
#endif
}

int32_t glo_abi_net_resolve(const char *host, uint16_t port, uint8_t **out_addrs, size_t *out_count) {
    if (!host || !out_addrs || !out_count) { errno = EINVAL; return -1; }
    *out_addrs = NULL;
    *out_count = 0;
    if (glo_net_ensure_init() < 0) { errno = EIO; return -1; }

    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_socktype = SOCK_STREAM;
    struct addrinfo *res = NULL;
    int rc = getaddrinfo(host, NULL, &hints, &res);
    if (rc != 0) {
#if defined(_WIN32)
        return glo_net_set_last_err(rc);
#else
        if (rc == EAI_SYSTEM) return glo_posix_norm_errno(errno);
        return (int32_t)rc;
#endif
    }

    GloBuf b = {NULL, 0, 0};
    size_t count = 0;
    for (struct addrinfo *p = res; p != NULL; p = p->ai_next) {
        if (p->ai_family != AF_INET && p->ai_family != AF_INET6) continue;
        uint8_t a20[20];
        glo_net_unpack_addr(p->ai_addr, a20);
        a20[2] = (uint8_t)(port >> 8);
        a20[3] = (uint8_t)(port & 0xFF);
        if (!glo_buf_push(&b, a20, 20)) {
            free(b.ptr);
            freeaddrinfo(res);
            errno = ENOMEM;
            return ENOMEM;
        }
        count++;
    }
    freeaddrinfo(res);
    if (count == 0) {
        free(b.ptr);
        errno = EINVAL;
        return EINVAL;
    }
    *out_addrs = b.ptr;
    *out_count = count;
    return 0;
}

/* ============================================================================
 * RFC 7301 ALPN wire-format protocol selector callback (OpenSSL-compatible
 * signature, zero OpenSSL header/library dependency in `libglorious_rt.a`).
 * Prefers `"h2"`, falling back to `"http/1.1"`.
 * ============================================================================ */

static int glo_alpn_find(const uint8_t *in, unsigned int inlen, const char *proto, uint8_t plen) {
    unsigned int i = 0;
    while (i < inlen) {
        uint8_t n = in[i];
        if (n == 0 || i + 1U + (unsigned int)n > inlen) return 0;
        if (n == plen && memcmp(in + i + 1U, proto, plen) == 0) return 1;
        i += 1U + (unsigned int)n;
    }
    return 0;
}

static int glo_abi_alpn_select_h2(
    void *ssl,
    const uint8_t **out,
    uint8_t *outlen,
    const uint8_t *in,
    unsigned int inlen,
    void *arg
) {
    (void)ssl;
    (void)arg;
    static const uint8_t H2[2] = { 'h', '2' };
    static const uint8_t H11[8] = { 'h', 't', 't', 'p', '/', '1', '.', '1' };
    if (glo_alpn_find(in, inlen, "h2", 2)) {
        *out = H2;
        *outlen = 2;
        return 0; /* SSL_TLSEXT_ERR_OK */
    }
    if (glo_alpn_find(in, inlen, "http/1.1", 8)) {
        *out = H11;
        *outlen = 8;
        return 0; /* SSL_TLSEXT_ERR_OK */
    }
    return 3; /* SSL_TLSEXT_ERR_NOACK */
}

void *glo_abi_alpn_select_h2_ptr(void) {
    return (void *)(uintptr_t)&glo_abi_alpn_select_h2;
}

/* ============================================================================
 * Cross-platform TLS 1.2/1.3 + ALPN (`h2` / `http/1.1`) shim (`packages/http/tls`)
 *
 * - Windows (`_WIN32`): Native OS SChannel (`secur32.dll` + `crypt32.dll`) loaded
 *   dynamically via `LoadLibraryA` — zero OpenSSL or extra linker flags required.
 * - Linux / macOS: System OpenSSL (`libssl.so.3` / `libssl.so.1.1` / `libssl.so`
 *   / `libssl.dylib`) loaded lazily via `dlopen` — zero link-time `-lssl` needed
 *   in `libglorious_rt.a`.
 * ============================================================================ */

#if defined(_WIN32)

typedef PSecurityFunctionTableA (SEC_ENTRY *GloInitSecIfFn)(void);
typedef HCERTSTORE (WINAPI *GloPfxImportFn)(CRYPT_DATA_BLOB *, LPCWSTR, DWORD);
typedef PCCERT_CONTEXT (WINAPI *GloCertEnumFn)(HCERTSTORE, PCCERT_CONTEXT);
typedef BOOL (WINAPI *GloCertFreeCtxFn)(PCCERT_CONTEXT);
typedef BOOL (WINAPI *GloCertCloseStoreFn)(HCERTSTORE, DWORD);

static INIT_ONCE glo_sspi_once = INIT_ONCE_STATIC_INIT;
static PSecurityFunctionTableA glo_sspi = NULL;
static GloPfxImportFn glo_pfx_import = NULL;
static GloCertEnumFn glo_cert_enum = NULL;
static GloCertFreeCtxFn glo_cert_free_ctx = NULL;
static GloCertCloseStoreFn glo_cert_close_store = NULL;

static BOOL CALLBACK glo_sspi_init_cb(PINIT_ONCE once, PVOID param, PVOID *ctx) {
    (void)once; (void)param; (void)ctx;
    HMODULE sec = LoadLibraryA("secur32.dll");
    if (sec) {
        GloInitSecIfFn init_fn = (GloInitSecIfFn)(uintptr_t)GetProcAddress(sec, "InitSecurityInterfaceA");
        if (init_fn) glo_sspi = init_fn();
    }
    HMODULE crypt = LoadLibraryA("crypt32.dll");
    if (crypt) {
        glo_pfx_import = (GloPfxImportFn)(uintptr_t)GetProcAddress(crypt, "PFXImportCertStore");
        glo_cert_enum = (GloCertEnumFn)(uintptr_t)GetProcAddress(crypt, "CertEnumCertificatesInStore");
        glo_cert_free_ctx = (GloCertFreeCtxFn)(uintptr_t)GetProcAddress(crypt, "CertFreeCertificateContext");
        glo_cert_close_store = (GloCertCloseStoreFn)(uintptr_t)GetProcAddress(crypt, "CertCloseStore");
    }
    return TRUE;
}

static int glo_sspi_ensure(void) {
    InitOnceExecuteOnce(&glo_sspi_once, glo_sspi_init_cb, NULL, NULL);
    return glo_sspi ? 0 : -1;
}

typedef struct {
    int is_server;
    int verify_peer;
    CredHandle cred;
    int has_cred;
    HCERTSTORE store;
    PCCERT_CONTEXT cert;
} GloWinTlsCtx;

typedef struct {
    SOCKET sock;
    CredHandle cred;
    CtxtHandle ctxt;
    int has_ctxt;
    int is_server;
    SecPkgContext_StreamSizes sizes;
    uint8_t *enc_buf;
    size_t enc_len;
    size_t enc_cap;
    uint8_t *dec_buf;
    size_t dec_off;
    size_t dec_len;
    size_t dec_cap;
    char alpn[32];
    size_t alpn_len;
} GloWinTlsStream;

static int glo_win_send_all(SOCKET s, const uint8_t *buf, size_t len) {
    size_t off = 0;
    while (off < len) {
        int chunk = (len - off > (size_t)INT32_MAX) ? INT32_MAX : (int)(len - off);
        int k = send(s, (const char *)(buf + off), chunk, 0);
        if (k <= 0) return -1;
        off += (size_t)k;
    }
    return 0;
}

static int glo_win_buf_grow(uint8_t **ptr, size_t *cap, size_t need) {
    if (need <= *cap) return 1;
    size_t ncap = (*cap) ? (*cap) * 2 : 16384;
    while (ncap < need) ncap *= 2;
    uint8_t *np = (uint8_t *)realloc(*ptr, ncap);
    if (!np) return 0;
    *ptr = np;
    *cap = ncap;
    return 1;
}

static void glo_win_query_alpn(GloWinTlsStream *st) {
    st->alpn[0] = '\0';
    st->alpn_len = 0;
    typedef struct {
        DWORD ProtoNegoStatus;
        DWORD ProtoNegoExt;
        BYTE ProtocolIdSize;
        BYTE ProtocolId[255];
    } GloSecAp;
    GloSecAp ap;
    memset(&ap, 0, sizeof(ap));
    if (glo_sspi->QueryContextAttributesA(&st->ctxt, SECPKG_ATTR_APPLICATION_PROTOCOL, &ap) == SEC_E_OK) {
        if (ap.ProtoNegoStatus == 1 && ap.ProtocolIdSize > 0 && ap.ProtocolIdSize < sizeof(st->alpn)) {
            memcpy(st->alpn, ap.ProtocolId, ap.ProtocolIdSize);
            st->alpn[ap.ProtocolIdSize] = '\0';
            st->alpn_len = (size_t)ap.ProtocolIdSize;
        }
    }
}

void *glo_abi_tls_client_ctx(int32_t verify_peer) {
    if (glo_sspi_ensure() < 0) return NULL;
    GloWinTlsCtx *c = (GloWinTlsCtx *)calloc(1, sizeof(GloWinTlsCtx));
    if (!c) return NULL;
    c->is_server = 0;
    c->verify_peer = verify_peer ? 1 : 0;

    SCHANNEL_CRED sc;
    memset(&sc, 0, sizeof(sc));
    sc.dwVersion = SCHANNEL_CRED_VERSION;
    sc.dwFlags = SCH_USE_STRONG_CRYPTO | SCH_CRED_NO_DEFAULT_CREDS;
    if (!verify_peer) {
        sc.dwFlags |= SCH_CRED_MANUAL_CRED_VALIDATION | SCH_CRED_IGNORE_NO_REVOCATION_CHECK | SCH_CRED_IGNORE_REVOCATION_OFFLINE;
    } else {
        sc.dwFlags |= SCH_CRED_AUTO_CRED_VALIDATION;
    }

    TimeStamp ts;
    SECURITY_STATUS ss = glo_sspi->AcquireCredentialsHandleA(
        NULL,
        (SEC_CHAR *)UNISP_NAME_A,
        SECPKG_CRED_OUTBOUND,
        NULL,
        &sc,
        NULL,
        NULL,
        &c->cred,
        &ts
    );
    if (ss != SEC_E_OK) {
        free(c);
        return NULL;
    }
    c->has_cred = 1;
    return (void *)c;
}

void *glo_abi_tls_server_ctx(const char *cert_path, const char *key_path) {
    (void)key_path;
    if (glo_sspi_ensure() < 0 || !cert_path || !glo_pfx_import || !glo_cert_enum) return NULL;
    /* On Windows SChannel, `cert_path` may be a PKCS#12 (.pfx/.p12) file (empty password). */
    FILE *fp = fopen(cert_path, "rb");
    if (!fp) return NULL;
    fseek(fp, 0, SEEK_END);
    long fsz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    if (fsz <= 0 || fsz > 10 * 1024 * 1024) { fclose(fp); return NULL; }
    uint8_t *raw = (uint8_t *)malloc((size_t)fsz);
    if (!raw) { fclose(fp); return NULL; }
    if (fread(raw, 1, (size_t)fsz, fp) != (size_t)fsz) { free(raw); fclose(fp); return NULL; }
    fclose(fp);

    CRYPT_DATA_BLOB blob;
    blob.cbData = (DWORD)fsz;
    blob.pbData = raw;
    HCERTSTORE store = glo_pfx_import(&blob, L"", 0);
    free(raw);
    if (!store) return NULL;

    PCCERT_CONTEXT cert = glo_cert_enum(store, NULL);
    if (!cert) {
        if (glo_cert_close_store) glo_cert_close_store(store, 0);
        return NULL;
    }

    GloWinTlsCtx *c = (GloWinTlsCtx *)calloc(1, sizeof(GloWinTlsCtx));
    if (!c) {
        if (glo_cert_free_ctx) glo_cert_free_ctx(cert);
        if (glo_cert_close_store) glo_cert_close_store(store, 0);
        return NULL;
    }
    c->is_server = 1;
    c->store = store;
    c->cert = cert;

    SCHANNEL_CRED sc;
    memset(&sc, 0, sizeof(sc));
    sc.dwVersion = SCHANNEL_CRED_VERSION;
    sc.cCreds = 1;
    sc.paCred = &c->cert;
    sc.dwFlags = SCH_USE_STRONG_CRYPTO;

    TimeStamp ts;
    SECURITY_STATUS ss = glo_sspi->AcquireCredentialsHandleA(
        NULL,
        (SEC_CHAR *)UNISP_NAME_A,
        SECPKG_CRED_INBOUND,
        NULL,
        &sc,
        NULL,
        NULL,
        &c->cred,
        &ts
    );
    if (ss != SEC_E_OK) {
        if (glo_cert_free_ctx) glo_cert_free_ctx(c->cert);
        if (glo_cert_close_store) glo_cert_close_store(c->store, 0);
        free(c);
        return NULL;
    }
    c->has_cred = 1;
    return (void *)c;
}

void glo_abi_tls_ctx_free(void *ctx) {
    GloWinTlsCtx *c = (GloWinTlsCtx *)ctx;
    if (!c) return;
    if (c->has_cred && glo_sspi) glo_sspi->FreeCredentialsHandle(&c->cred);
    if (c->cert && glo_cert_free_ctx) glo_cert_free_ctx(c->cert);
    if (c->store && glo_cert_close_store) glo_cert_close_store(c->store, 0);
    free(c);
}

static void glo_win_build_alpn_ext(uint8_t out[22]) {
    /* ProtocolListsSize = 18 (4 + 2 + 12) */
    uint32_t total = 18;
    uint32_t ext_type = 2; /* SecApplicationProtocolNegotiationExt_ALPN */
    uint16_t list_len = 12;
    static const uint8_t protos[12] = { 2, 'h', '2', 8, 'h', 't', 't', 'p', '/', '1', '.', '1' };
    memcpy(out, &total, 4);
    memcpy(out + 4, &ext_type, 4);
    memcpy(out + 8, &list_len, 2);
    memcpy(out + 10, protos, 12);
}

void *glo_abi_tls_connect_fd(void *ctx, int32_t fd, const char *host, int32_t verify_host) {
    GloWinTlsCtx *c = (GloWinTlsCtx *)ctx;
    if (!c || !glo_sspi || fd < 0) return NULL;
    SOCKET s = (SOCKET)(intptr_t)fd;
    GloWinTlsStream *st = (GloWinTlsStream *)calloc(1, sizeof(GloWinTlsStream));
    if (!st) { closesocket(s); return NULL; }
    st->sock = s;
    st->cred = c->cred;
    st->is_server = 0;

    DWORD flags = ISC_REQ_SEQUENCE_DETECT | ISC_REQ_REPLAY_DETECT | ISC_REQ_CONFIDENTIALITY |
                  ISC_REQ_ALLOCATE_MEMORY | ISC_REQ_STREAM;
    if (!verify_host || !c->verify_peer) {
        flags |= ISC_REQ_MANUAL_CRED_VALIDATION;
    }

    uint8_t alpn_buf[22];
    glo_win_build_alpn_ext(alpn_buf);
    SecBuffer in_init_buf;
    in_init_buf.BufferType = SECBUFFER_APPLICATION_PROTOCOLS;
    in_init_buf.cbBuffer = (unsigned long)sizeof(alpn_buf);
    in_init_buf.pvBuffer = alpn_buf;
    SecBufferDesc in_init_desc = { SECBUFFER_VERSION, 1, &in_init_buf };

    SecBuffer out_buf = { 0, SECBUFFER_TOKEN, NULL };
    SecBufferDesc out_desc = { SECBUFFER_VERSION, 1, &out_buf };
    DWORD out_flags = 0;
    TimeStamp ts;

    SECURITY_STATUS ss = glo_sspi->InitializeSecurityContextA(
        &st->cred,
        NULL,
        (SEC_CHAR *)(host ? host : ""),
        flags,
        0,
        0,
        &in_init_desc,
        0,
        &st->ctxt,
        &out_desc,
        &out_flags,
        &ts
    );
    if (ss != SEC_I_CONTINUE_NEEDED && ss != SEC_E_OK) {
        if (out_buf.pvBuffer) glo_sspi->FreeContextBuffer(out_buf.pvBuffer);
        closesocket(s);
        free(st);
        return NULL;
    }
    st->has_ctxt = 1;
    if (out_buf.cbBuffer > 0 && out_buf.pvBuffer) {
        int sr = glo_win_send_all(s, (const uint8_t *)out_buf.pvBuffer, out_buf.cbBuffer);
        glo_sspi->FreeContextBuffer(out_buf.pvBuffer);
        if (sr < 0) goto fail;
    }

    while (ss == SEC_I_CONTINUE_NEEDED || ss == SEC_E_INCOMPLETE_MESSAGE || ss == SEC_I_INCOMPLETE_CREDENTIALS) {
        if (st->enc_len == 0 || ss == SEC_E_INCOMPLETE_MESSAGE) {
            if (!glo_win_buf_grow(&st->enc_buf, &st->enc_cap, st->enc_len + 16384)) goto fail;
            int k = recv(s, (char *)(st->enc_buf + st->enc_len), (int)(st->enc_cap - st->enc_len), 0);
            if (k <= 0) goto fail;
            st->enc_len += (size_t)k;
        }
        SecBuffer in_bufs[2];
        in_bufs[0].pvBuffer = st->enc_buf;
        in_bufs[0].cbBuffer = (unsigned long)st->enc_len;
        in_bufs[0].BufferType = SECBUFFER_TOKEN;
        in_bufs[1].pvBuffer = NULL;
        in_bufs[1].cbBuffer = 0;
        in_bufs[1].BufferType = SECBUFFER_EMPTY;
        SecBufferDesc in_desc = { SECBUFFER_VERSION, 2, in_bufs };

        out_buf.pvBuffer = NULL;
        out_buf.cbBuffer = 0;
        out_buf.BufferType = SECBUFFER_TOKEN;
        out_desc.cBuffers = 1;
        out_desc.pBuffers = &out_buf;

        ss = glo_sspi->InitializeSecurityContextA(
            &st->cred,
            &st->ctxt,
            (SEC_CHAR *)(host ? host : ""),
            flags,
            0,
            0,
            &in_desc,
            0,
            NULL,
            &out_desc,
            &out_flags,
            &ts
        );
        if (ss == SEC_E_OK || ss == SEC_I_CONTINUE_NEEDED || ss == SEC_I_INCOMPLETE_CREDENTIALS) {
            if (out_buf.cbBuffer > 0 && out_buf.pvBuffer) {
                int sr = glo_win_send_all(s, (const uint8_t *)out_buf.pvBuffer, out_buf.cbBuffer);
                glo_sspi->FreeContextBuffer(out_buf.pvBuffer);
                if (sr < 0) goto fail;
            }
            if (in_bufs[1].BufferType == SECBUFFER_EXTRA && in_bufs[1].cbBuffer > 0) {
                size_t extra = (size_t)in_bufs[1].cbBuffer;
                memmove(st->enc_buf, st->enc_buf + (st->enc_len - extra), extra);
                st->enc_len = extra;
            } else {
                st->enc_len = 0;
            }
        } else if (ss == SEC_E_INCOMPLETE_MESSAGE) {
            if (out_buf.pvBuffer) glo_sspi->FreeContextBuffer(out_buf.pvBuffer);
            continue;
        } else {
            if (out_buf.pvBuffer) glo_sspi->FreeContextBuffer(out_buf.pvBuffer);
            goto fail;
        }
    }

    if (ss != SEC_E_OK) goto fail;
    if (glo_sspi->QueryContextAttributesA(&st->ctxt, SECPKG_ATTR_STREAM_SIZES, &st->sizes) != SEC_E_OK) goto fail;
    glo_win_query_alpn(st);
    return (void *)st;

fail:
    if (st->has_ctxt) glo_sspi->DeleteSecurityContext(&st->ctxt);
    closesocket(s);
    free(st->enc_buf);
    free(st->dec_buf);
    free(st);
    return NULL;
}

void *glo_abi_tls_accept_fd(void *ctx, int32_t fd) {
    GloWinTlsCtx *c = (GloWinTlsCtx *)ctx;
    if (!c || !glo_sspi || fd < 0) return NULL;
    SOCKET s = (SOCKET)(intptr_t)fd;
    GloWinTlsStream *st = (GloWinTlsStream *)calloc(1, sizeof(GloWinTlsStream));
    if (!st) { closesocket(s); return NULL; }
    st->sock = s;
    st->cred = c->cred;
    st->is_server = 1;

    DWORD flags = ASC_REQ_SEQUENCE_DETECT | ASC_REQ_REPLAY_DETECT | ASC_REQ_CONFIDENTIALITY |
                  ASC_REQ_ALLOCATE_MEMORY | ASC_REQ_STREAM;
    SECURITY_STATUS ss = SEC_I_CONTINUE_NEEDED;
    int first = 1;

    while (ss == SEC_I_CONTINUE_NEEDED || ss == SEC_E_INCOMPLETE_MESSAGE) {
        if (st->enc_len == 0 || ss == SEC_E_INCOMPLETE_MESSAGE) {
            if (!glo_win_buf_grow(&st->enc_buf, &st->enc_cap, st->enc_len + 16384)) goto fail;
            int k = recv(s, (char *)(st->enc_buf + st->enc_len), (int)(st->enc_cap - st->enc_len), 0);
            if (k <= 0) goto fail;
            st->enc_len += (size_t)k;
        }
        SecBuffer in_bufs[2];
        in_bufs[0].pvBuffer = st->enc_buf;
        in_bufs[0].cbBuffer = (unsigned long)st->enc_len;
        in_bufs[0].BufferType = SECBUFFER_TOKEN;
        in_bufs[1].pvBuffer = NULL;
        in_bufs[1].cbBuffer = 0;
        in_bufs[1].BufferType = SECBUFFER_EMPTY;
        SecBufferDesc in_desc = { SECBUFFER_VERSION, 2, in_bufs };

        SecBuffer out_buf = { 0, SECBUFFER_TOKEN, NULL };
        SecBufferDesc out_desc = { SECBUFFER_VERSION, 1, &out_buf };
        DWORD out_flags = 0;
        TimeStamp ts;

        ss = glo_sspi->AcceptSecurityContext(
            &st->cred,
            first ? NULL : &st->ctxt,
            &in_desc,
            flags,
            0,
            &st->ctxt,
            &out_desc,
            &out_flags,
            &ts
        );
        if (first && (ss == SEC_E_OK || ss == SEC_I_CONTINUE_NEEDED)) {
            st->has_ctxt = 1;
            first = 0;
        }
        if (ss == SEC_E_OK || ss == SEC_I_CONTINUE_NEEDED) {
            if (out_buf.cbBuffer > 0 && out_buf.pvBuffer) {
                int sr = glo_win_send_all(s, (const uint8_t *)out_buf.pvBuffer, out_buf.cbBuffer);
                glo_sspi->FreeContextBuffer(out_buf.pvBuffer);
                if (sr < 0) goto fail;
            }
            if (in_bufs[1].BufferType == SECBUFFER_EXTRA && in_bufs[1].cbBuffer > 0) {
                size_t extra = (size_t)in_bufs[1].cbBuffer;
                memmove(st->enc_buf, st->enc_buf + (st->enc_len - extra), extra);
                st->enc_len = extra;
            } else {
                st->enc_len = 0;
            }
        } else if (ss == SEC_E_INCOMPLETE_MESSAGE) {
            if (out_buf.pvBuffer) glo_sspi->FreeContextBuffer(out_buf.pvBuffer);
            continue;
        } else {
            if (out_buf.pvBuffer) glo_sspi->FreeContextBuffer(out_buf.pvBuffer);
            goto fail;
        }
    }

    if (ss != SEC_E_OK) goto fail;
    if (glo_sspi->QueryContextAttributesA(&st->ctxt, SECPKG_ATTR_STREAM_SIZES, &st->sizes) != SEC_E_OK) goto fail;
    glo_win_query_alpn(st);
    return (void *)st;

fail:
    if (st->has_ctxt) glo_sspi->DeleteSecurityContext(&st->ctxt);
    closesocket(s);
    free(st->enc_buf);
    free(st->dec_buf);
    free(st);
    return NULL;
}

int32_t glo_abi_tls_alpn(void *stream, char *out_buf, size_t out_cap) {
    GloWinTlsStream *st = (GloWinTlsStream *)stream;
    if (!st || !out_buf || out_cap == 0) return 0;
    size_t n = st->alpn_len;
    if (n >= out_cap) n = out_cap - 1;
    if (n > 0) memcpy(out_buf, st->alpn, n);
    out_buf[n] = '\0';
    return (int32_t)n;
}

int32_t glo_abi_tls_read(void *stream, uint8_t *buf, size_t max_bytes) {
    GloWinTlsStream *st = (GloWinTlsStream *)stream;
    if (!st || !buf || max_bytes == 0) return -1;

    while (st->dec_off == st->dec_len) {
        st->dec_off = 0;
        st->dec_len = 0;

        if (st->enc_len == 0) {
            if (!glo_win_buf_grow(&st->enc_buf, &st->enc_cap, 16384)) return -1;
            int k = recv(st->sock, (char *)st->enc_buf, (int)st->enc_cap, 0);
            if (k == 0) return 0;
            if (k < 0) return -1;
            st->enc_len = (size_t)k;
        }

        SecBuffer bufs[4];
        memset(bufs, 0, sizeof(bufs));
        bufs[0].pvBuffer = st->enc_buf;
        bufs[0].cbBuffer = (unsigned long)st->enc_len;
        bufs[0].BufferType = SECBUFFER_DATA;
        bufs[1].BufferType = SECBUFFER_EMPTY;
        bufs[2].BufferType = SECBUFFER_EMPTY;
        bufs[3].BufferType = SECBUFFER_EMPTY;
        SecBufferDesc desc = { SECBUFFER_VERSION, 4, bufs };

        SECURITY_STATUS ss = glo_sspi->DecryptMessage(&st->ctxt, &desc, 0, NULL);
        if (ss == SEC_E_INCOMPLETE_MESSAGE) {
            if (!glo_win_buf_grow(&st->enc_buf, &st->enc_cap, st->enc_len + 16384)) return -1;
            int k = recv(st->sock, (char *)(st->enc_buf + st->enc_len), (int)(st->enc_cap - st->enc_len), 0);
            if (k <= 0) return (k == 0) ? 0 : -1;
            st->enc_len += (size_t)k;
            continue;
        }
        if (ss == SEC_I_CONTEXT_EXPIRED) {
            return 0;
        }
        if (ss != SEC_E_OK && ss != SEC_I_RENEGOTIATE) {
            return -1;
        }

        SecBuffer *data_b = NULL;
        SecBuffer *extra_b = NULL;
        for (int i = 0; i < 4; i++) {
            if (bufs[i].BufferType == SECBUFFER_DATA && !data_b) data_b = &bufs[i];
            if (bufs[i].BufferType == SECBUFFER_EXTRA && !extra_b) extra_b = &bufs[i];
        }
        if (data_b && data_b->cbBuffer > 0) {
            if (!glo_win_buf_grow(&st->dec_buf, &st->dec_cap, data_b->cbBuffer)) return -1;
            memcpy(st->dec_buf, data_b->pvBuffer, data_b->cbBuffer);
            st->dec_len = (size_t)data_b->cbBuffer;
            st->dec_off = 0;
        }
        if (extra_b && extra_b->cbBuffer > 0) {
            memmove(st->enc_buf, extra_b->pvBuffer, extra_b->cbBuffer);
            st->enc_len = (size_t)extra_b->cbBuffer;
        } else {
            st->enc_len = 0;
        }
    }

    size_t avail = st->dec_len - st->dec_off;
    size_t take = (avail < max_bytes) ? avail : max_bytes;
    memcpy(buf, st->dec_buf + st->dec_off, take);
    st->dec_off += take;
    return (int32_t)take;
}

int32_t glo_abi_tls_write(void *stream, const uint8_t *buf, size_t len) {
    GloWinTlsStream *st = (GloWinTlsStream *)stream;
    if (!st || !buf) return -1;
    if (len == 0) return 0;

    size_t max_msg = st->sizes.cbMaximumMessage ? (size_t)st->sizes.cbMaximumMessage : 16384;
    size_t take = (len < max_msg) ? len : max_msg;
    size_t total = (size_t)st->sizes.cbHeader + take + (size_t)st->sizes.cbTrailer;
    uint8_t *pkt = (uint8_t *)malloc(total);
    if (!pkt) return -1;

    memcpy(pkt + st->sizes.cbHeader, buf, take);
    SecBuffer bufs[4];
    memset(bufs, 0, sizeof(bufs));
    bufs[0].pvBuffer = pkt;
    bufs[0].cbBuffer = st->sizes.cbHeader;
    bufs[0].BufferType = SECBUFFER_STREAM_HEADER;
    bufs[1].pvBuffer = pkt + st->sizes.cbHeader;
    bufs[1].cbBuffer = (unsigned long)take;
    bufs[1].BufferType = SECBUFFER_DATA;
    bufs[2].pvBuffer = pkt + st->sizes.cbHeader + take;
    bufs[2].cbBuffer = st->sizes.cbTrailer;
    bufs[2].BufferType = SECBUFFER_STREAM_TRAILER;
    bufs[3].BufferType = SECBUFFER_EMPTY;
    SecBufferDesc desc = { SECBUFFER_VERSION, 4, bufs };

    SECURITY_STATUS ss = glo_sspi->EncryptMessage(&st->ctxt, 0, &desc, 0);
    if (ss != SEC_E_OK) {
        free(pkt);
        return -1;
    }
    size_t wire_len = (size_t)bufs[0].cbBuffer + (size_t)bufs[1].cbBuffer + (size_t)bufs[2].cbBuffer;
    int sr = glo_win_send_all(st->sock, pkt, wire_len);
    free(pkt);
    return (sr < 0) ? -1 : (int32_t)take;
}

void glo_abi_tls_close(void *stream) {
    GloWinTlsStream *st = (GloWinTlsStream *)stream;
    if (!st) return;
    if (st->has_ctxt && glo_sspi) {
        DWORD shutdown_tok = SCHANNEL_SHUTDOWN;
        SecBuffer sb = { sizeof(shutdown_tok), SECBUFFER_TOKEN, &shutdown_tok };
        SecBufferDesc sbd = { SECBUFFER_VERSION, 1, &sb };
        (void)glo_sspi->ApplyControlToken(&st->ctxt, &sbd);
        glo_sspi->DeleteSecurityContext(&st->ctxt);
    }
    if (st->sock != INVALID_SOCKET) closesocket(st->sock);
    free(st->enc_buf);
    free(st->dec_buf);
    free(st);
}

#else

/* POSIX (Linux / macOS): dynamically load system OpenSSL via `dlopen`. */

typedef struct {
    void *lib;
    void *(*TLS_client_method)(void);
    void *(*TLS_server_method)(void);
    void *(*SSL_CTX_new)(void *);
    void (*SSL_CTX_free)(void *);
    int (*SSL_CTX_set_default_verify_paths)(void *);
    void (*SSL_CTX_set_verify)(void *, int, void *);
    int (*SSL_CTX_set_alpn_protos)(void *, const uint8_t *, unsigned int);
    void (*SSL_CTX_set_alpn_select_cb)(void *, void *, void *);
    int (*SSL_CTX_use_certificate_file)(void *, const char *, int);
    int (*SSL_CTX_use_PrivateKey_file)(void *, const char *, int);
    void *(*SSL_new)(void *);
    void (*SSL_free)(void *);
    int (*SSL_set_fd)(void *, int);
    long (*SSL_ctrl)(void *, int, long, void *);
    int (*SSL_set1_host)(void *, const char *);
    int (*SSL_connect)(void *);
    int (*SSL_accept)(void *);
    int (*SSL_read)(void *, void *, int);
    int (*SSL_write)(void *, const void *, int);
    int (*SSL_shutdown)(void *);
    void (*SSL_get0_alpn_selected)(void *, const uint8_t **, unsigned int *);
} GloOpenSslApi;

static pthread_once_t glo_ossl_once = PTHREAD_ONCE_INIT;
static GloOpenSslApi glo_ossl;
static int glo_ossl_ok = 0;

static void glo_ossl_init(void) {
    memset(&glo_ossl, 0, sizeof(glo_ossl));
    static const char *const NAMES[] = {
#if defined(__APPLE__)
        "libssl.3.dylib", "libssl.1.1.dylib", "libssl.dylib",
#else
        "libssl.so.3", "libssl.so.1.1", "libssl.so",
#endif
        NULL
    };
    void *h = NULL;
    for (int i = 0; NAMES[i] != NULL; i++) {
        h = dlopen(NAMES[i], RTLD_NOW | RTLD_LOCAL);
        if (h) break;
    }
    if (!h) return;
    glo_ossl.lib = h;
    *(void **)(&glo_ossl.TLS_client_method) = dlsym(h, "TLS_client_method");
    *(void **)(&glo_ossl.TLS_server_method) = dlsym(h, "TLS_server_method");
    *(void **)(&glo_ossl.SSL_CTX_new) = dlsym(h, "SSL_CTX_new");
    *(void **)(&glo_ossl.SSL_CTX_free) = dlsym(h, "SSL_CTX_free");
    *(void **)(&glo_ossl.SSL_CTX_set_default_verify_paths) = dlsym(h, "SSL_CTX_set_default_verify_paths");
    *(void **)(&glo_ossl.SSL_CTX_set_verify) = dlsym(h, "SSL_CTX_set_verify");
    *(void **)(&glo_ossl.SSL_CTX_set_alpn_protos) = dlsym(h, "SSL_CTX_set_alpn_protos");
    *(void **)(&glo_ossl.SSL_CTX_set_alpn_select_cb) = dlsym(h, "SSL_CTX_set_alpn_select_cb");
    *(void **)(&glo_ossl.SSL_CTX_use_certificate_file) = dlsym(h, "SSL_CTX_use_certificate_file");
    *(void **)(&glo_ossl.SSL_CTX_use_PrivateKey_file) = dlsym(h, "SSL_CTX_use_PrivateKey_file");
    *(void **)(&glo_ossl.SSL_new) = dlsym(h, "SSL_new");
    *(void **)(&glo_ossl.SSL_free) = dlsym(h, "SSL_free");
    *(void **)(&glo_ossl.SSL_set_fd) = dlsym(h, "SSL_set_fd");
    *(void **)(&glo_ossl.SSL_ctrl) = dlsym(h, "SSL_ctrl");
    *(void **)(&glo_ossl.SSL_set1_host) = dlsym(h, "SSL_set1_host");
    *(void **)(&glo_ossl.SSL_connect) = dlsym(h, "SSL_connect");
    *(void **)(&glo_ossl.SSL_accept) = dlsym(h, "SSL_accept");
    *(void **)(&glo_ossl.SSL_read) = dlsym(h, "SSL_read");
    *(void **)(&glo_ossl.SSL_write) = dlsym(h, "SSL_write");
    *(void **)(&glo_ossl.SSL_shutdown) = dlsym(h, "SSL_shutdown");
    *(void **)(&glo_ossl.SSL_get0_alpn_selected) = dlsym(h, "SSL_get0_alpn_selected");
    if (glo_ossl.TLS_client_method && glo_ossl.SSL_CTX_new && glo_ossl.SSL_new &&
        glo_ossl.SSL_connect && glo_ossl.SSL_accept && glo_ossl.SSL_read && glo_ossl.SSL_write) {
        glo_ossl_ok = 1;
    }
}

static int glo_ossl_ensure(void) {
    (void)pthread_once(&glo_ossl_once, glo_ossl_init);
    return glo_ossl_ok ? 0 : -1;
}

typedef struct {
    void *ssl;
    int32_t fd;
} GloPosixTlsStream;

void *glo_abi_tls_client_ctx(int32_t verify_peer) {
    if (glo_ossl_ensure() < 0) return NULL;
    void *ctx = glo_ossl.SSL_CTX_new(glo_ossl.TLS_client_method());
    if (!ctx) return NULL;
    if (glo_ossl.SSL_CTX_set_default_verify_paths) (void)glo_ossl.SSL_CTX_set_default_verify_paths(ctx);
    if (glo_ossl.SSL_CTX_set_verify) glo_ossl.SSL_CTX_set_verify(ctx, verify_peer ? 1 : 0, NULL);
    static const uint8_t ALPN[12] = { 2, 'h', '2', 8, 'h', 't', 't', 'p', '/', '1', '.', '1' };
    if (glo_ossl.SSL_CTX_set_alpn_protos) (void)glo_ossl.SSL_CTX_set_alpn_protos(ctx, ALPN, 12);
    return ctx;
}

void *glo_abi_tls_server_ctx(const char *cert_pem_path, const char *key_pem_path) {
    if (glo_ossl_ensure() < 0 || !cert_pem_path || !key_pem_path) return NULL;
    void *ctx = glo_ossl.SSL_CTX_new(glo_ossl.TLS_server_method());
    if (!ctx) return NULL;
    if (glo_ossl.SSL_CTX_use_certificate_file(ctx, cert_pem_path, 1) != 1 ||
        glo_ossl.SSL_CTX_use_PrivateKey_file(ctx, key_pem_path, 1) != 1) {
        glo_ossl.SSL_CTX_free(ctx);
        return NULL;
    }
    if (glo_ossl.SSL_CTX_set_alpn_select_cb) {
        glo_ossl.SSL_CTX_set_alpn_select_cb(ctx, glo_abi_alpn_select_h2_ptr(), NULL);
    }
    return ctx;
}

void glo_abi_tls_ctx_free(void *ctx) {
    if (ctx && glo_ossl_ok && glo_ossl.SSL_CTX_free) glo_ossl.SSL_CTX_free(ctx);
}

void *glo_abi_tls_connect_fd(void *ctx, int32_t fd, const char *host, int32_t verify_host) {
    if (!ctx || !glo_ossl_ok || fd < 0) return NULL;
    void *ssl = glo_ossl.SSL_new(ctx);
    if (!ssl) { close(fd); return NULL; }
    (void)glo_ossl.SSL_set_fd(ssl, fd);
    if (host && host[0] != '\0') {
        if (glo_ossl.SSL_ctrl) (void)glo_ossl.SSL_ctrl(ssl, 55, 0, (void *)host); /* SNI */
        if (verify_host && glo_ossl.SSL_set1_host) (void)glo_ossl.SSL_set1_host(ssl, host);
    }
    if (glo_ossl.SSL_connect(ssl) != 1) {
        glo_ossl.SSL_free(ssl);
        close(fd);
        return NULL;
    }
    GloPosixTlsStream *st = (GloPosixTlsStream *)malloc(sizeof(GloPosixTlsStream));
    if (!st) { glo_ossl.SSL_free(ssl); close(fd); return NULL; }
    st->ssl = ssl;
    st->fd = fd;
    return (void *)st;
}

void *glo_abi_tls_accept_fd(void *ctx, int32_t fd) {
    if (!ctx || !glo_ossl_ok || fd < 0) return NULL;
    void *ssl = glo_ossl.SSL_new(ctx);
    if (!ssl) { close(fd); return NULL; }
    (void)glo_ossl.SSL_set_fd(ssl, fd);
    if (glo_ossl.SSL_accept(ssl) != 1) {
        glo_ossl.SSL_free(ssl);
        close(fd);
        return NULL;
    }
    GloPosixTlsStream *st = (GloPosixTlsStream *)malloc(sizeof(GloPosixTlsStream));
    if (!st) { glo_ossl.SSL_free(ssl); close(fd); return NULL; }
    st->ssl = ssl;
    st->fd = fd;
    return (void *)st;
}

int32_t glo_abi_tls_alpn(void *stream, char *out_buf, size_t out_cap) {
    GloPosixTlsStream *st = (GloPosixTlsStream *)stream;
    if (!st || !out_buf || out_cap == 0 || !glo_ossl.SSL_get0_alpn_selected) return 0;
    const uint8_t *p = NULL;
    unsigned int n = 0;
    glo_ossl.SSL_get0_alpn_selected(st->ssl, &p, &n);
    if (!p || n == 0) { out_buf[0] = '\0'; return 0; }
    size_t take = (n >= out_cap) ? (out_cap - 1) : (size_t)n;
    memcpy(out_buf, p, take);
    out_buf[take] = '\0';
    return (int32_t)take;
}

int32_t glo_abi_tls_read(void *stream, uint8_t *buf, size_t max_bytes) {
    GloPosixTlsStream *st = (GloPosixTlsStream *)stream;
    if (!st || !buf || max_bytes == 0) return -1;
    int cap = (max_bytes > 65536) ? 65536 : (int)max_bytes;
    int n = glo_ossl.SSL_read(st->ssl, buf, cap);
    if (n > 0) return (int32_t)n;
    if (n == 0) return 0;
    return -1;
}

int32_t glo_abi_tls_write(void *stream, const uint8_t *buf, size_t len) {
    GloPosixTlsStream *st = (GloPosixTlsStream *)stream;
    if (!st || !buf) return -1;
    if (len == 0) return 0;
    int chunk = (len > 65536) ? 65536 : (int)len;
    int n = glo_ossl.SSL_write(st->ssl, buf, chunk);
    return (n > 0) ? (int32_t)n : -1;
}

void glo_abi_tls_close(void *stream) {
    GloPosixTlsStream *st = (GloPosixTlsStream *)stream;
    if (!st) return;
    if (st->ssl) {
        if (glo_ossl.SSL_shutdown) (void)glo_ossl.SSL_shutdown(st->ssl);
        glo_ossl.SSL_free(st->ssl);
    }
    if (st->fd >= 0) close(st->fd);
    free(st);
}

#endif

/* ============================================================================
 * Lazy-loaded CUDA driver memory shims (`std::gpu_hostcall` & `std::gpu_alloc`).
 *
 * Avoids hard link-time `-lcuda` dependencies so CPU-backed `HostcallServer`,
 * `GpuArena`, and `GpuSlab` binaries compile and run cleanly on machines
 * without an NVIDIA driver installed, while transparently forwarding to the
 * real CUDA driver when `libcuda.so.1` / `nvcuda.dll` is present at runtime.
 * ============================================================================ */

typedef int32_t (*GloCuMemHostAllocFn)(void **, size_t, uint32_t);
typedef int32_t (*GloCuMemFreeHostFn)(void *);
typedef int32_t (*GloCuMemHostGetDevicePtrFn)(uint64_t *, void *, uint32_t);
typedef int32_t (*GloCuMemAllocFn)(uint64_t *, size_t);
typedef int32_t (*GloCuMemFreeFn)(uint64_t);
typedef int32_t (*GloCuMemsetD32Fn)(uint64_t, uint32_t, size_t);
typedef int32_t (*GloCuMemcpyDtoHFn)(void *, uint64_t, size_t);

typedef struct {
    GloCuMemHostAllocFn mem_host_alloc;
    GloCuMemFreeHostFn mem_free_host;
    GloCuMemHostGetDevicePtrFn mem_host_get_device_ptr;
    GloCuMemAllocFn mem_alloc;
    GloCuMemFreeFn mem_free;
    GloCuMemsetD32Fn memset_d32;
    GloCuMemcpyDtoHFn memcpy_dtoh;
} GloCudaHostApi;

static GloCudaHostApi glo_cuda_host;
static int glo_cuda_host_ok = 0;

#if defined(_WIN32)
static INIT_ONCE glo_cuda_host_once = INIT_ONCE_STATIC_INIT;

static BOOL CALLBACK glo_cuda_host_init_cb(PINIT_ONCE once, PVOID param, PVOID *ctx) {
    (void)once; (void)param; (void)ctx;
    HMODULE mod = LoadLibraryA("nvcuda.dll");
    if (!mod) return TRUE;
    glo_cuda_host.mem_host_alloc = (GloCuMemHostAllocFn)(void *)GetProcAddress(mod, "cuMemHostAlloc");
    glo_cuda_host.mem_free_host = (GloCuMemFreeHostFn)(void *)GetProcAddress(mod, "cuMemFreeHost");
    glo_cuda_host.mem_host_get_device_ptr = (GloCuMemHostGetDevicePtrFn)(void *)GetProcAddress(mod, "cuMemHostGetDevicePointer_v2");
    glo_cuda_host.mem_alloc = (GloCuMemAllocFn)(void *)GetProcAddress(mod, "cuMemAlloc_v2");
    glo_cuda_host.mem_free = (GloCuMemFreeFn)(void *)GetProcAddress(mod, "cuMemFree_v2");
    glo_cuda_host.memset_d32 = (GloCuMemsetD32Fn)(void *)GetProcAddress(mod, "cuMemsetD32_v2");
    glo_cuda_host.memcpy_dtoh = (GloCuMemcpyDtoHFn)(void *)GetProcAddress(mod, "cuMemcpyDtoH_v2");
    if (glo_cuda_host.mem_host_alloc && glo_cuda_host.mem_free_host && glo_cuda_host.mem_host_get_device_ptr
        && glo_cuda_host.mem_alloc && glo_cuda_host.mem_free && glo_cuda_host.memset_d32 && glo_cuda_host.memcpy_dtoh) {
        glo_cuda_host_ok = 1;
    }
    return TRUE;
}

static int glo_cuda_host_ensure(void) {
    InitOnceExecuteOnce(&glo_cuda_host_once, glo_cuda_host_init_cb, NULL, NULL);
    return glo_cuda_host_ok;
}
#else
static pthread_once_t glo_cuda_host_once = PTHREAD_ONCE_INIT;

static void glo_cuda_host_init(void) {
    static const char *const NAMES[] = {
        "libcuda.so.1", "libcuda.so", NULL
    };
    void *h = NULL;
    for (int i = 0; NAMES[i] && !h; i++) {
        h = dlopen(NAMES[i], RTLD_LAZY | RTLD_LOCAL);
    }
    if (!h) return;
    glo_cuda_host.mem_host_alloc = (GloCuMemHostAllocFn)dlsym(h, "cuMemHostAlloc");
    glo_cuda_host.mem_free_host = (GloCuMemFreeHostFn)dlsym(h, "cuMemFreeHost");
    glo_cuda_host.mem_host_get_device_ptr = (GloCuMemHostGetDevicePtrFn)dlsym(h, "cuMemHostGetDevicePointer_v2");
    glo_cuda_host.mem_alloc = (GloCuMemAllocFn)dlsym(h, "cuMemAlloc_v2");
    glo_cuda_host.mem_free = (GloCuMemFreeFn)dlsym(h, "cuMemFree_v2");
    glo_cuda_host.memset_d32 = (GloCuMemsetD32Fn)dlsym(h, "cuMemsetD32_v2");
    glo_cuda_host.memcpy_dtoh = (GloCuMemcpyDtoHFn)dlsym(h, "cuMemcpyDtoH_v2");
    if (glo_cuda_host.mem_host_alloc && glo_cuda_host.mem_free_host && glo_cuda_host.mem_host_get_device_ptr
        && glo_cuda_host.mem_alloc && glo_cuda_host.mem_free && glo_cuda_host.memset_d32 && glo_cuda_host.memcpy_dtoh) {
        glo_cuda_host_ok = 1;
    }
}

static int glo_cuda_host_ensure(void) {
    pthread_once(&glo_cuda_host_once, glo_cuda_host_init);
    return glo_cuda_host_ok;
}
#endif

int32_t glo_abi_cu_mem_host_alloc(void **pp, size_t bytesize, uint32_t flags) {
    if (!glo_cuda_host_ensure()) return 100; /* CUDA_ERROR_NO_DEVICE */
    return glo_cuda_host.mem_host_alloc(pp, bytesize, flags);
}

int32_t glo_abi_cu_mem_free_host(void *p) {
    if (!glo_cuda_host_ensure()) return 100; /* CUDA_ERROR_NO_DEVICE */
    return glo_cuda_host.mem_free_host(p);
}

int32_t glo_abi_cu_mem_host_get_device_ptr(uint64_t *pdptr, void *p, uint32_t flags) {
    if (!glo_cuda_host_ensure()) return 100; /* CUDA_ERROR_NO_DEVICE */
    return glo_cuda_host.mem_host_get_device_ptr(pdptr, p, flags);
}

int32_t glo_abi_cu_mem_alloc(uint64_t *dptr, size_t bytesize) {
    if (!glo_cuda_host_ensure()) return 100; /* CUDA_ERROR_NO_DEVICE */
    return glo_cuda_host.mem_alloc(dptr, bytesize);
}

int32_t glo_abi_cu_mem_free(uint64_t dptr) {
    if (!glo_cuda_host_ensure()) return 100; /* CUDA_ERROR_NO_DEVICE */
    return glo_cuda_host.mem_free(dptr);
}

int32_t glo_abi_cu_memset_d32(uint64_t dst, uint32_t ui, size_t n) {
    if (!glo_cuda_host_ensure()) return 100; /* CUDA_ERROR_NO_DEVICE */
    return glo_cuda_host.memset_d32(dst, ui, n);
}

int32_t glo_abi_cu_memcpy_dtoh(void *dst, uint64_t src, size_t bytesize) {
    if (!glo_cuda_host_ensure()) return 100; /* CUDA_ERROR_NO_DEVICE */
    return glo_cuda_host.memcpy_dtoh(dst, src, bytesize);
}

/* ============================================================================
 * Panic diagnostics & cross-platform symbolized stack backtraces
 * ============================================================================ */

#define GLO_BT_MAX_FRAMES 64

static void glo_bt_write_stderr(const char *buf, size_t len) {
    size_t off = 0;
    while (off < len) {
#if defined(_WIN32)
        unsigned int chunk = (len - off > 65536u) ? 65536u : (unsigned int)(len - off);
        int w = _write(2, buf + off, chunk);
        if (w <= 0) break;
        off += (size_t)w;
#else
        ssize_t w = write(2, buf + off, len - off);
        if (w < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (w == 0) break;
        off += (size_t)w;
#endif
    }
}

static void glo_bt_write_cstr(const char *s) {
    if (s) glo_bt_write_stderr(s, strlen(s));
}

#if defined(_WIN32)
static volatile LONG glo_panic_in_progress = 0;
static int glo_panic_enter_guard(void) {
    return InterlockedExchange(&glo_panic_in_progress, 1) == 0;
}
#else
static volatile int glo_panic_in_progress = 0;
static int glo_panic_enter_guard(void) {
    return __atomic_exchange_n(&glo_panic_in_progress, 1, __ATOMIC_SEQ_CST) == 0;
}
#endif

/* 0 = disabled, 1 = default compact trace, 2 = full trace (include runtime frames) */
static int glo_bt_mode(void) {
    const char *v = getenv("GLORIOUS_BACKTRACE");
    if (!v || v[0] == '\0') return 1;
    if (strcmp(v, "0") == 0 || strcmp(v, "off") == 0 || strcmp(v, "OFF") == 0
        || strcmp(v, "false") == 0 || strcmp(v, "FALSE") == 0
        || strcmp(v, "no") == 0 || strcmp(v, "NO") == 0) {
        return 0;
    }
    if (strcmp(v, "full") == 0 || strcmp(v, "FULL") == 0) return 2;
    return 1;
}

static int glo_bt_is_skip_frame(const char *name) {
    if (!name || !name[0]) return 0;
    if (strncmp(name, "prelude::", 9) == 0) name += 9;
    if (strncmp(name, "glo_abi_print_backtrace", 23) == 0) return 1;
    if (strncmp(name, "glo_print_backtrace_impl", 24) == 0) return 1;
    if (strncmp(name, "glo_capture_frames", 18) == 0) return 1;
    if (strncmp(name, "glo_abi_panic", 13) == 0) return 1;
    if (strncmp(name, "glo3_wrong", 10) == 0) return 1;
    if (strncmp(name, "glo3_panic_", 11) == 0) return 1;
    if (strncmp(name, "rt_panic_", 9) == 0) return 1;
    if (strncmp(name, "panic_io::", 10) == 0) return 1;
    if (strcmp(name, "wasm_trap") == 0) return 1;
    if (strcmp(name, "rt_wrong") == 0) return 1;
    if (strcmp(name, "abort") == 0 || strncmp(name, "abort::%", 8) == 0) return 1;
    if (strcmp(name, "abort_at") == 0 || strncmp(name, "abort_at::%", 11) == 0) return 1;
    if (strcmp(name, "slice_index_oob") == 0 || strncmp(name, "slice_index_oob::%", 18) == 0) return 1;
    if (strcmp(name, "slice_index_oob_at") == 0 || strncmp(name, "slice_index_oob_at::%", 21) == 0) return 1;
    if (strcmp(name, "slice_split_oob") == 0 || strncmp(name, "slice_split_oob::%", 18) == 0) return 1;
    if (strcmp(name, "slice_split_oob_at") == 0 || strncmp(name, "slice_split_oob_at::%", 21) == 0) return 1;
    if (strcmp(name, "slice_split_at_loc") == 0 || strncmp(name, "slice_split_at_loc::%", 21) == 0) return 1;
    if (strcmp(name, "result_unwrap_at") == 0 || strncmp(name, "result_unwrap_at::%", 19) == 0) return 1;
    if (strcmp(name, "result_expect_at") == 0 || strncmp(name, "result_expect_at::%", 19) == 0) return 1;
    if (strcmp(name, "result_unwrap_err_at") == 0 || strncmp(name, "result_unwrap_err_at::%", 23) == 0) return 1;
    if (strcmp(name, "result_expect_err_at") == 0 || strncmp(name, "result_expect_err_at::%", 23) == 0) return 1;
    if (strcmp(name, "assert_at") == 0 || strncmp(name, "assert_at::%", 12) == 0) return 1;
    if (strcmp(name, "assert_message_at") == 0 || strncmp(name, "assert_message_at::%", 20) == 0) return 1;
    if (strcmp(name, "vec_oob") == 0 || strncmp(name, "vec_oob::%", 10) == 0) return 1;
    if (strcmp(name, "element_at") == 0 || strncmp(name, "element_at::%", 13) == 0) return 1;
    if (strcmp(name, "place_at") == 0 || strncmp(name, "place_at::%", 11) == 0) return 1;
    if (strcmp(name, "index_set") == 0 || strncmp(name, "index_set::%", 12) == 0) return 1;
    if (strcmp(name, "finish_panic") == 0) return 1;
    return 0;
}

static int glo_bt_is_stop_frame(const char *name) {
    if (!name || !name[0]) return 0;
    if (strcmp(name, "glo3_main_run") == 0) return 1;
    if (strcmp(name, "glo3_main_start") == 0) return 1;
    if (strcmp(name, "glo3_fiber_main") == 0) return 1;
    if (strcmp(name, "glo3_fiber_start") == 0) return 1;
    if (strcmp(name, "glo3_start_thread_entry") == 0) return 1;
    if (strcmp(name, "glo3_os_thread_entry") == 0) return 1;
    if (strcmp(name, "glo3_pool_worker") == 0) return 1;
    if (strcmp(name, "glo3_start") == 0) return 1;
    if (strcmp(name, "__libc_start_main") == 0) return 1;
    if (strcmp(name, "__libc_start_call_main") == 0) return 1;
    if (strcmp(name, "_start") == 0) return 1;
    return 0;
}

#if defined(_WIN32)

typedef struct {
    ULONG SizeOfStruct;
    ULONG TypeIndex;
    ULONG64 Reserved[2];
    ULONG Index;
    ULONG Size;
    ULONG64 ModBase;
    ULONG Flags;
    ULONG64 Value;
    ULONG64 Address;
    ULONG Register;
    ULONG Scope;
    ULONG Tag;
    ULONG NameLen;
    ULONG MaxNameLen;
    char Name[1];
} GloWinSymbolInfo;

typedef struct {
    DWORD SizeOfStruct;
    PVOID Key;
    DWORD LineNumber;
    PCHAR FileName;
    DWORD64 Address;
} GloWinLine64;

typedef DWORD (WINAPI *GloSymSetOptionsFn)(DWORD);
typedef BOOL (WINAPI *GloSymInitializeFn)(HANDLE, PCSTR, BOOL);
typedef BOOL (WINAPI *GloSymFromAddrFn)(HANDLE, DWORD64, PDWORD64, GloWinSymbolInfo *);
typedef BOOL (WINAPI *GloSymGetLineFromAddr64Fn)(HANDLE, DWORD64, PDWORD, GloWinLine64 *);

static void glo_print_backtrace_impl(void *fallback_pc) {
    (void)fallback_pc;
    int mode = glo_bt_mode();
    if (mode == 0) return;

    void *pcs[GLO_BT_MAX_FRAMES];
    USHORT n = CaptureStackBackTrace(0, GLO_BT_MAX_FRAMES, pcs, NULL);
    if (n == 0) return;

    HMODULE dbg = LoadLibraryA("dbghelp.dll");
    GloSymSetOptionsFn p_set_opts = NULL;
    GloSymInitializeFn p_init = NULL;
    GloSymFromAddrFn p_from_addr = NULL;
    GloSymGetLineFromAddr64Fn p_get_line = NULL;
    HANDLE proc = GetCurrentProcess();
    int sym_ok = 0;

    if (dbg) {
        p_set_opts = (GloSymSetOptionsFn)(void *)GetProcAddress(dbg, "SymSetOptions");
        p_init = (GloSymInitializeFn)(void *)GetProcAddress(dbg, "SymInitialize");
        p_from_addr = (GloSymFromAddrFn)(void *)GetProcAddress(dbg, "SymFromAddr");
        p_get_line = (GloSymGetLineFromAddr64Fn)(void *)GetProcAddress(dbg, "SymGetLineFromAddr64");
        if (p_set_opts) p_set_opts(0x00000010u /* SYMOPT_LOAD_LINES */ | 0x00000002u /* SYMOPT_UNDNAME */);
        if (p_init && p_from_addr && p_init(proc, NULL, TRUE)) {
            sym_ok = 1;
        }
    }

    glo_bt_write_cstr("stack backtrace:\n");
    int printed = 0;
    int saw_loc = 0;
    int skipping_top = (mode != 2);

    for (USHORT i = 0; i < n; i++) {
        uintptr_t raw_pc = (uintptr_t)pcs[i];
        uintptr_t lookup_pc = (i > 0 && raw_pc > 0) ? (raw_pc - 1) : raw_pc;
        char sym_buf[sizeof(GloWinSymbolInfo) + 256];
        memset(sym_buf, 0, sizeof(sym_buf));
        GloWinSymbolInfo *si = (GloWinSymbolInfo *)sym_buf;
        si->SizeOfStruct = sizeof(GloWinSymbolInfo);
        si->MaxNameLen = 255;
        DWORD64 disp = 0;
        const char *name = NULL;
        if (sym_ok && p_from_addr(proc, (DWORD64)lookup_pc, &disp, si) && si->Name[0]) {
            name = si->Name;
        }

        if (skipping_top) {
            if (i == 0 || (name && glo_bt_is_skip_frame(name))) continue;
            skipping_top = 0;
        }
        if (mode != 2 && printed > 0 && name && glo_bt_is_stop_frame(name)) break;

        char line[512];
        if (name) {
            int k = snprintf(line, sizeof(line), "  %2d: %s+0x%llx (0x%llx)\n",
                             printed, name, (unsigned long long)disp, (unsigned long long)raw_pc);
            if (k > 0) glo_bt_write_stderr(line, (size_t)k < sizeof(line) ? (size_t)k : sizeof(line) - 1);
        } else {
            int k = snprintf(line, sizeof(line), "  %2d: <unknown> (0x%llx)\n",
                             printed, (unsigned long long)raw_pc);
            if (k > 0) glo_bt_write_stderr(line, (size_t)k < sizeof(line) ? (size_t)k : sizeof(line) - 1);
        }

        if (sym_ok && p_get_line) {
            GloWinLine64 gl;
            memset(&gl, 0, sizeof(gl));
            gl.SizeOfStruct = sizeof(gl);
            DWORD ldisp = 0;
            if (p_get_line(proc, (DWORD64)lookup_pc, &ldisp, &gl) && gl.FileName && gl.LineNumber > 0) {
                int k = snprintf(line, sizeof(line), "        at %s:%lu\n", gl.FileName, (unsigned long)gl.LineNumber);
                if (k > 0) glo_bt_write_stderr(line, (size_t)k < sizeof(line) ? (size_t)k : sizeof(line) - 1);
                saw_loc = 1;
            }
        }
        printed++;
    }

    if (saw_loc) {
        glo_bt_write_cstr("note: set GLORIOUS_BACKTRACE=0 to silence, or GLORIOUS_BACKTRACE=full for runtime frames\n");
    } else {
        glo_bt_write_cstr("note: recompile with -g for source file and line numbers; set GLORIOUS_BACKTRACE=0 to silence\n");
    }
}

#else /* POSIX (Linux glibc/musl/Android, macOS, BSD) */

#if defined(__linux__)

typedef struct {
    int fd;
    char exe_path[1024];
    uintptr_t load_bias;
    uintptr_t lo_addr;
    uintptr_t hi_addr;
    uintptr_t text_lo;
    uintptr_t text_hi;
    uint64_t symtab_off;
    uint64_t symtab_size;
    uint64_t symtab_entsize;
    uint64_t strtab_off;
    uint64_t strtab_size;
    int has_symtab;
    int has_dwarf;
} GloElfExe;

static int glo_pread_full(int fd, void *buf, size_t n, uint64_t off) {
    uint8_t *p = (uint8_t *)buf;
    size_t got = 0;
    while (got < n) {
        ssize_t r = pread(fd, p + got, n - got, (off_t)(off + got));
        if (r < 0) {
            if (errno == EINTR) continue;
            return 0;
        }
        if (r == 0) return 0;
        got += (size_t)r;
    }
    return 1;
}

static uintptr_t glo_read_auxv_phdr(void) {
    int afd = open("/proc/self/auxv", O_RDONLY);
    if (afd < 0) return 0;
    uint64_t pairs[64];
    uintptr_t res = 0;
    for (;;) {
        ssize_t r = read(afd, pairs, sizeof(pairs));
        if (r <= 0) break;
        size_t n = (size_t)r / (2 * sizeof(uint64_t));
        for (size_t i = 0; i < n; i++) {
            uint64_t k = pairs[i * 2];
            uint64_t v = pairs[i * 2 + 1];
            if (k == 0) { close(afd); return res; }
            if (k == 3 /* AT_PHDR */) { res = (uintptr_t)v; close(afd); return res; }
        }
    }
    close(afd);
    return res;
}

static int glo_elf_open_self(GloElfExe *e) {
    memset(e, 0, sizeof(*e));
    e->fd = -1;
    ssize_t plen = readlink("/proc/self/exe", e->exe_path, sizeof(e->exe_path) - 1);
    if (plen <= 0) return 0;
    e->exe_path[plen] = '\0';

    int fd = open("/proc/self/exe", O_RDONLY);
    if (fd < 0) return 0;

    Elf64_Ehdr eh;
    if (!glo_pread_full(fd, &eh, sizeof(eh), 0)) { close(fd); return 0; }
    if (memcmp(eh.e_ident, ELFMAG, SELFMAG) != 0 || eh.e_ident[EI_CLASS] != ELFCLASS64) {
        close(fd);
        return 0;
    }

    uint64_t phdr_vaddr = 0;
    int found_pt_phdr = 0;
    uint64_t min_vaddr = UINT64_MAX;
    uint64_t max_vaddr = 0;
    uint64_t min_text = UINT64_MAX;
    uint64_t max_text = 0;

    if (eh.e_phoff && eh.e_phnum > 0 && eh.e_phnum <= 256 && eh.e_phentsize >= sizeof(Elf64_Phdr)) {
        for (uint16_t i = 0; i < eh.e_phnum; i++) {
            Elf64_Phdr ph;
            if (!glo_pread_full(fd, &ph, sizeof(ph), eh.e_phoff + (uint64_t)i * eh.e_phentsize)) break;
            if (ph.p_type == PT_PHDR) {
                phdr_vaddr = ph.p_vaddr;
                found_pt_phdr = 1;
            } else if (ph.p_type == PT_LOAD) {
                if (ph.p_vaddr < min_vaddr) min_vaddr = ph.p_vaddr;
                if (ph.p_vaddr + ph.p_memsz > max_vaddr) max_vaddr = ph.p_vaddr + ph.p_memsz;
                if ((ph.p_flags & PF_X) != 0) {
                    if (ph.p_vaddr < min_text) min_text = ph.p_vaddr;
                    if (ph.p_vaddr + ph.p_filesz > max_text) max_text = ph.p_vaddr + ph.p_filesz;
                }
                if (!found_pt_phdr && eh.e_phoff >= ph.p_offset && eh.e_phoff < ph.p_offset + ph.p_filesz) {
                    phdr_vaddr = ph.p_vaddr + (eh.e_phoff - ph.p_offset);
                }
            }
        }
    }

    uintptr_t bias = 0;
    if (eh.e_type == ET_DYN) {
        uintptr_t at_phdr = glo_read_auxv_phdr();
        if (at_phdr && at_phdr >= (uintptr_t)phdr_vaddr) {
            bias = at_phdr - (uintptr_t)phdr_vaddr;
        } else {
            Dl_info di;
            if (dladdr((void *)&glo_elf_open_self, &di) && di.dli_fbase) {
                bias = (uintptr_t)di.dli_fbase;
            }
        }
    }
    e->load_bias = bias;
    if (min_vaddr < max_vaddr) {
        e->lo_addr = (uintptr_t)min_vaddr + bias;
        e->hi_addr = (uintptr_t)max_vaddr + bias;
    }
    if (min_text < max_text) {
        e->text_lo = (uintptr_t)min_text + bias;
        e->text_hi = (uintptr_t)max_text + bias;
    }

    if (eh.e_shoff && eh.e_shnum > 0 && eh.e_shnum <= 4096 && eh.e_shentsize >= sizeof(Elf64_Shdr)) {
        Elf64_Shdr shstr;
        int has_shstr = 0;
        if (eh.e_shstrndx < eh.e_shnum) {
            if (glo_pread_full(fd, &shstr, sizeof(shstr), eh.e_shoff + (uint64_t)eh.e_shstrndx * eh.e_shentsize)) {
                has_shstr = 1;
            }
        }

        for (uint16_t i = 0; i < eh.e_shnum; i++) {
            Elf64_Shdr sh;
            if (!glo_pread_full(fd, &sh, sizeof(sh), eh.e_shoff + (uint64_t)i * eh.e_shentsize)) break;
            if (sh.sh_type == SHT_SYMTAB && !e->has_symtab && sh.sh_link < eh.e_shnum && sh.sh_entsize >= sizeof(Elf64_Sym)) {
                Elf64_Shdr str_sh;
                if (glo_pread_full(fd, &str_sh, sizeof(str_sh), eh.e_shoff + (uint64_t)sh.sh_link * eh.e_shentsize)) {
                    e->symtab_off = sh.sh_offset;
                    e->symtab_size = sh.sh_size;
                    e->symtab_entsize = sh.sh_entsize;
                    e->strtab_off = str_sh.sh_offset;
                    e->strtab_size = str_sh.sh_size;
                    e->has_symtab = 1;
                }
            }
            if (has_shstr && !e->has_dwarf && sh.sh_name < shstr.sh_size) {
                char sname[32];
                size_t want = shstr.sh_size - sh.sh_name;
                if (want > sizeof(sname) - 1) want = sizeof(sname) - 1;
                if (glo_pread_full(fd, sname, want, shstr.sh_offset + sh.sh_name)) {
                    sname[want] = '\0';
                    if (strcmp(sname, ".debug_line") == 0 || strcmp(sname, ".debug_info") == 0) {
                        e->has_dwarf = 1;
                    }
                }
            }
        }
    }

    e->fd = fd;
    return 1;
}

static void glo_elf_close(GloElfExe *e) {
    if (e->fd >= 0) {
        close(e->fd);
        e->fd = -1;
    }
}

static int glo_elf_lookup_sym(const GloElfExe *e, uintptr_t pc, char *name_out, size_t name_cap, uintptr_t *sym_start_out) {
    if (!e || e->fd < 0 || !e->has_symtab || !name_out || name_cap < 2) return 0;
    if (e->lo_addr < e->hi_addr && (pc < e->lo_addr || pc >= e->hi_addr)) return 0;
    if (pc < e->load_bias) return 0;

    uint64_t rel = (uint64_t)(pc - e->load_bias);
    uint64_t best_val = 0;
    uint32_t best_name = 0;
    int best_exact = 0;
    int found = 0;

    Elf64_Sym chunk[128];
    uint64_t total_syms = e->symtab_size / e->symtab_entsize;
    uint64_t idx = 0;

    while (idx < total_syms) {
        uint64_t batch = total_syms - idx;
        if (batch > 128) batch = 128;
        if (e->symtab_entsize == sizeof(Elf64_Sym)) {
            if (!glo_pread_full(e->fd, chunk, (size_t)(batch * sizeof(Elf64_Sym)),
                                e->symtab_off + idx * sizeof(Elf64_Sym))) {
                break;
            }
        } else {
            batch = 1;
            if (!glo_pread_full(e->fd, &chunk[0], sizeof(Elf64_Sym),
                                e->symtab_off + idx * e->symtab_entsize)) {
                break;
            }
        }
        for (uint64_t j = 0; j < batch; j++) {
            const Elf64_Sym *s = &chunk[j];
            unsigned char ty = ELF64_ST_TYPE(s->st_info);
            if ((ty != STT_FUNC && ty != STT_NOTYPE) || s->st_shndx == SHN_UNDEF || s->st_value == 0 || s->st_name == 0) {
                continue;
            }
            if (s->st_value > rel) continue;
            int exact = (s->st_size > 0 && rel < s->st_value + s->st_size);
            if (!exact && s->st_size > 0) continue;
            if (!exact && (rel - s->st_value) > 0x100000ULL) continue;

            if (!found || (exact && !best_exact) || (exact == best_exact && s->st_value > best_val)) {
                found = 1;
                best_exact = exact;
                best_val = s->st_value;
                best_name = s->st_name;
            }
        }
        idx += batch;
    }

    if (!found || best_name >= e->strtab_size) return 0;
    size_t avail = (size_t)(e->strtab_size - best_name);
    size_t want = avail < name_cap - 1 ? avail : name_cap - 1;
    if (!glo_pread_full(e->fd, name_out, want, e->strtab_off + best_name)) return 0;
    name_out[want] = '\0';
    if (!name_out[0]) return 0;
    if (sym_start_out) *sym_start_out = (uintptr_t)best_val + e->load_bias;
    return 1;
}

static int glo_run_symbolizer_tool(const char *tool, const char *exe_path,
                                   const uint64_t *rel_pcs, int count,
                                   char *out_buf, size_t out_cap, size_t *out_len) {
    int pfd[2];
    if (pipe(pfd) < 0) return 0;

    char hex_args[GLO_BT_MAX_FRAMES][24];
    const char *argv[GLO_BT_MAX_FRAMES + 8];
    int argc = 0;
    argv[argc++] = tool;
    if (strcmp(tool, "llvm-symbolizer") == 0) {
        argv[argc++] = "--output-style=GNU";
        argv[argc++] = "-f";
        argv[argc++] = "-e";
        argv[argc++] = exe_path;
    } else {
        argv[argc++] = "-f";
        argv[argc++] = "-e";
        argv[argc++] = exe_path;
    }
    for (int i = 0; i < count && i < GLO_BT_MAX_FRAMES; i++) {
        snprintf(hex_args[i], sizeof(hex_args[i]), "0x%llx", (unsigned long long)rel_pcs[i]);
        argv[argc++] = hex_args[i];
    }
    argv[argc] = NULL;

    pid_t pid = fork();
    if (pid < 0) {
        close(pfd[0]);
        close(pfd[1]);
        return 0;
    }
    if (pid == 0) {
        close(pfd[0]);
        dup2(pfd[1], 1);
        close(pfd[1]);
        int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) {
            dup2(devnull, 2);
            close(devnull);
        }
        execvp(tool, (char *const *)argv);
        _exit(127);
    }

    close(pfd[1]);
    size_t got = 0;
    while (got + 1 < out_cap) {
        ssize_t r = read(pfd[0], out_buf + got, out_cap - 1 - got);
        if (r < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (r == 0) break;
        got += (size_t)r;
    }
    out_buf[got] = '\0';
    close(pfd[0]);

    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) break;
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0 || got == 0) return 0;
    *out_len = got;
    return 1;
}

static void glo_linux_dwarf_resolve(const GloElfExe *e, const uint64_t *rel_pcs, int count,
                                    char funcs[GLO_BT_MAX_FRAMES][256],
                                    char locs[GLO_BT_MAX_FRAMES][512]) {
    if (!e || !e->has_dwarf || count <= 0) return;
    char raw[32768];
    size_t raw_len = 0;
    if (!glo_run_symbolizer_tool("addr2line", e->exe_path, rel_pcs, count, raw, sizeof(raw), &raw_len)) {
        if (!glo_run_symbolizer_tool("llvm-symbolizer", e->exe_path, rel_pcs, count, raw, sizeof(raw), &raw_len)) {
            return;
        }
    }

    const char *p = raw;
    for (int i = 0; i < count && *p; i++) {
        const char *nl1 = strchr(p, '\n');
        size_t l1 = nl1 ? (size_t)(nl1 - p) : strlen(p);
        if (l1 > 0 && p[l1 - 1] == '\r') l1--;
        if (l1 >= 256) l1 = 255;
        memcpy(funcs[i], p, l1);
        funcs[i][l1] = '\0';
        p = nl1 ? (nl1 + 1) : (p + strlen(p));

        if (!*p) break;
        const char *nl2 = strchr(p, '\n');
        size_t l2 = nl2 ? (size_t)(nl2 - p) : strlen(p);
        if (l2 > 0 && p[l2 - 1] == '\r') l2--;
        if (l2 >= 512) l2 = 511;
        memcpy(locs[i], p, l2);
        locs[i][l2] = '\0';
        char *disc = strstr(locs[i], " (discriminator");
        if (disc) *disc = '\0';
        p = nl2 ? (nl2 + 1) : (p + strlen(p));
    }
}

static uintptr_t glo_parse_hex_u64(const char *s, const char **endp) {
    uintptr_t v = 0;
    while (*s) {
        char c = *s;
        uintptr_t d = 0;
        if (c >= '0' && c <= '9') d = (uintptr_t)(c - '0');
        else if (c >= 'a' && c <= 'f') d = (uintptr_t)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') d = (uintptr_t)(c - 'A' + 10);
        else break;
        v = (v << 4) | d;
        s++;
    }
    if (endp) *endp = s;
    return v;
}

static uintptr_t glo_linux_stack_upper_bound(uintptr_t sp) {
    uintptr_t cap = sp + 262144u; /* at most 256 KiB scan */
    int fd = open("/proc/self/maps", O_RDONLY);
    if (fd < 0) return (sp & ~(uintptr_t)4095u) + 4096u;
    char buf[4096];
    char line[512];
    size_t lpos = 0;
    uintptr_t found_hi = 0;
    for (;;) {
        ssize_t r = read(fd, buf, sizeof(buf));
        if (r <= 0) break;
        for (ssize_t i = 0; i < r; i++) {
            char c = buf[i];
            if (c == '\n') {
                line[lpos] = '\0';
                const char *p = line;
                uintptr_t lo = glo_parse_hex_u64(p, &p);
                if (*p == '-') {
                    p++;
                    uintptr_t hi = glo_parse_hex_u64(p, &p);
                    if (sp >= lo && sp < hi) {
                        found_hi = hi;
                        break;
                    }
                }
                lpos = 0;
            } else if (lpos + 1 < sizeof(line)) {
                line[lpos++] = c;
            }
        }
        if (found_hi) break;
    }
    close(fd);
    if (!found_hi) return (sp & ~(uintptr_t)4095u) + 4096u;
    return found_hi < cap ? found_hi : cap;
}

static int glo_is_trampoline_sym(const char *nm) {
    if (!nm || !nm[0]) return 0;
    return strcmp(nm, "glo3_call_void0") == 0
        || strcmp(nm, "glo3_call_void1") == 0
        || strcmp(nm, "glo3_call_ptr0") == 0
        || strcmp(nm, "glo3_call_adapt") == 0;
}

/* Check whether `cand` is immediately after a valid call instruction targeting
 * `expected_fn` (direct call = 2), a runtime indirect-call trampoline (= 2),
 * or an indirect `call *r/m` / `blr` (= 1). Returns 0 if not a call site. */
static int glo_verify_call_site(const GloElfExe *e, uintptr_t cand, uintptr_t expected_fn) {
    if (!e || cand < e->text_lo + 8 || cand >= e->text_hi) return 0;
#if defined(__x86_64__)
    const uint8_t *p = (const uint8_t *)cand;
    /* Direct `call rel32` (E8 xx xx xx xx) */
    if (p[-5] == 0xE8) {
        int32_t rel = 0;
        memcpy(&rel, p - 4, 4);
        uintptr_t target = (uintptr_t)((intptr_t)cand + (intptr_t)rel);
        if (target >= e->text_lo && target < e->text_hi) {
            if (expected_fn && target == expected_fn) return 2;
            char tname[128];
            uintptr_t tstart = 0;
            if (glo_elf_lookup_sym(e, target, tname, sizeof(tname), &tstart)) {
                if (expected_fn && tstart == expected_fn) return 2;
                if (glo_is_trampoline_sym(tname)) return 2;
            }
        }
    }
    /* Indirect `call *reg` (FF D0..D7) or REX + FF D0..D7 */
    if (p[-2] == 0xFF && (p[-1] & 0xF8) == 0xD0) return 1;
    if ((p[-3] & 0xF0) == 0x40 && p[-2] == 0xFF && (p[-1] & 0xF8) == 0xD0) return 1;
    /* Indirect `call *[reg]` / `call *[reg+disp8]` / `call *[rip+disp32]` (FF /2) */
    if (p[-2] == 0xFF && (p[-1] & 0x38) == 0x10 && (p[-1] & 0xC0) == 0x00 && (p[-1] & 0x07) != 0x04 && (p[-1] & 0x07) != 0x05) return 1;
    if (p[-3] == 0xFF && (p[-2] & 0x38) == 0x10 && (p[-2] & 0xC0) == 0x40) return 1;
    if (p[-6] == 0xFF && p[-5] == 0x15) return 1;
    return 0;
#elif defined(__aarch64__)
    if ((cand & 3u) != 0) return 0;
    uint32_t insn = 0;
    memcpy(&insn, (const void *)(cand - 4), 4);
    if ((insn & 0xFC000000u) == 0x94000000u) {
        int32_t imm26 = (int32_t)(insn & 0x03FFFFFFu);
        if (imm26 & 0x02000000) imm26 |= (int32_t)0xFC000000u;
        uintptr_t target = (uintptr_t)((intptr_t)(cand - 4) + ((intptr_t)imm26 << 2));
        if (target >= e->text_lo && target < e->text_hi) {
            if (expected_fn && target == expected_fn) return 2;
            char tname[128];
            uintptr_t tstart = 0;
            if (glo_elf_lookup_sym(e, target, tname, sizeof(tname), &tstart)) {
                if (expected_fn && tstart == expected_fn) return 2;
                if (glo_is_trampoline_sym(tname)) return 2;
            }
        }
    }
    if ((insn & 0xFFFFFC1Fu) == 0xD63F0000u) return 1;
    return 0;
#else
    (void)expected_fn;
    return 0;
#endif
}

/* Glorious LLVM functions emit `nounwind` without `.eh_frame` (and without
 * mandatory frame pointers), so `backtrace()` stops at the first Glorious
 * frame. This verified stack-slot walker continues cleanly through Glorious
 * call frames by matching call-site instructions against `.symtab` entries. */
static int glo_linux_extend_frames(const GloElfExe *e, void **pcs, int n, int max_frames, uintptr_t cur_sp) {
    if (!e || !e->has_symtab || e->text_lo >= e->text_hi || n <= 0 || n >= max_frames) return n;
    uintptr_t last_pc = (uintptr_t)pcs[n - 1];
    if (last_pc < e->text_lo || last_pc >= e->text_hi) return n;

    char cur_name[256];
    uintptr_t cur_fn = 0;
    if (!glo_elf_lookup_sym(e, last_pc - 1, cur_name, sizeof(cur_name), &cur_fn)) return n;
    if (glo_bt_is_stop_frame(cur_name)) return n;

    uintptr_t stack_hi = glo_linux_stack_upper_bound(cur_sp);
    uintptr_t align_sp = (cur_sp + 7u) & ~(uintptr_t)7u;
    uintptr_t find_limit = align_sp + 16384u;
    if (find_limit > stack_hi) find_limit = stack_hi;

    uintptr_t slot = 0;
    for (uintptr_t p = align_sp; p + sizeof(uintptr_t) <= find_limit; p += sizeof(uintptr_t)) {
        uintptr_t val = 0;
        memcpy(&val, (const void *)p, sizeof(val));
        if (val == last_pc) {
            slot = p + sizeof(uintptr_t);
            break;
        }
    }
    if (!slot) return n;

    while (n < max_frames && slot + sizeof(uintptr_t) <= stack_hi) {
        /* Prefer an exact direct/trampoline call match within a reasonable frame
         * window (4 KiB), falling back to an indirect call site if found first. */
        uintptr_t win_end = slot + 4096u;
        if (win_end > stack_hi) win_end = stack_hi;

        uintptr_t best_slot = 0;
        uintptr_t best_pc = 0;
        int best_score = 0;

        for (uintptr_t p = slot; p + sizeof(uintptr_t) <= win_end; p += sizeof(uintptr_t)) {
            uintptr_t cand = 0;
            memcpy(&cand, (const void *)p, sizeof(cand));
            int sc = glo_verify_call_site(e, cand, cur_fn);
            if (sc == 2) {
                best_slot = p;
                best_pc = cand;
                best_score = 2;
                break;
            } else if (sc == 1 && best_score == 0) {
                best_slot = p;
                best_pc = cand;
                best_score = 1;
            }
        }

        if (best_score == 0) {
            /* Widen search up to stack_hi for large stack frames (> 4 KiB) using exact match only. */
            for (uintptr_t p = win_end; p + sizeof(uintptr_t) <= stack_hi; p += sizeof(uintptr_t)) {
                uintptr_t cand = 0;
                memcpy(&cand, (const void *)p, sizeof(cand));
                if (glo_verify_call_site(e, cand, cur_fn) == 2) {
                    best_slot = p;
                    best_pc = cand;
                    best_score = 2;
                    break;
                }
            }
        }

        if (best_score == 0) break;

        char next_name[256];
        uintptr_t next_fn = 0;
        if (!glo_elf_lookup_sym(e, best_pc - 1, next_name, sizeof(next_name), &next_fn)) {
            break;
        }
        pcs[n++] = (void *)best_pc;
        slot = best_slot + sizeof(uintptr_t);
        cur_fn = next_fn;
        if (glo_bt_is_stop_frame(next_name)) break;
    }

    return n;
}

#endif /* __linux__ */

#if !defined(__GLIBC__) && !defined(__APPLE__)
typedef int (*GloUnwindTraceFn)(void *ctx, void *arg);
typedef int (*GloUnwindBacktraceFn)(GloUnwindTraceFn, void *);
typedef uintptr_t (*GloUnwindGetIpFn)(void *);

typedef struct {
    void **pcs;
    int count;
    int max;
    GloUnwindGetIpFn get_ip;
} GloUnwindCapture;

static int glo_dyn_unwind_cb(void *ctx, void *arg) {
    GloUnwindCapture *cap = (GloUnwindCapture *)arg;
    uintptr_t ip = cap->get_ip(ctx);
    if (ip && cap->count < cap->max) {
        cap->pcs[cap->count++] = (void *)ip;
    }
    return (cap->count >= cap->max) ? 5 /* _URC_END_OF_STACK */ : 0 /* _URC_NO_REASON */;
}
#endif

static int glo_capture_frames(void **pcs, int max_frames, void *fallback_pc) {
#if defined(__GLIBC__) || defined(__APPLE__)
    (void)fallback_pc;
    int n = backtrace(pcs, max_frames);
    return n > 0 ? n : 0;
#else
    GloUnwindBacktraceFn p_bt = (GloUnwindBacktraceFn)dlsym(RTLD_DEFAULT, "_Unwind_Backtrace");
    GloUnwindGetIpFn p_ip = (GloUnwindGetIpFn)dlsym(RTLD_DEFAULT, "_Unwind_GetIP");
    if (p_bt && p_ip) {
        GloUnwindCapture cap;
        cap.pcs = pcs;
        cap.count = 0;
        cap.max = max_frames;
        cap.get_ip = p_ip;
        p_bt(glo_dyn_unwind_cb, &cap);
        if (cap.count > 0) return cap.count;
    }
    if (fallback_pc && max_frames > 0) {
        pcs[0] = fallback_pc;
        return 1;
    }
    return 0;
#endif
}

static const char *glo_basename_cstr(const char *p) {
    if (!p) return "";
    const char *sl = strrchr(p, '/');
    return sl ? (sl + 1) : p;
}

static void glo_print_backtrace_impl(void *fallback_pc) {
    int mode = glo_bt_mode();
    if (mode == 0) return;

    void *pcs[GLO_BT_MAX_FRAMES];
    int n = glo_capture_frames(pcs, GLO_BT_MAX_FRAMES, fallback_pc);
    if (n <= 0) return;

#if defined(__linux__)
    GloElfExe elf;
    int elf_ok = glo_elf_open_self(&elf);
    if (elf_ok) {
        n = glo_linux_extend_frames(&elf, pcs, n, GLO_BT_MAX_FRAMES, (uintptr_t)&pcs[0]);
    }

    char dwarf_funcs[GLO_BT_MAX_FRAMES][256];
    char dwarf_locs[GLO_BT_MAX_FRAMES][512];
    int dwarf_idx[GLO_BT_MAX_FRAMES];
    uint64_t dwarf_pcs[GLO_BT_MAX_FRAMES];
    int dwarf_count = 0;

    for (int i = 0; i < n; i++) {
        dwarf_idx[i] = -1;
        uintptr_t raw_pc = (uintptr_t)pcs[i];
        uintptr_t lookup_pc = (i > 0 && raw_pc > 0) ? (raw_pc - 1) : raw_pc;
        if (elf_ok && elf.has_dwarf && elf.lo_addr < elf.hi_addr
            && lookup_pc >= elf.lo_addr && lookup_pc < elf.hi_addr && lookup_pc >= elf.load_bias) {
            dwarf_idx[i] = dwarf_count;
            dwarf_pcs[dwarf_count] = (uint64_t)(lookup_pc - elf.load_bias);
            dwarf_funcs[dwarf_count][0] = '\0';
            dwarf_locs[dwarf_count][0] = '\0';
            dwarf_count++;
        }
    }
    if (elf_ok && elf.has_dwarf && dwarf_count > 0) {
        glo_linux_dwarf_resolve(&elf, dwarf_pcs, dwarf_count, dwarf_funcs, dwarf_locs);
    }
#endif

    glo_bt_write_cstr("stack backtrace:\n");
    int printed = 0;
    int saw_loc = 0;
    int skipping_top = (mode != 2);

    for (int i = 0; i < n; i++) {
        uintptr_t raw_pc = (uintptr_t)pcs[i];
        if (raw_pc == 0) continue;
        uintptr_t lookup_pc = (i > 0) ? (raw_pc - 1) : raw_pc;

        char sym_name[256];
        sym_name[0] = '\0';
        char loc_str[512];
        loc_str[0] = '\0';
        uintptr_t sym_start = 0;
        int has_sym_start = 0;
        int from_dwarf = 0;

#if defined(__linux__)
        if (dwarf_idx[i] >= 0) {
            int di = dwarf_idx[i];
            if (dwarf_funcs[di][0] && strcmp(dwarf_funcs[di], "??") != 0) {
                snprintf(sym_name, sizeof(sym_name), "%s", dwarf_funcs[di]);
                from_dwarf = 1;
            }
            if (dwarf_locs[di][0] && strcmp(dwarf_locs[di], "??:0") != 0 && strcmp(dwarf_locs[di], "??:?") != 0) {
                snprintf(loc_str, sizeof(loc_str), "%s", dwarf_locs[di]);
            }
        }
        if (!sym_name[0] && elf_ok) {
            if (glo_elf_lookup_sym(&elf, lookup_pc, sym_name, sizeof(sym_name), &sym_start)) {
                has_sym_start = 1;
            }
        }
#endif

        Dl_info dli;
        int dl_ok = dladdr((void *)lookup_pc, &dli);
        if (!sym_name[0] && dl_ok && dli.dli_sname && dli.dli_sname[0]) {
            snprintf(sym_name, sizeof(sym_name), "%s", dli.dli_sname);
            if (dli.dli_saddr) {
                sym_start = (uintptr_t)dli.dli_saddr;
                has_sym_start = 1;
            }
        }

        if (skipping_top) {
            if (glo_bt_is_skip_frame(sym_name)) continue;
            /* On platforms where frame 0 is glo_capture_frames / glo_print_backtrace_impl without sym name */
#if defined(__GLIBC__) || defined(__APPLE__)
            if (i == 0 && !sym_name[0]) continue;
#endif
            skipping_top = 0;
        }

        if (mode != 2 && printed > 0 && glo_bt_is_stop_frame(sym_name)) {
            break;
        }

        /* In compact mode, collapse synthetic compiler block helpers (`fn::%if_1`, `fn::%cell_0`, etc.). */
        if (mode != 2 && from_dwarf) {
            char *synth = strstr(sym_name, "::%");
            if (synth) {
                size_t base_len = (size_t)(synth - sym_name);
                int next_is_parent = 0;
#if defined(__linux__)
                if (i + 1 < n && dwarf_idx[i + 1] >= 0) {
                    const char *nf = dwarf_funcs[dwarf_idx[i + 1]];
                    if (strncmp(nf, sym_name, base_len) == 0
                        && (nf[base_len] == '\0' || strncmp(nf + base_len, "::%", 3) == 0)) {
                        next_is_parent = 1;
                    }
                }
#endif
                if (next_is_parent) continue;
                *synth = '\0';
            }
        }

        char line[768];
        if (sym_name[0]) {
            if (from_dwarf) {
                int k = snprintf(line, sizeof(line), "  %2d: %s\n", printed, sym_name);
                if (k > 0) glo_bt_write_stderr(line, (size_t)k < sizeof(line) ? (size_t)k : sizeof(line) - 1);
            } else if (has_sym_start && lookup_pc >= sym_start) {
                int k = snprintf(line, sizeof(line), "  %2d: %s+0x%llx (0x%llx)\n",
                                 printed, sym_name,
                                 (unsigned long long)(lookup_pc - sym_start),
                                 (unsigned long long)raw_pc);
                if (k > 0) glo_bt_write_stderr(line, (size_t)k < sizeof(line) ? (size_t)k : sizeof(line) - 1);
            } else {
                int k = snprintf(line, sizeof(line), "  %2d: %s (0x%llx)\n",
                                 printed, sym_name, (unsigned long long)raw_pc);
                if (k > 0) glo_bt_write_stderr(line, (size_t)k < sizeof(line) ? (size_t)k : sizeof(line) - 1);
            }
        } else if (dl_ok && dli.dli_fname && dli.dli_fname[0]) {
            int k = snprintf(line, sizeof(line), "  %2d: %s (0x%llx)\n",
                             printed, glo_basename_cstr(dli.dli_fname), (unsigned long long)raw_pc);
            if (k > 0) glo_bt_write_stderr(line, (size_t)k < sizeof(line) ? (size_t)k : sizeof(line) - 1);
        } else {
            int k = snprintf(line, sizeof(line), "  %2d: <unknown> (0x%llx)\n",
                             printed, (unsigned long long)raw_pc);
            if (k > 0) glo_bt_write_stderr(line, (size_t)k < sizeof(line) ? (size_t)k : sizeof(line) - 1);
        }

        if (loc_str[0]) {
            int k = snprintf(line, sizeof(line), "        at %s\n", loc_str);
            if (k > 0) glo_bt_write_stderr(line, (size_t)k < sizeof(line) ? (size_t)k : sizeof(line) - 1);
            saw_loc = 1;
        }
        printed++;
        if (mode != 2 && from_dwarf && strcmp(sym_name, "main") == 0) {
            break;
        }
    }

#if defined(__linux__)
    if (elf_ok) glo_elf_close(&elf);
#endif

    if (saw_loc) {
        glo_bt_write_cstr("note: set GLORIOUS_BACKTRACE=0 to silence, or GLORIOUS_BACKTRACE=full for runtime frames\n");
    } else {
        glo_bt_write_cstr("note: recompile with -g for source file and line numbers; set GLORIOUS_BACKTRACE=0 to silence\n");
    }
}

#endif /* _WIN32 vs POSIX */

/* ============================================================================
 * Cross-platform futex shims (Linux SYS_futex, Windows lazy WaitOnAddress,
 * macOS/POSIX striped pthread_cond fallback) — zero extra link flags or DLLs.
 * ============================================================================ */

#if defined(__linux__)

int32_t glo_abi_futex_wait(uint32_t *addr, uint32_t expected, int64_t timeout_ns) {
    struct timespec ts;
    const struct timespec *tsp = NULL;
    if (timeout_ns >= 0) {
        ts.tv_sec = (time_t)(timeout_ns / 1000000000LL);
        ts.tv_nsec = (long)(timeout_ns % 1000000000LL);
        tsp = &ts;
    }
    long r = syscall(SYS_futex, addr, FUTEX_WAIT_PRIVATE, expected, tsp, NULL, 0);
    if (r == 0) return 0;
    if (errno == EAGAIN) return 1;
    if (errno == ETIMEDOUT) return 2;
    return -1;
}

void glo_abi_futex_wake_one(uint32_t *addr) {
    (void)syscall(SYS_futex, addr, FUTEX_WAKE_PRIVATE, 1, NULL, NULL, 0);
}

void glo_abi_futex_wake_all(uint32_t *addr) {
    (void)syscall(SYS_futex, addr, FUTEX_WAKE_PRIVATE, 0x7fffffff, NULL, NULL, 0);
}

#elif defined(_WIN32)

typedef BOOL (WINAPI *GloWaitOnAddressFn)(volatile VOID *, PVOID, SIZE_T, DWORD);
typedef VOID (WINAPI *GloWakeByAddressSingleFn)(PVOID);
typedef VOID (WINAPI *GloWakeByAddressAllFn)(PVOID);

static volatile LONG glo_win_futex_init_state = 0;
static GloWaitOnAddressFn glo_win_wait_on_address = NULL;
static GloWakeByAddressSingleFn glo_win_wake_single = NULL;
static GloWakeByAddressAllFn glo_win_wake_all = NULL;

static void glo_win_futex_ensure_init(void) {
    LONG st = InterlockedCompareExchange(&glo_win_futex_init_state, 0, 0);
    if (st == 2) return;
    if (InterlockedCompareExchange(&glo_win_futex_init_state, 1, 0) == 0) {
        HMODULE mod = LoadLibraryA("API-MS-Win-Core-Synch-l1-2-0.dll");
        if (!mod) mod = LoadLibraryA("kernelbase.dll");
        if (mod) {
            glo_win_wait_on_address = (GloWaitOnAddressFn)(void *)GetProcAddress(mod, "WaitOnAddress");
            glo_win_wake_single = (GloWakeByAddressSingleFn)(void *)GetProcAddress(mod, "WakeByAddressSingle");
            glo_win_wake_all = (GloWakeByAddressAllFn)(void *)GetProcAddress(mod, "WakeByAddressAll");
        }
        InterlockedExchange(&glo_win_futex_init_state, 2);
    } else {
        while (InterlockedCompareExchange(&glo_win_futex_init_state, 0, 0) != 2) {
            Sleep(0);
        }
    }
}

int32_t glo_abi_futex_wait(uint32_t *addr, uint32_t expected, int64_t timeout_ns) {
    glo_win_futex_ensure_init();
    if (glo_win_wait_on_address) {
        DWORD ms = INFINITE;
        if (timeout_ns >= 0) {
            int64_t m = timeout_ns / 1000000LL;
            if (m == 0 && timeout_ns > 0) m = 1;
            if (m > 0x7fffffffLL) m = 0x7fffffffLL;
            ms = (DWORD)m;
        }
        uint32_t cmp = expected;
        if (glo_win_wait_on_address((volatile VOID *)addr, &cmp, sizeof(uint32_t), ms)) {
            return 0;
        }
        if (GetLastError() == ERROR_TIMEOUT) return 2;
        return 1;
    }
    Sleep(0);
    return 0;
}

void glo_abi_futex_wake_one(uint32_t *addr) {
    glo_win_futex_ensure_init();
    if (glo_win_wake_single) {
        glo_win_wake_single((PVOID)addr);
    }
}

void glo_abi_futex_wake_all(uint32_t *addr) {
    glo_win_futex_ensure_init();
    if (glo_win_wake_all) {
        glo_win_wake_all((PVOID)addr);
    }
}

#else /* macOS / other POSIX */

#define GLO_FUTEX_BUCKETS 64

typedef struct {
    pthread_mutex_t mu;
    pthread_cond_t cv;
} GloFutexBucket;

#define GLO_FB_INIT { PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER }
#define GLO_FB_INIT4 GLO_FB_INIT, GLO_FB_INIT, GLO_FB_INIT, GLO_FB_INIT
#define GLO_FB_INIT16 GLO_FB_INIT4, GLO_FB_INIT4, GLO_FB_INIT4, GLO_FB_INIT4
static GloFutexBucket glo_futex_buckets[GLO_FUTEX_BUCKETS] = {
    GLO_FB_INIT16, GLO_FB_INIT16, GLO_FB_INIT16, GLO_FB_INIT16
};

static GloFutexBucket *glo_futex_bucket(uint32_t *addr) {
    uintptr_t h = ((uintptr_t)addr >> 2) ^ ((uintptr_t)addr >> 8);
    return &glo_futex_buckets[h & (GLO_FUTEX_BUCKETS - 1)];
}

int32_t glo_abi_futex_wait(uint32_t *addr, uint32_t expected, int64_t timeout_ns) {
    GloFutexBucket *b = glo_futex_bucket(addr);
    pthread_mutex_lock(&b->mu);
    if (__atomic_load_n(addr, __ATOMIC_SEQ_CST) != expected) {
        pthread_mutex_unlock(&b->mu);
        return 1;
    }
    int rc = 0;
    if (timeout_ns < 0) {
        (void)pthread_cond_wait(&b->cv, &b->mu);
    } else {
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        int64_t ns = (int64_t)ts.tv_nsec + (timeout_ns % 1000000000LL);
        ts.tv_sec += (time_t)(timeout_ns / 1000000000LL) + (time_t)(ns / 1000000000LL);
        ts.tv_nsec = (long)(ns % 1000000000LL);
        int tr = pthread_cond_timedwait(&b->cv, &b->mu, &ts);
        if (tr == ETIMEDOUT) rc = 2;
    }
    pthread_mutex_unlock(&b->mu);
    return rc;
}

void glo_abi_futex_wake_one(uint32_t *addr) {
    GloFutexBucket *b = glo_futex_bucket(addr);
    pthread_mutex_lock(&b->mu);
    pthread_cond_broadcast(&b->cv);
    pthread_mutex_unlock(&b->mu);
}

void glo_abi_futex_wake_all(uint32_t *addr) {
    GloFutexBucket *b = glo_futex_bucket(addr);
    pthread_mutex_lock(&b->mu);
    pthread_cond_broadcast(&b->cv);
    pthread_mutex_unlock(&b->mu);
}

#endif

void glo_abi_print_backtrace(void) {
#if defined(__GNUC__) || defined(__clang__)
    void *caller = __builtin_return_address(0);
#else
    void *caller = NULL;
#endif
    glo_print_backtrace_impl(caller);
}

static const char *glo_panic_reason_for_code(uint64_t code) {
    switch (code) {
        case 1:  return "attempt to divide by zero";
        case 2:  return "attempt to calculate the remainder with a divisor of zero";
        case 3:  return "attempt to divide with overflow";
        case 4:  return "attempt to add with overflow";
        case 5:  return "attempt to subtract with overflow";
        case 6:  return "attempt to multiply with overflow";
        case 7:  return "attempt to shift left with overflow";
        case 8:  return "attempt to shift right with overflow";
        case 9:  return "integer cast overflow";
        case 10: return "index out of bounds";
        case 11: return "unreachable code entered";
        default: return "runtime check failed (index out of bounds, division by zero, or arithmetic overflow)";
    }
}

void glo_abi_panic_at(const char *loc, size_t loc_len, const char *msg, size_t msg_len) {
    if (!glo_panic_enter_guard()) {
        glo_bt_write_cstr("fatal runtime error: panic in a panic handler; aborting\n");
        _exit(2);
    }
    if (loc && loc_len > 0) {
        glo_bt_write_cstr("panic at ");
        glo_bt_write_stderr(loc, loc_len);
        glo_bt_write_cstr(": ");
    } else {
        glo_bt_write_cstr("panic: ");
    }
    if (msg && msg_len > 0) {
        glo_bt_write_stderr(msg, msg_len);
    } else {
        glo_bt_write_cstr("runtime check failed");
    }
    glo_bt_write_cstr("\n");
#if defined(__GNUC__) || defined(__clang__)
    void *caller = __builtin_return_address(0);
#else
    void *caller = NULL;
#endif
    glo_print_backtrace_impl(caller);
    fflush(stdout);
    fflush(stderr);
    exit(2);
}

void glo_abi_panic_code(uint64_t code, const char *loc, size_t loc_len) {
    if (getenv("GLORIOUS_RUN") != NULL) {
        fflush(stdout);
        exit(2);
    }
    const char *reason = glo_panic_reason_for_code(code);
    glo_abi_panic_at(loc, loc_len, reason, strlen(reason));
}

void glo_abi_panic_oob(const char *loc, size_t loc_len, size_t idx, size_t len) {
    if (getenv("GLORIOUS_RUN") != NULL) {
        fflush(stdout);
        exit(2);
    }
    char buf[160];
    int k = snprintf(buf, sizeof(buf),
                     "index out of bounds: the len is %llu but the index is %llu",
                     (unsigned long long)len, (unsigned long long)idx);
    if (k < 0) k = 0;
    size_t n = ((size_t)k < sizeof(buf)) ? (size_t)k : (sizeof(buf) - 1);
    glo_abi_panic_at(loc, loc_len, buf, n);
}

void glo_abi_panic(const char *msg, size_t len) {
    glo_abi_panic_at(NULL, 0, msg, len);
}

/* Native finalizer for prelude `abort(msg)` (which writes `panic: <msg>\n` to
 * stderr first, then traps via `wasm_trap` so WASM targets emit `unreachable`
 * without requiring any new host extern symbol). */
void wasm_trap(void) {
    if (!glo_panic_enter_guard()) {
        glo_bt_write_cstr("fatal runtime error: panic in a panic handler; aborting\n");
        _exit(2);
    }
#if defined(__GNUC__) || defined(__clang__)
    void *caller = __builtin_return_address(0);
#else
    void *caller = NULL;
#endif
    glo_print_backtrace_impl(caller);
    fflush(stdout);
    fflush(stderr);
    exit(2);
}
