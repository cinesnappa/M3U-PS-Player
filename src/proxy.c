#include "proxy.h"
#include "platform.h"
#include "util.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static int g_port;
static int g_sock = -1;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;

/* ---------------- id -> upstream url table (ring) ---------------- */
#define MAP_SIZE 4096
static char *g_map[MAP_SIZE];
static unsigned g_next_id = 1;

static unsigned map_add(const char *url) {
    pthread_mutex_lock(&g_lock);
    unsigned id = g_next_id++;
    unsigned slot = id % MAP_SIZE;
    free(g_map[slot]);
    g_map[slot] = str_dup(url);
    pthread_mutex_unlock(&g_lock);
    return id;
}

static char *map_get(unsigned id) {
    char *r = NULL;
    pthread_mutex_lock(&g_lock);
    if (id && id < g_next_id && g_next_id - id <= MAP_SIZE && g_map[id % MAP_SIZE]) r = str_dup(g_map[id % MAP_SIZE]);
    pthread_mutex_unlock(&g_lock);
    return r;
}

/* ---------------- request log for the info overlay ---------------- */
#define LOG_LINES 6
static char g_log[LOG_LINES][160];
static int g_log_n;
static unsigned g_req_count, g_ok_count;
static unsigned long long g_bytes;
static char g_debug[LOG_LINES * 170 + 128];

static void logf_(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
#include <stdarg.h>
static void logf_(const char *fmt, ...) {
    pthread_mutex_lock(&g_lock);
    if (g_log_n == LOG_LINES) {
        memmove(g_log[0], g_log[1], sizeof(g_log[0]) * (LOG_LINES - 1));
        g_log_n--;
    }
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g_log[g_log_n++], sizeof(g_log[0]), fmt, ap);
    va_end(ap);
    pthread_mutex_unlock(&g_lock);
}

void proxy_new_session(void) {
    pthread_mutex_lock(&g_lock);
    g_log_n = 0;
    g_req_count = g_ok_count = 0;
    g_bytes = 0;
    pthread_mutex_unlock(&g_lock);
}

const char *proxy_debug(void) {
    pthread_mutex_lock(&g_lock);
    int n = snprintf(g_debug, sizeof(g_debug), "Relay: %u requests, %u ok, %.1f MB", g_req_count, g_ok_count,
                     g_bytes / 1048576.0);
    for (int i = 0; i < g_log_n && n < (int)sizeof(g_debug) - 2; i++)
        n += snprintf(g_debug + n, sizeof(g_debug) - (size_t)n, "\n  %s", g_log[i]);
    pthread_mutex_unlock(&g_lock);
    return g_debug;
}

/* ---------------- urls ---------------- */
void proxy_resolve(const char *base, const char *ref, char *out, size_t n) {
    if (strstr(ref, "://")) { snprintf(out, n, "%s", ref); return; }
    const char *sch = strstr(base, "://");
    if (!sch) { snprintf(out, n, "%s", ref); return; }
    if (ref[0] == '/' && ref[1] == '/') { snprintf(out, n, "%.*s:%s", (int)(sch - base), base, ref); return; }
    const char *hs = sch + 3;
    size_t hl = strcspn(hs, "/?#");
    size_t host_end = (size_t)(hs + hl - base);
    if (ref[0] == '/') { snprintf(out, n, "%.*s%s", (int)host_end, base, ref); return; }
    size_t bl = strcspn(base, "?#"), cut = host_end;
    for (size_t i = host_end; i < bl; i++) if (base[i] == '/') cut = i + 1;
    snprintf(out, n, "%.*s%s%s", (int)cut, base, cut == host_end ? "/" : "", ref);
}

static const char *ext_for(const char *url) {
    size_t len = strcspn(url, "?#");
    size_t dot = 0, slash = 0;
    for (size_t i = 0; i < len; i++) { if (url[i] == '/') slash = i; if (url[i] == '.') dot = i; }
    if (dot > slash) {
        const char *e = url + dot;
        size_t el = len - dot;
        if (el == 5 && !strncasecmp(e, ".m3u8", 5)) return ".m3u8";
        if (el == 4 && !strncasecmp(e, ".m3u", 4)) return ".m3u8";
        if (el == 4 && !strncasecmp(e, ".aac", 4)) return ".aac";
        if ((el == 4 && !strncasecmp(e, ".mp4", 4)) || (el == 4 && !strncasecmp(e, ".m4s", 4))) return ".mp4";
        if (el == 4 && !strncasecmp(e, ".key", 4)) return ".key";
        if (el == 4 && !strncasecmp(e, ".vtt", 4)) return ".vtt";
    }
    return ".ts";
}

