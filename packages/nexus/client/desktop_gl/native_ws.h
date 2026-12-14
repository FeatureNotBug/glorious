// Nexus Native Desktop Non-Blocking WebSocket + PKARR Client (`native_ws.h`):
// Supports both plaintext `ws://` (local loopback Iroh relays for fast E2E/LAN testing)
// and OpenSSL TLS `wss://` (public n0 Iroh relays `wss://use1-1.relay.n0.iroh.link/relay`, etc.)
// with RFC 6455 binary framing, client masking, subprotocol negotiation (`iroh-relay-v3/v2/v1`),
// and background non-blocking PKARR HTTP GET/PUT via `libcurl` on a worker pthread.

#ifndef NEXUS_NATIVE_WS_H
#define NEXUS_NATIVE_WS_H

#include <arpa/inet.h>
#include <curl/curl.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/tcp.h>
#include <openssl/err.h>
#include <openssl/rand.h>
#include <openssl/ssl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

static const char *NEXUS_DEFAULT_IROH_RELAYS[] = {
    "wss://use1-1.relay.n0.iroh.link/relay",
    "wss://usw1-1.relay.n0.iroh.link/relay",
    "wss://euc1-1.relay.n0.iroh.link/relay",
    "wss://aps1-1.relay.n0.iroh.link/relay"
};
#define NEXUS_DEFAULT_IROH_RELAY_COUNT 4

typedef enum {
    WS_CLOSED = 0,
    WS_CONNECTING_TCP = 1,
    WS_CONNECTING_TLS = 2,
    WS_HANDSHAKING = 3,
    WS_OPEN = 4
} NexusWsState;

typedef struct {
    NexusWsState state;
    int fd;
    int use_tls;
    SSL_CTX *ssl_ctx;
    SSL *ssl;

    char url[512];
    char host[256];
    char port[16];
    char path[256];
    char protocol[64];

    uint8_t *rx_buf;
    size_t rx_len, rx_cap;

    uint8_t *tx_buf;
    size_t tx_len, tx_cap;

    uint8_t *frag_buf;
    size_t frag_len, frag_cap;
    uint8_t frag_opcode;

    int handshake_sent;
    int just_opened;
    int opened_once;
    uint64_t connect_start_ms;
} NexusWsClient;

