// Nexus Native Desktop Disk Persistence (`native_persist.h`):
// Stores per-room `NexusDb` binary snapshots (`.nxdb`) and persistent 32-byte Ed25519
// identity seeds under `$NEXUS_DATA_DIR`, `$XDG_DATA_HOME/nexus`, or `~/.local/share/nexus`.

#ifndef NEXUS_NATIVE_PERSIST_H
#define NEXUS_NATIVE_PERSIST_H

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static void nexus_mkdir_p(const char *dir) {
    char tmp[1024];
    size_t len = strlen(dir);
    if (len == 0 || len >= sizeof(tmp)) return;
    memcpy(tmp, dir, len + 1);
    for (size_t i = 1; i < len; i++) {
        if (tmp[i] == '/') {
            tmp[i] = '\0';
            mkdir(tmp, 0755);
            tmp[i] = '/';
        }
    }
    mkdir(tmp, 0755);
}

static void nexus_sanitize_room_slug(const char *slug, char *out, size_t out_cap) {
    size_t j = 0;
    if (slug) {
        for (size_t i = 0; slug[i] && j + 1 < out_cap; i++) {
            unsigned char c = (unsigned char)slug[i];
            if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                (c >= '0' && c <= '9') || c == '-' || c == '_') {
                out[j++] = (char)c;
            } else {
                out[j++] = '_';
            }
        }
    }
    if (j == 0 && out_cap > 12) {
        memcpy(out, "sanctuary-01", 13);
    } else {
        out[j] = '\0';
    }
}

static void nexus_resolve_data_dir(char *out, size_t out_cap) {
    const char *override = getenv("NEXUS_DATA_DIR");
    if (override && override[0]) {
        snprintf(out, out_cap, "%s", override);
        return;
    }
    const char *xdg = getenv("XDG_DATA_HOME");
    if (xdg && xdg[0]) {
        snprintf(out, out_cap, "%s/nexus", xdg);
        return;
    }
    const char *home = getenv("HOME");
    if (home && home[0]) {
        snprintf(out, out_cap, "%s/.local/share/nexus", home);
        return;
    }
    snprintf(out, out_cap, "/tmp/nexus-data");
}

static void nexus_world_snapshot_path(const char *data_dir, const char *room_slug,
                                      char *out, size_t out_cap) {
    char safe[128];
    nexus_sanitize_room_slug(room_slug, safe, sizeof(safe));
    snprintf(out, out_cap, "%.800s/worlds/%.120s.nxdb", data_dir, safe);
}

static int nexus_write_file_atomic(const char *path, const uint8_t *data, size_t len) {
    if (!path || !data || len == 0) return 0;
    char dir[1024];
    snprintf(dir, sizeof(dir), "%s", path);
    char *slash = strrchr(dir, '/');
    if (slash) {
        *slash = '\0';
        nexus_mkdir_p(dir);
    }
    char tmp_path[1100];
    snprintf(tmp_path, sizeof(tmp_path), "%s.tmp.%ld", path, (long)getpid());
    FILE *fp = fopen(tmp_path, "wb");
    if (!fp) return 0;
    size_t written = fwrite(data, 1, len, fp);
    int ferr = ferror(fp);
    if (fclose(fp) != 0 || ferr || written != len) {
        unlink(tmp_path);
        return 0;
    }
    if (rename(tmp_path, path) != 0) {
        unlink(tmp_path);
        return 0;
    }
    return 1;
}

static uint8_t *nexus_read_file_all(const char *path, size_t *out_len) {
    *out_len = 0;
    if (!path || !path[0]) return NULL;
    FILE *fp = fopen(path, "rb");
    if (!fp) return NULL;
    if (fseek(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        return NULL;
    }
    long sz = ftell(fp);
    if (sz <= 0 || sz > 128L * 1024L * 1024L) {
        fclose(fp);
        return NULL;
    }
    rewind(fp);
    uint8_t *buf = (uint8_t *)malloc((size_t)sz);
    if (!buf) {
        fclose(fp);
        return NULL;
    }
    size_t nread = fread(buf, 1, (size_t)sz, fp);
    fclose(fp);
    if (nread != (size_t)sz) {
        free(buf);
        return NULL;
    }
    *out_len = nread;
    return buf;
}

static void nexus_random_bytes(uint8_t *out, size_t len) {
    int fd = open("/dev/urandom", O_RDONLY);
    if (fd >= 0) {
        size_t got = 0;
        while (got < len) {
            ssize_t r = read(fd, out + got, len - got);
            if (r <= 0) break;
            got += (size_t)r;
        }
        close(fd);
        if (got == len) return;
    }
    uint64_t s = (uint64_t)getpid() ^ ((uint64_t)(uintptr_t)out << 17) ^ 0x9e3779b97f4a7c15ULL;
    for (size_t i = 0; i < len; i++) {
        s ^= s << 13;
        s ^= s >> 7;
        s ^= s << 17;
        out[i] = (uint8_t)(s & 0xffu);
    }
}

static void nexus_load_or_create_identity_seed(const char *data_dir, uint8_t seed_out[32]) {
    char path[1024];
    snprintf(path, sizeof(path), "%.960s/identity.seed", data_dir);
    size_t n = 0;
    uint8_t *existing = nexus_read_file_all(path, &n);
    if (existing && n >= 32) {
        memcpy(seed_out, existing, 32);
        free(existing);
        return;
    }
    if (existing) free(existing);
    nexus_random_bytes(seed_out, 32);
    nexus_write_file_atomic(path, seed_out, 32);
}

#endif // NEXUS_NATIVE_PERSIST_H