int proxy_url(const char *upstream, char *out, size_t n) {
    if (!g_port) return 0;
    unsigned id = map_add(upstream);
    snprintf(out, n, "http://127.0.0.1:%d/r/%u%s", g_port, id, ext_for(upstream));
    return 1;
}

/* ---------------- playlist rewriting ---------------- */
static void append_proxied(Buf *out, const char *final_url, const char *ref, size_t rl) {
    char refz[2048], abs_[2048], prox[128];
    if (rl >= sizeof(refz)) rl = sizeof(refz) - 1;
    memcpy(refz, ref, rl);
    refz[rl] = 0;
    proxy_resolve(final_url, refz, abs_, sizeof(abs_));
    if (proxy_url(abs_, prox, sizeof(prox))) buf_append_str(out, prox);
    else buf_append_str(out, abs_);
}

char *proxy_rewrite_playlist(const char *text, size_t len, const char *final_url, size_t *out_len) {
    Buf out = {0};
    size_t pos = 0;
    while (pos < len) {
        size_t e = pos;
        while (e < len && text[e] != '\n') e++;
        const char *line = text + pos;
        size_t ll = e - pos;
        if (ll && line[ll - 1] == '\r') ll--;
        pos = e + 1;
        size_t a = 0;
        while (a < ll && (line[a] == ' ' || line[a] == '\t')) a++;
        if (a == ll) { buf_append_str(&out, "\n"); continue; }
        if (line[a] == '#') {
            /* tags may carry URI="..." (keys, audio renditions, init maps) */
            const char *u = NULL;
            for (size_t i = a; i + 5 <= ll; i++) if (!strncmp(line + i, "URI=\"", 5)) { u = line + i + 5; break; }
            if (u) {
                const char *q = memchr(u, '"', (size_t)(line + ll - u));
                if (q) {
                    buf_append(&out, line, (size_t)(u - line));
                    append_proxied(&out, final_url, u, (size_t)(q - u));
                    buf_append(&out, q, (size_t)(line + ll - q));
                    buf_append_str(&out, "\n");
                    continue;
                }
            }
            buf_append(&out, line, ll);
            buf_append_str(&out, "\n");
            continue;
        }
        size_t b = ll;
        while (b > a && (line[b - 1] == ' ' || line[b - 1] == '\t')) b--;
        append_proxied(&out, final_url, line + a, b - a);
        buf_append_str(&out, "\n");
    }
    if (!out.data) buf_append(&out, "", 0);
    *out_len = out.len;
    return out.data;
}

/* ---------------- serving one request ---------------- */
typedef struct {
    int sock;
    int sent_head;       /* response header sent to the player */
    int playlist;        /* buffering a playlist to rewrite */
    int decided;
    int status;
    long long clen;
    char final_url[2048];
    Buf pl;
    unsigned long long bytes;
    int client_gone;
} Conn;

static int send_all(int s, const void *p, size_t n) {
    const char *c = (const char *)p;
    while (n) {
        int w = plat_tcp_send(s, c, (int)(n > 65536 ? 65536 : n));
        if (w <= 0) return 0;
        c += w;
        n -= (size_t)w;
    }
    return 1;
}

static int on_head(void *ctx, int status, long long cl, const char *final_url) {
    Conn *c = (Conn *)ctx;
    c->status = status;
    c->clen = cl;
    snprintf(c->final_url, sizeof(c->final_url), "%s", final_url);
    return 1;
}

static int looks_playlist(const unsigned char *p, int n) {
    int i = 0;
    if (n >= 3 && p[0] == 0xEF && p[1] == 0xBB && p[2] == 0xBF) i = 3;
    while (i < n && (p[i] == ' ' || p[i] == '\r' || p[i] == '\n' || p[i] == '\t')) i++;
    return n - i >= 7 && !memcmp(p + i, "#EXTM3U", 7);
}

static int on_data(void *ctx, const void *data, int n) {
    Conn *c = (Conn *)ctx;
    if (!c->decided) {
        c->decided = 1;
        c->playlist = looks_playlist((const unsigned char *)data, n);
        if (!c->playlist) {
            char h[256];
            int hl;
            if (c->clen >= 0)
                hl = snprintf(h, sizeof(h), "HTTP/1.1 200 OK\r\nContent-Type: video/mp2t\r\nContent-Length: %lld\r\n"
                                            "Connection: close\r\n\r\n", c->clen);
            else
                hl = snprintf(h, sizeof(h), "HTTP/1.1 200 OK\r\nContent-Type: video/mp2t\r\nConnection: close\r\n\r\n");
            if (!send_all(c->sock, h, (size_t)hl)) { c->client_gone = 1; return 0; }
            c->sent_head = 1;
        }
    }
    c->bytes += (unsigned)n;
    if (c->playlist) {
        if (c->pl.len + (size_t)n > 8 * 1024 * 1024) return 0;
        return buf_append(&c->pl, data, (size_t)n);
    }
    if (!send_all(c->sock, data, (size_t)n)) { c->client_gone = 1; return 0; }
    return 1;
}