static void nexus_b64_encode(const uint8_t *in, size_t len, char *out) {
    static const char tbl[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t j = 0;
    for (size_t i = 0; i < len; i += 3) {
        uint32_t v = ((uint32_t)in[i]) << 16;
        if (i + 1 < len) v |= ((uint32_t)in[i + 1]) << 8;
        if (i + 2 < len) v |= (uint32_t)in[i + 2];
        out[j++] = tbl[(v >> 18) & 63u];
        out[j++] = tbl[(v >> 12) & 63u];
        out[j++] = (i + 1 < len) ? tbl[(v >> 6) & 63u] : '=';
        out[j++] = (i + 2 < len) ? tbl[v & 63u] : '=';
    }
    out[j] = '\0';
}

static int nexus_ws_parse_url(const char *url, int *use_tls, char *host, size_t hcap,
                              char *port, size_t pcap, char *path, size_t pathcap) {
    if (!url || !url[0]) return 0;
    const char *p = NULL;
    if (strncmp(url, "wss://", 6) == 0) {
        *use_tls = 1;
        p = url + 6;
    } else if (strncmp(url, "ws://", 5) == 0) {
        *use_tls = 0;
        p = url + 5;
    } else if (strncmp(url, "https://", 8) == 0) {
        *use_tls = 1;
        p = url + 8;
    } else if (strncmp(url, "http://", 7) == 0) {
        *use_tls = 0;
        p = url + 7;
    } else {
        return 0;
    }

    const char *slash = strchr(p, '/');
    const char *host_end = slash ? slash : (p + strlen(p));
    const char *colon = NULL;
    for (const char *q = p; q < host_end; q++) {
        if (*q == ':') colon = q;
    }
    size_t hlen = colon ? (size_t)(colon - p) : (size_t)(host_end - p);
    if (hlen == 0 || hlen >= hcap) return 0;
    memcpy(host, p, hlen);
    host[hlen] = '\0';

    if (colon) {
        size_t plen = (size_t)(host_end - (colon + 1));
        if (plen == 0 || plen >= pcap) return 0;
        memcpy(port, colon + 1, plen);
        port[plen] = '\0';
    } else {
        snprintf(port, pcap, "%s", *use_tls ? "443" : "80");
    }

    if (slash) {
        snprintf(path, pathcap, "%s", slash);
    } else {
        snprintf(path, pathcap, "/relay");
    }
    return 1;
}

static void nexus_ws_buf_append(uint8_t **buf, size_t *len, size_t *cap,
                                const uint8_t *src, size_t n) {
    if (n == 0) return;
    if (*len + n > *cap) {
        size_t ncap = (*cap == 0) ? 4096 : (*cap * 2);
        while (ncap < *len + n) ncap *= 2;
        uint8_t *nb = (uint8_t *)realloc(*buf, ncap);
        if (!nb) return;
        *buf = nb;
        *cap = ncap;
    }
    memcpy(*buf + *len, src, n);
    *len += n;
}

static void nexus_ws_close(NexusWsClient *ws) {
    if (!ws) return;
    if (ws->ssl) {
        SSL_shutdown(ws->ssl);
        SSL_free(ws->ssl);
        ws->ssl = NULL;
    }
    if (ws->fd >= 0) {
        close(ws->fd);
        ws->fd = -1;
    }
    ws->state = WS_CLOSED;
    ws->rx_len = 0;
    ws->tx_len = 0;
    ws->frag_len = 0;
    ws->handshake_sent = 0;
    ws->just_opened = 0;
}

static void nexus_ws_init(NexusWsClient *ws) {
    memset(ws, 0, sizeof(*ws));
    ws->fd = -1;
    ws->state = WS_CLOSED;
}

static void nexus_ws_destroy(NexusWsClient *ws) {
    nexus_ws_close(ws);
    if (ws->ssl_ctx) {
        SSL_CTX_free(ws->ssl_ctx);
        ws->ssl_ctx = NULL;
    }
    free(ws->rx_buf); ws->rx_buf = NULL; ws->rx_cap = 0;
    free(ws->tx_buf); ws->tx_buf = NULL; ws->tx_cap = 0;
    free(ws->frag_buf); ws->frag_buf = NULL; ws->frag_cap = 0;
}

static int nexus_ws_connect(NexusWsClient *ws, const char *url, uint64_t now_ms) {
    nexus_ws_close(ws);
    ws->opened_once = 0;
    ws->protocol[0] = '\0';
    if (!nexus_ws_parse_url(url, &ws->use_tls, ws->host, sizeof(ws->host),
                            ws->port, sizeof(ws->port), ws->path, sizeof(ws->path))) {
        return 0;
    }
    snprintf(ws->url, sizeof(ws->url), "%s", url);

    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(ws->host, ws->port, &hints, &res) != 0 || !res) {
        return 0;
    }

    int fd = -1;
    for (struct addrinfo *ai = res; ai != NULL; ai = ai->ai_next) {
        fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (fd < 0) continue;
        int flags = fcntl(fd, F_GETFL, 0);
        if (flags >= 0) fcntl(fd, F_SETFL, flags | O_NONBLOCK);
        int one = 1;
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
        int rc = connect(fd, ai->ai_addr, ai->ai_addrlen);
        if (rc == 0 || (rc < 0 && errno == EINPROGRESS)) {
            break;
        }
        close(fd);
        fd = -1;
    }
    freeaddrinfo(res);
    if (fd < 0) return 0;

    ws->fd = fd;
    ws->connect_start_ms = now_ms;
    ws->state = WS_CONNECTING_TCP;
    return 1;
}

static ssize_t nexus_ws_raw_read(NexusWsClient *ws, uint8_t *dst, size_t cap, int *would_block) {
    *would_block = 0;
    if (ws->use_tls) {
        if (!ws->ssl) return -1;
        int n = SSL_read(ws->ssl, dst, (int)cap);
        if (n > 0) return (ssize_t)n;
        int err = SSL_get_error(ws->ssl, n);
        if (err == SSL_ERROR_WANT_READ || err == SSL_ERROR_WANT_WRITE) {
            *would_block = 1;
            return 0;
        }
        return -1;
    } else {
        ssize_t n = recv(ws->fd, dst, cap, 0);
        if (n > 0) return n;
        if (n == 0) return -1;
        if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
            *would_block = 1;
            return 0;
        }
        return -1;
    }
}

static ssize_t nexus_ws_raw_write(NexusWsClient *ws, const uint8_t *src, size_t len, int *would_block) {
    *would_block = 0;
    if (ws->use_tls) {
        if (!ws->ssl) return -1;
        int n = SSL_write(ws->ssl, src, (int)len);
        if (n > 0) return (ssize_t)n;
        int err = SSL_get_error(ws->ssl, n);
        if (err == SSL_ERROR_WANT_READ || err == SSL_ERROR_WANT_WRITE) {
            *would_block = 1;
            return 0;
        }
        return -1;
    } else {
        ssize_t n = send(ws->fd, src, len, MSG_NOSIGNAL);
        if (n > 0) return n;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
            *would_block = 1;
            return 0;
        }
        return -1;
    }
}

static void nexus_ws_flush_tx(NexusWsClient *ws) {
    while (ws->tx_len > 0) {
        int wb = 0;
        ssize_t n = nexus_ws_raw_write(ws, ws->tx_buf, ws->tx_len, &wb);
        if (n > 0) {
            size_t rem = ws->tx_len - (size_t)n;
            if (rem > 0) memmove(ws->tx_buf, ws->tx_buf + n, rem);
            ws->tx_len = rem;
        } else if (wb) {
            break;
        } else {
            nexus_ws_close(ws);
            break;
        }
    }
}

static void nexus_ws_send_frame(NexusWsClient *ws, uint8_t opcode, const uint8_t *payload, size_t len) {
    if (ws->state != WS_OPEN) return;
    uint8_t hdr[14];
    size_t hlen = 0;
    hdr[hlen++] = (uint8_t)(0x80u | (opcode & 0x0fu));
    if (len < 126) {
        hdr[hlen++] = (uint8_t)(0x80u | len);
    } else if (len < 65536) {
        hdr[hlen++] = (uint8_t)(0x80u | 126u);
        hdr[hlen++] = (uint8_t)((len >> 8) & 0xffu);
        hdr[hlen++] = (uint8_t)(len & 0xffu);
    } else {
        hdr[hlen++] = (uint8_t)(0x80u | 127u);
        for (int b = 7; b >= 0; b--) {
            hdr[hlen++] = (uint8_t)(((uint64_t)len >> (b * 8)) & 0xffu);
        }
    }
    uint8_t mask[4];
    if (RAND_bytes(mask, 4) != 1) {
        mask[0] = 0x5au; mask[1] = 0xa5u; mask[2] = 0x3cu; mask[3] = 0xc3u;
    }
    memcpy(hdr + hlen, mask, 4);
    hlen += 4;
    nexus_ws_buf_append(&ws->tx_buf, &ws->tx_len, &ws->tx_cap, hdr, hlen);
    if (len > 0 && payload) {
        size_t start = ws->tx_len;
        nexus_ws_buf_append(&ws->tx_buf, &ws->tx_len, &ws->tx_cap, payload, len);
        if (ws->tx_len >= start + len) {
            for (size_t i = 0; i < len; i++) {
                ws->tx_buf[start + i] ^= mask[i & 3u];
            }
        }
    }
    nexus_ws_flush_tx(ws);
}

static void nexus_ws_send_binary(NexusWsClient *ws, const uint8_t *payload, size_t len) {
    nexus_ws_send_frame(ws, 0x02u, payload, len);
}

typedef void (*NexusWsFrameCb)(const uint8_t *data, size_t len, void *user);