static void short_name(const char *url, char *out, size_t n) {
    size_t len = strcspn(url, "?#");
    size_t s = 0;
    for (size_t i = 0; i < len; i++) if (url[i] == '/') s = i + 1;
    snprintf(out, n, "%.*s", (int)(len - s > 40 ? 40 : len - s), url + s);
}

static void *conn_main(void *arg) {
    int sock = (int)(intptr_t)arg;
    char req[8192];
    int got = 0;
    while (got < (int)sizeof(req) - 1) {
        int r = plat_tcp_recv(sock, req + got, (int)sizeof(req) - 1 - got);
        if (r <= 0) break;
        got += r;
        req[got] = 0;
        if (strstr(req, "\r\n\r\n")) break;
    }
    req[got] = 0;
    unsigned id = 0;
    char *upstream = NULL;
    if (!strncmp(req, "GET /r/", 7) || !strncmp(req, "HEAD /r/", 8)) {
        id = (unsigned)strtoul(strstr(req, "/r/") + 3, NULL, 10);
        upstream = map_get(id);
    }
    if (!upstream) {
        const char *nf = "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
        send_all(sock, nf, strlen(nf));
        plat_tcp_close(sock);
        return NULL;
    }
    pthread_mutex_lock(&g_lock);
    g_req_count++;
    pthread_mutex_unlock(&g_lock);

    Conn c;
    memset(&c, 0, sizeof(c));
    c.sock = sock;
    c.clen = -1;
    HttpSink sink = {on_head, on_data, &c};
    char err[256] = "";
    int st = plat_http_stream(upstream, &sink, err, sizeof(err));
    char nm[64];
    short_name(upstream, nm, sizeof(nm));

    if (c.playlist && st >= 200 && st < 300) {
        size_t ol = 0;
        char *rw = proxy_rewrite_playlist(c.pl.data ? c.pl.data : "", c.pl.len, c.final_url[0] ? c.final_url : upstream, &ol);
        char h[256];
        int hl = snprintf(h, sizeof(h), "HTTP/1.1 200 OK\r\nContent-Type: application/vnd.apple.mpegurl\r\n"
                                        "Content-Length: %zu\r\nCache-Control: no-cache\r\nConnection: close\r\n\r\n", ol);
        send_all(sock, h, (size_t)hl);
        send_all(sock, rw, ol);
        free(rw);
        logf_("%s  %d  playlist %zu B", nm, st, c.pl.len);
    } else if (c.sent_head) {
        logf_("%s  %d  %.2f MB%s", nm, st, c.bytes / 1048576.0, c.client_gone ? " (player closed)" : "");
    } else {
        char h[200];
        int code = st >= 400 ? st : 502;
        int hl = snprintf(h, sizeof(h), "HTTP/1.1 %d Upstream\r\nContent-Length: 0\r\nConnection: close\r\n\r\n", code);
        send_all(sock, h, (size_t)hl);
        logf_("%s  FAILED %d %s", nm, st, err);
    }
    if (st >= 200 && st < 300) {
        pthread_mutex_lock(&g_lock);
        g_ok_count++;
        g_bytes += c.bytes;
        pthread_mutex_unlock(&g_lock);
    }
    buf_free(&c.pl);
    free(upstream);
    plat_tcp_close(sock);
    return NULL;
}

static void *accept_main(void *arg) {
    (void)arg;
    for (;;) {
        int c = plat_tcp_accept(g_sock);
        if (c < 0) { plat_sleep_ms(50); continue; }
        pthread_t t;
        if (thread_start(&t, conn_main, (void *)(intptr_t)c, 512 * 1024) == 0) pthread_detach(t);
        else plat_tcp_close(c);
    }
    return NULL;
}

int proxy_start(void) {
    if (g_port) return g_port;
    static const int ports[] = {18080, 18081, 18082, 28080, 38080};
    for (unsigned i = 0; i < sizeof(ports) / sizeof(ports[0]); i++) {
        g_sock = plat_tcp_listen(ports[i]);
        if (g_sock >= 0) { g_port = ports[i]; break; }
    }
    if (g_sock < 0) return 0;
    pthread_t t;
    if (thread_start(&t, accept_main, NULL, 256 * 1024) != 0) return 0;
    pthread_detach(t);
    return g_port;
}