static void nexus_ws_poll(NexusWsClient *ws, uint64_t now_ms, NexusWsFrameCb on_bin, void *user) {
    if (!ws || ws->state == WS_CLOSED) return;

    if (ws->state != WS_OPEN && now_ms > ws->connect_start_ms + 8000ULL) {
        nexus_ws_close(ws);
        return;
    }

    if (ws->state == WS_CONNECTING_TCP) {
        fd_set wfds;
        FD_ZERO(&wfds);
        FD_SET(ws->fd, &wfds);
        struct timeval tv = {0, 0};
        int r = select(ws->fd + 1, NULL, &wfds, NULL, &tv);
        if (r < 0) { nexus_ws_close(ws); return; }
        if (r == 0) return;
        int err = 0;
        socklen_t elen = sizeof(err);
        if (getsockopt(ws->fd, SOL_SOCKET, SO_ERROR, &err, &elen) != 0 || err != 0) {
            nexus_ws_close(ws);
            return;
        }
        if (ws->use_tls) {
            if (!ws->ssl_ctx) {
                ws->ssl_ctx = SSL_CTX_new(TLS_client_method());
                if (ws->ssl_ctx) SSL_CTX_set_default_verify_paths(ws->ssl_ctx);
            }
            if (!ws->ssl_ctx) { nexus_ws_close(ws); return; }
            ws->ssl = SSL_new(ws->ssl_ctx);
            if (!ws->ssl) { nexus_ws_close(ws); return; }
            SSL_set_tlsext_host_name(ws->ssl, ws->host);
            SSL_set_fd(ws->ssl, ws->fd);
            ws->state = WS_CONNECTING_TLS;
        } else {
            ws->state = WS_HANDSHAKING;
        }
    }

    if (ws->state == WS_CONNECTING_TLS) {
        int rc = SSL_connect(ws->ssl);
        if (rc == 1) {
            ws->state = WS_HANDSHAKING;
        } else {
            int err = SSL_get_error(ws->ssl, rc);
            if (err != SSL_ERROR_WANT_READ && err != SSL_ERROR_WANT_WRITE) {
                nexus_ws_close(ws);
                return;
            }
            return;
        }
    }

    if (ws->state == WS_HANDSHAKING) {
        if (!ws->handshake_sent) {
            uint8_t key_raw[16];
            if (RAND_bytes(key_raw, 16) != 1) {
                for (int i = 0; i < 16; i++) key_raw[i] = (uint8_t)(i * 17 + 3);
            }
            char key_b64[32];
            nexus_b64_encode(key_raw, 16, key_b64);
            char host_hdr[300];
            int default_port = (ws->use_tls && strcmp(ws->port, "443") == 0) ||
                               (!ws->use_tls && strcmp(ws->port, "80") == 0);
            if (default_port) {
                snprintf(host_hdr, sizeof(host_hdr), "%s", ws->host);
            } else {
                snprintf(host_hdr, sizeof(host_hdr), "%s:%s", ws->host, ws->port);
            }
            char req[1024];
            int n = snprintf(
                req, sizeof(req),
                "GET %s HTTP/1.1\r\n"
                "Host: %s\r\n"
                "Upgrade: websocket\r\n"
                "Connection: Upgrade\r\n"
                "Sec-WebSocket-Key: %s\r\n"
                "Sec-WebSocket-Version: 13\r\n"
                "Sec-WebSocket-Protocol: iroh-relay-v3, iroh-relay-v2, iroh-relay-v1\r\n\r\n",
                ws->path, host_hdr, key_b64
            );
            nexus_ws_buf_append(&ws->tx_buf, &ws->tx_len, &ws->tx_cap,
                                (const uint8_t *)req, (size_t)n);
            ws->handshake_sent = 1;
        }
        nexus_ws_flush_tx(ws);
        if (ws->state == WS_CLOSED) return;

        uint8_t tmp[4096];
        for (int iter = 0; iter < 4; iter++) {
            int wb = 0;
            ssize_t n = nexus_ws_raw_read(ws, tmp, sizeof(tmp), &wb);
            if (n > 0) {
                nexus_ws_buf_append(&ws->rx_buf, &ws->rx_len, &ws->rx_cap, tmp, (size_t)n);
            } else if (wb) {
                break;
            } else {
                nexus_ws_close(ws);
                return;
            }
        }
        if (ws->rx_len >= 4) {
            size_t hdr_end = 0;
            for (size_t i = 0; i + 3 < ws->rx_len; i++) {
                if (ws->rx_buf[i] == '\r' && ws->rx_buf[i + 1] == '\n' &&
                    ws->rx_buf[i + 2] == '\r' && ws->rx_buf[i + 3] == '\n') {
                    hdr_end = i + 4;
                    break;
                }
            }
            if (hdr_end > 0) {
                char *hdr = (char *)malloc(hdr_end + 1);
                if (!hdr) { nexus_ws_close(ws); return; }
                memcpy(hdr, ws->rx_buf, hdr_end);
                hdr[hdr_end] = '\0';
                int is_101 = (strstr(hdr, " 101 ") != NULL || strncmp(hdr, "HTTP/1.1 101", 12) == 0);
                snprintf(ws->protocol, sizeof(ws->protocol), "iroh-relay-v3");
                for (char *p = hdr; *p; p++) {
                    if (strncasecmp(p, "Sec-WebSocket-Protocol:", 23) == 0) {
                        char *v = p + 23;
                        while (*v == ' ' || *v == '\t') v++;
                        size_t k = 0;
                        while (v[k] && v[k] != '\r' && v[k] != '\n' && k + 1 < sizeof(ws->protocol)) {
                            ws->protocol[k] = v[k];
                            k++;
                        }
                        ws->protocol[k] = '\0';
                        break;
                    }
                }
                free(hdr);
                if (!is_101) {
                    nexus_ws_close(ws);
                    return;
                }
                size_t rem = ws->rx_len - hdr_end;
                if (rem > 0) memmove(ws->rx_buf, ws->rx_buf + hdr_end, rem);
                ws->rx_len = rem;
                ws->state = WS_OPEN;
                ws->just_opened = 1;
                ws->opened_once = 1;
            }
        }
        if (ws->state != WS_OPEN) return;
    }

    // WS_OPEN: flush outgoing + drain incoming RFC 6455 frames
    nexus_ws_flush_tx(ws);
    if (ws->state == WS_CLOSED) return;

    uint8_t tmp[16384];
    for (int iter = 0; iter < 8; iter++) {
        int wb = 0;
        ssize_t n = nexus_ws_raw_read(ws, tmp, sizeof(tmp), &wb);
        if (n > 0) {
            nexus_ws_buf_append(&ws->rx_buf, &ws->rx_len, &ws->rx_cap, tmp, (size_t)n);
        } else if (wb) {
            break;
        } else {
            nexus_ws_close(ws);
            return;
        }
    }

    // Parse complete frames
    while (ws->state == WS_OPEN && ws->rx_len >= 2) {
        uint8_t b0 = ws->rx_buf[0];
        uint8_t b1 = ws->rx_buf[1];
        int fin = (b0 & 0x80u) != 0;
        uint8_t op = (uint8_t)(b0 & 0x0fu);
        int masked = (b1 & 0x80u) != 0;
        uint64_t plen = (uint64_t)(b1 & 0x7fu);
        size_t off = 2;
        if (plen == 126) {
            if (ws->rx_len < off + 2) break;
            plen = ((uint64_t)ws->rx_buf[off] << 8) | (uint64_t)ws->rx_buf[off + 1];
            off += 2;
        } else if (plen == 127) {
            if (ws->rx_len < off + 8) break;
            plen = 0;
            for (int k = 0; k < 8; k++) plen = (plen << 8) | (uint64_t)ws->rx_buf[off + k];
            off += 8;
        }
        uint8_t mask[4] = {0, 0, 0, 0};
        if (masked) {
            if (ws->rx_len < off + 4) break;
            memcpy(mask, ws->rx_buf + off, 4);
            off += 4;
        }
        if (plen > 16ULL * 1024ULL * 1024ULL) {
            nexus_ws_close(ws);
            return;
        }
        if (ws->rx_len < off + (size_t)plen) break;

        uint8_t *payload = ws->rx_buf + off;
        if (masked) {
            for (size_t i = 0; i < (size_t)plen; i++) payload[i] ^= mask[i & 3u];
        }

        if (op == 0x08u) {
            // Close frame
            nexus_ws_send_frame(ws, 0x08u, NULL, 0);
            nexus_ws_close(ws);
            return;
        } else if (op == 0x09u) {
            // Ping -> Pong
            nexus_ws_send_frame(ws, 0x0au, payload, (size_t)plen);
        } else if (op == 0x0au) {
            // Pong -> ignore
        } else if (op == 0x02u || op == 0x01u || op == 0x00u) {
            if (op != 0x00u) {
                ws->frag_len = 0;
                ws->frag_opcode = op;
            }
            if (fin && ws->frag_len == 0) {
                if (op == 0x02u && on_bin) on_bin(payload, (size_t)plen, user);
            } else {
                nexus_ws_buf_append(&ws->frag_buf, &ws->frag_len, &ws->frag_cap,
                                    payload, (size_t)plen);
                if (fin) {
                    if (ws->frag_opcode == 0x02u && on_bin) {
                        on_bin(ws->frag_buf, ws->frag_len, user);
                    }
                    ws->frag_len = 0;
                }
            }
        }

        size_t consumed = off + (size_t)plen;
        size_t rem = ws->rx_len - consumed;
        if (rem > 0) memmove(ws->rx_buf, ws->rx_buf + consumed, rem);
        ws->rx_len = rem;
    }
}

// =========================================================================
// Async Background PKARR HTTP GET/PUT Worker (`libcurl` on pthread)
// =========================================================================

typedef struct {
    int busy;
    int done;
    int is_put;
    int ok;
    char url[512];
    uint8_t *req_body;
    size_t req_len;
    uint8_t *resp_body;
    size_t resp_len;
    size_t resp_cap;
    pthread_t thread;
    pthread_mutex_t mu;
} NexusPkarrJob;

static size_t nexus_curl_write_cb(char *ptr, size_t size, size_t nmemb, void *userdata) {
    NexusPkarrJob *job = (NexusPkarrJob *)userdata;
    size_t n = size * nmemb;
    if (job->resp_len + n > 65536) return 0;
    nexus_ws_buf_append(&job->resp_body, &job->resp_len, &job->resp_cap, (const uint8_t *)ptr, n);
    return n;
}

static size_t nexus_curl_read_cb(char *dst, size_t size, size_t nmemb, void *userdata) {
    struct { const uint8_t *buf; size_t len; size_t off; } *r =
        (void *)userdata;
    size_t cap = size * nmemb;
    size_t rem = r->len - r->off;
    size_t n = rem < cap ? rem : cap;
    if (n > 0) {
        memcpy(dst, r->buf + r->off, n);
        r->off += n;
    }
    return n;
}

static void *nexus_pkarr_thread_fn(void *arg) {
    NexusPkarrJob *job = (NexusPkarrJob *)arg;
    CURL *curl = curl_easy_init();
    int ok = 0;
    if (curl) {
        curl_easy_setopt(curl, CURLOPT_URL, job->url);
        curl_easy_setopt(curl, CURLOPT_TIMEOUT, 4L);
        curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 3L);
        curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, nexus_curl_write_cb);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, job);
        struct { const uint8_t *buf; size_t len; size_t off; } rctx = {
            job->req_body, job->req_len, 0
        };
        if (job->is_put) {
            curl_easy_setopt(curl, CURLOPT_UPLOAD, 1L);
            curl_easy_setopt(curl, CURLOPT_READFUNCTION, nexus_curl_read_cb);
            curl_easy_setopt(curl, CURLOPT_READDATA, &rctx);
            curl_easy_setopt(curl, CURLOPT_INFILESIZE_LARGE, (curl_off_t)job->req_len);
        }
        CURLcode rc = curl_easy_perform(curl);
        long code = 0;
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &code);
        ok = (rc == CURLE_OK && code >= 200 && code < 300);
        curl_easy_cleanup(curl);
    }
    pthread_mutex_lock(&job->mu);
    job->ok = ok;
    job->done = 1;
    pthread_mutex_unlock(&job->mu);
    return NULL;
}

static void nexus_pkarr_init(NexusPkarrJob *job) {
    memset(job, 0, sizeof(*job));
    pthread_mutex_init(&job->mu, NULL);
}

static void nexus_pkarr_destroy(NexusPkarrJob *job) {
    if (job->busy) {
        pthread_join(job->thread, NULL);
        job->busy = 0;
    }
    free(job->req_body); job->req_body = NULL;
    free(job->resp_body); job->resp_body = NULL;
    pthread_mutex_destroy(&job->mu);
}

static int nexus_pkarr_start(NexusPkarrJob *job, const char *url, int is_put,
                             const uint8_t *body, size_t body_len) {
    if (!job || !url || !url[0] || job->busy) return 0;
    snprintf(job->url, sizeof(job->url), "%s", url);
    job->is_put = is_put;
    job->done = 0;
    job->ok = 0;
    job->resp_len = 0;
    free(job->req_body);
    job->req_body = NULL;
    job->req_len = 0;
    if (is_put && body && body_len > 0) {
        job->req_body = (uint8_t *)malloc(body_len);
        if (!job->req_body) return 0;
        memcpy(job->req_body, body, body_len);
        job->req_len = body_len;
    }
    job->busy = 1;
    if (pthread_create(&job->thread, NULL, nexus_pkarr_thread_fn, job) != 0) {
        job->busy = 0;
        return 0;
    }
    return 1;
}

static int nexus_pkarr_poll_done(NexusPkarrJob *job) {
    if (!job || !job->busy) return 0;
    pthread_mutex_lock(&job->mu);
    int d = job->done;
    pthread_mutex_unlock(&job->mu);
    if (!d) return 0;
    pthread_join(job->thread, NULL);
    job->busy = 0;
    return 1;
}

#endif // NEXUS_NATIVE_WS_H
