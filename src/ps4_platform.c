/* PS4 implementation of platform.h (OpenOrbis toolchain). */
#include "platform.h"
#include "app.h"
#include "util.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include <orbis/CommonDialog.h>
#include <orbis/ImeDialog.h>
#include <orbis/Http.h>
#include <orbis/Net.h>
#include <orbis/NetCtl.h>
#include <orbis/Pad.h>
#include <orbis/Ssl.h>
#include <orbis/Sysmodule.h>
#include <orbis/SystemService.h>
#include <orbis/UserService.h>
#include <orbis/VideoOut.h>
#include <orbis/libkernel.h>

#define W 1920
#define H 1080

/* ---------------------------------------------------------------- video */
static int g_video = -1;
static OrbisKernelEqueue g_flipq;
static void *g_fb[2];
static int g_cur;
static int64_t g_flip_id;
static Canvas g_canvas;
static int g_user = -1;

static int video_init(void) {
    g_video = sceVideoOutOpen(ORBIS_VIDEO_USER_MAIN, ORBIS_VIDEO_OUT_BUS_MAIN, 0, NULL);
    if (g_video < 0) return 0;
    if (sceKernelCreateEqueue(&g_flipq, "iptv flip") < 0) return 0;
    sceVideoOutAddFlipEvent(g_flipq, g_video, NULL);

    size_t fbsize = (size_t)W * H * 4;
    size_t align = 0x200000;
    size_t total = (fbsize * 2 + align - 1) / align * align;
    off_t off = 0;
    if (sceKernelAllocateDirectMemory(0, sceKernelGetDirectMemorySize(), total, align, ORBIS_KERNEL_WC_GARLIC, &off) < 0) return 0;
    void *mem = NULL;
    if (sceKernelMapDirectMemory(&mem, total, 0x33, 0, off, align) < 0) return 0;
    memset(mem, 0, total);
    g_fb[0] = mem;
    g_fb[1] = (char *)mem + fbsize;

    OrbisVideoOutBufferAttribute attr;
    memset(&attr, 0, sizeof(attr));
    sceVideoOutSetBufferAttribute(&attr, 0x80000000 /* A8R8G8B8 sRGB */, 1 /* linear */, 0, W, H, W);
    if (sceVideoOutRegisterBuffers(g_video, 0, g_fb, 2, &attr) != 0) return 0;
    sceVideoOutSetFlipRate(g_video, 0);

    g_canvas.w = W;
    g_canvas.h = H;
    g_canvas.stride = W;
    g_canvas.px = (uint32_t *)aligned_alloc(64, (size_t)W * H * 4);
    if (!g_canvas.px) return 0;
    memset(g_canvas.px, 0, (size_t)W * H * 4);
    return 1;
}

Canvas *plat_canvas(void) { return &g_canvas; }

static void wait_flip(int64_t id) {
    for (int guard = 0; guard < 8; guard++) {
        OrbisVideoOutFlipStatus st;
        memset(&st, 0, sizeof(st));
        sceVideoOutGetFlipStatus(g_video, &st);
        if (st.flipArg >= id) return;
        OrbisKernelEvent ev;
        int n = 0;
        OrbisKernelUseconds timeout = 50000;
        sceKernelWaitEqueue(g_flipq, &ev, 1, &n, &timeout);
    }
}

void plat_present(void) {
    memcpy(g_fb[g_cur], g_canvas.px, (size_t)W * H * 4);
    g_flip_id++;
    sceVideoOutSubmitFlip(g_video, g_cur, ORBIS_VIDEO_OUT_FLIP_VSYNC, g_flip_id);
    wait_flip(g_flip_id);
    g_cur ^= 1;
}

/* ---------------------------------------------------------------- pad */
static int g_pad = -1;

uint32_t plat_buttons(void) {
    if (g_pad < 0) {
        static uint64_t last_try;
        uint64_t now = plat_now_ms();
        if (now - last_try < 1000) return 0;
        last_try = now;
        g_pad = scePadOpen(g_user, 0, 0, NULL);
        if (g_pad < 0) return 0;
    }
    OrbisPadData d;
    memset(&d, 0, sizeof(d));
    if (scePadReadState(g_pad, &d) != 0 || !d.connected) return 0;
    uint32_t b = 0, p = d.buttons;
    if (p & ORBIS_PAD_BUTTON_UP) b |= BTN_UP;
    if (p & ORBIS_PAD_BUTTON_DOWN) b |= BTN_DOWN;
    if (p & ORBIS_PAD_BUTTON_LEFT) b |= BTN_LEFT;
    if (p & ORBIS_PAD_BUTTON_RIGHT) b |= BTN_RIGHT;
    if (p & ORBIS_PAD_BUTTON_CROSS) b |= BTN_CROSS;
    if (p & ORBIS_PAD_BUTTON_CIRCLE) b |= BTN_CIRCLE;
    if (p & ORBIS_PAD_BUTTON_SQUARE) b |= BTN_SQUARE;
    if (p & ORBIS_PAD_BUTTON_TRIANGLE) b |= BTN_TRIANGLE;
    if (p & ORBIS_PAD_BUTTON_L1) b |= BTN_L1;
    if (p & ORBIS_PAD_BUTTON_R1) b |= BTN_R1;
    if (p & ORBIS_PAD_BUTTON_L2) b |= BTN_L2;
    if (p & ORBIS_PAD_BUTTON_R2) b |= BTN_R2;
    if (p & ORBIS_PAD_BUTTON_OPTIONS) b |= BTN_OPTIONS;
    if (p & ORBIS_PAD_BUTTON_L3) b |= BTN_L3;
    if (p & ORBIS_PAD_BUTTON_R3) b |= BTN_R3;
    if (p & ORBIS_PAD_BUTTON_TOUCH_PAD) b |= BTN_TOUCH;
    /* left stick acts like the d-pad */
    if (d.leftStick.y < 40) b |= BTN_UP;
    if (d.leftStick.y > 215) b |= BTN_DOWN;
    if (d.leftStick.x < 40) b |= BTN_LEFT;
    if (d.leftStick.x > 215) b |= BTN_RIGHT;
    return b;
}

/* ---------------------------------------------------------------- time, files */
uint64_t plat_now_ms(void) { return sceKernelGetProcessTime() / 1000; }
void plat_sleep_ms(int ms) { sceKernelUsleep((uint32_t)ms * 1000); }
const char *plat_data_dir(void) { return "/data/ps4iptv"; }
void plat_mkdir(const char *path) { sceKernelMkdir(path, 0777); }
void plat_remove(const char *path) { sceKernelUnlink(path); }

#define PS4_O_DIRECTORY 0x00020000

struct ps4_dirent {
    uint32_t d_fileno;
    uint16_t d_reclen;
    uint8_t  d_type;
    uint8_t  d_namlen;
    char     d_name[256];
};

int plat_list_dir(const char *path, DirCb cb, void *ud) {
    int fd = sceKernelOpen(path, 0 | PS4_O_DIRECTORY, 0);
    if (fd < 0) return 0;
    char *buf = (char *)malloc(16384);
    if (!buf) { sceKernelClose(fd); return 0; }
    for (;;) {
        int n = sceKernelGetdents(fd, buf, 16384);
        if (n <= 0) break;
        int pos = 0;
        while (pos < n) {
            struct ps4_dirent *e = (struct ps4_dirent *)(buf + pos);
            if (e->d_reclen == 0) break;
            pos += e->d_reclen;
            if (e->d_fileno == 0) continue;
            char name[257];
            int nl = e->d_namlen < 256 ? e->d_namlen : 256;
            memcpy(name, e->d_name, (size_t)nl);
            name[nl] = 0;
            if (!strcmp(name, ".") || !strcmp(name, "..")) continue;
            int is_dir = e->d_type == 4;
            uint64_t size = 0;
            if (!is_dir) {
                char full[1024];
                snprintf(full, sizeof(full), "%s/%s", path, name);
                FILE *f = fopen(full, "rb");
                if (f) {
                    fseek(f, 0, SEEK_END);
                    long s = ftell(f);
                    size = s > 0 ? (uint64_t)s : 0;
                    fclose(f);
                }
            }
            cb(ud, name, is_dir, size);
        }
    }
    free(buf);
    sceKernelClose(fd);
    return 1;
}

/* ---------------------------------------------------------------- network */
static int g_net_mem = -1, g_ssl_ctx = -1, g_http_ctx = -1;

int ps4_http_context(void) { return g_http_ctx; }
int ps4_ssl_context(void) { return g_ssl_ctx; }

static void net_init(void) {
    sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_NET);
    sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_NETCTL);
    sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_SSL);
    sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_HTTP);
    sceNetInit();
    g_net_mem = sceNetPoolCreate("iptvnet", 64 * 1024, 0);
    sceNetCtlInit();
    g_ssl_ctx = sceSslInit(512 * 1024);
    g_http_ctx = sceHttpInit(g_net_mem, g_ssl_ctx, 1024 * 1024);
}

int plat_get_ip(char *buf, size_t n) {
    OrbisNetCtlInfo info;
    memset(&info, 0, sizeof(info));
    buf[0] = 0;
    if (sceNetCtlGetInfo(ORBIS_NET_CTL_INFO_IP_ADDRESS, &info) < 0) return 0;
    if (!info.ip_address[0] || !strcmp(info.ip_address, "0.0.0.0")) return 0;
    snprintf(buf, n, "%s", info.ip_address);
    return 1;
}

int looks_binary(const unsigned char *p, size_t n) {
    if (n >= 188 * 2 && p[0] == 0x47 && p[188] == 0x47) return 1; /* MPEG-TS */
    if (n >= 8 && !memcmp(p + 4, "ftyp", 4)) return 1;             /* MP4 */
    if (n >= 4 && p[0] == 0x1A && p[1] == 0x45 && p[2] == 0xDF && p[3] == 0xA3) return 1; /* MKV */
    size_t lim = n < 4096 ? n : 4096;
    for (size_t i = 0; i < lim; i++) if (p[i] == 0) return 1;
    return 0;
}

static int skip_ssl_check(int id, unsigned int err, void *const certs[], int n, void *arg) {
    (void)id; (void)err; (void)certs; (void)n; (void)arg;
    return 1;
}

/* Plain-English text for PS4 network error codes */
static const char *net_error_text(unsigned code) {
    if ((code & 0xFFFFFF00u) == 0x80410100u) {
        switch (code & 0xFF) {
        case 61: return "The server refused the connection.";
        case 60: return "The server took too long to answer.";
        case 64: case 65: return "The server can't be reached from your network.";
        case 54: return "The server closed the connection.";
        }
    }
    if (code >= 0x804101E0u && code <= 0x804101FFu) return "The server's name couldn't be found (DNS).";
    if ((code & 0xFFFF0000u) == 0x80950000u) return "The secure (https) connection failed.";
    return "Couldn't reach the server.";
}

static int http_get_once(const char *url, const char *ua, char **out, size_t *outlen, char *err, size_t errlen,
                         int *conn_failed, int *status_out) {
    int ret = 0, tpl = -1, conn = -1, req = -1;
    *conn_failed = 0;
    *status_out = 0;
    unsigned char *chunk = NULL;
    Buf b = {0};
    if (g_http_ctx < 0) {
        snprintf(err, errlen, "The PS4 network library didn't start. Restart the app and try again.");
        return 0;
    }
    tpl = sceHttpCreateTemplate(g_http_ctx, ua, ORBIS_HTTP_VERSION_1_1, 1);
    if (tpl < 0) { snprintf(err, errlen, "Network error (0x%08X).", (unsigned)tpl); goto done; }
    sceHttpsSetSslCallback(tpl, skip_ssl_check, NULL);
    sceHttpSetConnectTimeOut(tpl, 20 * 1000000);
    sceHttpSetResolveTimeOut(tpl, 15 * 1000000);
    sceHttpSetRecvTimeOut(tpl, 30 * 1000000);
    sceHttpSetAutoRedirect(tpl, 1);

    conn = sceHttpCreateConnectionWithURL(tpl, url, true);
    if (conn < 0) {
        *conn_failed = 1;
        snprintf(err, errlen, "That link doesn't look right. Check it and try again.\n%s", url);
        goto done;
    }
    req = sceHttpCreateRequestWithURL(conn, ORBIS_METHOD_GET, url, 0);
    if (req < 0) { snprintf(err, errlen, "That link doesn't look right.\n%s", url); goto done; }
    int r = sceHttpSendRequest(req, NULL, 0);
    if (r < 0) {
        *conn_failed = 1;
        snprintf(err, errlen, "%s (error 0x%08X)\n%s", net_error_text((unsigned)r), (unsigned)r, url);
        goto done;
    }
    int32_t status = 0;
    sceHttpGetStatusCode(req, &status);
    *status_out = status;
    if (status == 401 || status == 403) {
        snprintf(err, errlen, "The server refused access (error %d). The link may be wrong or your subscription "
                              "may have ended.", (int)status);
        goto done;
    }
    if (status == 404) { snprintf(err, errlen, "Nothing was found at that link (error 404)."); goto done; }
    if (status == 884) {
        snprintf(err, errlen, "The IPTV server refused the request (code 884). Providers send this when they "
                              "don't recognise the app, or when downloading the playlist is switched off.");
        goto done;
    }
    if (status < 200 || status >= 300) { snprintf(err, errlen, "The server answered with error %d.", (int)status); goto done; }

    const int CHUNK = 65536;
    chunk = (unsigned char *)malloc(CHUNK);
    if (!chunk) { snprintf(err, errlen, "Not enough memory."); goto done; }
    int first = 1;
    for (;;) {
        int n = sceHttpReadData(req, chunk, CHUNK);
        if (n < 0) { snprintf(err, errlen, "The download was interrupted (error 0x%08X).", (unsigned)n); goto done; }
        if (n == 0) break;
        if (first) {
            first = 0;
            if (looks_binary(chunk, (size_t)n)) { ret = 2; goto done; }
        }
        if (b.len + (size_t)n > HTTP_GET_MAX) { snprintf(err, errlen, "The playlist is too big (over 96 MB)."); goto done; }
        if (!buf_append(&b, chunk, (size_t)n)) { snprintf(err, errlen, "Not enough memory for this playlist."); goto done; }
    }
    if (!b.data) buf_append(&b, "", 0);
    *out = b.data;
    *outlen = b.len;
    b.data = NULL;
    ret = 1;
done:
    free(chunk);
    buf_free(&b);
    if (req >= 0) sceHttpDeleteRequest(req);
    if (conn >= 0) sceHttpDeleteConnection(conn);
    if (tpl >= 0) sceHttpDeleteTemplate(tpl);
    return ret;
}

/* Apps the request can introduce itself as. Some IPTV servers only answer
 * the apps they recognise (code 884 / 403). The one that worked is reused. */
static const char *const g_uas[] = {
    "VLC/3.0.20 LibVLC/3.0.20",
    "IPTVSmartersPlayer",
    "TiviMate/5.1.6 (Android 11)",
    "okhttp/4.12.0",
    "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36",
};
#define N_UAS ((int)(sizeof(g_uas) / sizeof(g_uas[0])))
static int g_ua_ok;

static int refused_status(int s) { return s == 884 || s == 401 || s == 403 || s == 405 || s == 406 || s == 451 || s == 400; }

static int http_get_ua_cycle(const char *url, char **out, size_t *outlen, char *err, size_t errlen, int *conn_failed) {
    int status = 0, r = 0;
    char first_err[512] = "";
    for (int k = 0; k < N_UAS; k++) {
        int ui = (g_ua_ok + k) % N_UAS;
        r = http_get_once(url, g_uas[ui], out, outlen, err, errlen, conn_failed, &status);
        if (r != 0) { g_ua_ok = ui; return r; }
        if (k == 0) snprintf(first_err, sizeof(first_err), "%s", err);
        if (*conn_failed || !refused_status(status)) break;
    }
    if (first_err[0]) snprintf(err, errlen, "%s", first_err);
    return r;
}

/* Try the link; if an https link can't connect, try plain http too
 * (many IPTV servers only answer on http). */
int plat_http_get(const char *url, char **out, size_t *outlen, char *err, size_t errlen) {
    int conn_failed = 0;
    int r = http_get_ua_cycle(url, out, outlen, err, errlen, &conn_failed);
    if (r != 0 || !conn_failed || strncasecmp(url, "https://", 8) != 0) return r;
    size_t n = strlen(url) + 1;
    char *alt = (char *)malloc(n);
    if (!alt) return 0;
    snprintf(alt, n, "http://%s", url + 8);
    char err2[512];
    r = http_get_ua_cycle(alt, out, outlen, err2, sizeof(err2), &conn_failed);
    free(alt);
    if (r == 0) {
        size_t l = strlen(err);
        snprintf(err + l, errlen - l, "\n\nPlain http:// didn't work either: %s", err2);
    }
    return r;
}

/* ---- streaming GET with manual redirects (for the stream relay) ---- */
static void resolve_location(const char *base, const char *loc, char *out, size_t n) {
    if (strstr(loc, "://")) { snprintf(out, n, "%s", loc); return; }
    const char *sch = strstr(base, "://");
    if (!sch) { snprintf(out, n, "%s", loc); return; }
    if (loc[0] == '/' && loc[1] == '/') { snprintf(out, n, "%.*s:%s", (int)(sch - base), base, loc); return; }
    const char *hs = sch + 3;
    size_t hl = strcspn(hs, "/?#");
    if (loc[0] == '/') { snprintf(out, n, "%.*s%s", (int)(hs + hl - base), base, loc); return; }
    size_t bl = strcspn(base, "?#"), cut = (size_t)(hs + hl - base);
    for (size_t i = cut; i < bl; i++) if (base[i] == '/') cut = i + 1;
    snprintf(out, n, "%.*s%s%s", (int)cut, base, cut == (size_t)(hs + hl - base) ? "/" : "", loc);
}

static int header_value(const char *hdr, size_t len, const char *name, char *out, size_t n) {
    size_t nl = strlen(name);
    const char *p = hdr, *end = hdr + len;
    while (p < end) {
        const char *e = memchr(p, '\n', (size_t)(end - p));
        if (!e) e = end;
        if ((size_t)(e - p) > nl + 1 && strncasecmp(p, name, nl) == 0 && p[nl] == ':') {
            const char *v = p + nl + 1;
            while (v < e && (*v == ' ' || *v == '\t')) v++;
            size_t vl = (size_t)(e - v);
            while (vl && (v[vl - 1] == '\r' || v[vl - 1] == ' ')) vl--;
            if (vl >= n) vl = n - 1;
            memcpy(out, v, vl);
            out[vl] = 0;
            return 1;
        }
        p = e + 1;
    }
    return 0;
}

int plat_http_stream(const char *url_in, HttpSink *sink, char *err, size_t errlen) {
    char url[2048];
    snprintf(url, sizeof(url), "%s", url_in);
    unsigned char *chunk = NULL;
    int status = 0, tried_http = 0, ua_k = 0;
    err[0] = 0;
    if (g_http_ctx < 0) { snprintf(err, errlen, "network not started"); return 0; }
    for (int hop = 0; hop < 8; hop++) {
        int tpl = -1, conn = -1, req = -1;
        const char *ua = g_uas[(g_ua_ok + ua_k) % N_UAS];
        tpl = sceHttpCreateTemplate(g_http_ctx, ua, ORBIS_HTTP_VERSION_1_1, 1);
        if (tpl < 0) { snprintf(err, errlen, "template 0x%08X", (unsigned)tpl); break; }
        sceHttpsSetSslCallback(tpl, skip_ssl_check, NULL);
        sceHttpSetConnectTimeOut(tpl, 15 * 1000000);
        sceHttpSetResolveTimeOut(tpl, 10 * 1000000);
        sceHttpSetRecvTimeOut(tpl, 20 * 1000000);
        sceHttpSetAutoRedirect(tpl, 0);
        conn = sceHttpCreateConnectionWithURL(tpl, url, true);
        int r = conn < 0 ? conn : (req = sceHttpCreateRequestWithURL(conn, ORBIS_METHOD_GET, url, 0));
        if (r >= 0) r = sceHttpSendRequest(req, NULL, 0);
        if (r < 0) {
            snprintf(err, errlen, "%s (0x%08X)", net_error_text((unsigned)r), (unsigned)r);
            if (req >= 0) sceHttpDeleteRequest(req);
            if (conn >= 0) sceHttpDeleteConnection(conn);
            sceHttpDeleteTemplate(tpl);
            if (!tried_http && strncasecmp(url, "https://", 8) == 0) {
                char alt[2048];
                snprintf(alt, sizeof(alt), "http://%s", url + 8);
                snprintf(url, sizeof(url), "%s", alt);
                tried_http = 1;
                continue;
            }
            status = 0;
            break;
        }
        int32_t st = 0;
        sceHttpGetStatusCode(req, &st);
        status = st;
        if (st == 301 || st == 302 || st == 303 || st == 307 || st == 308) {
            char *hdr = NULL;
            size_t hl = 0;
            char loc[2048] = "";
            if (sceHttpGetAllResponseHeaders(req, &hdr, &hl) >= 0 && hdr) header_value(hdr, hl, "Location", loc, sizeof(loc));
            sceHttpDeleteRequest(req); sceHttpDeleteConnection(conn); sceHttpDeleteTemplate(tpl);
            if (!loc[0]) { snprintf(err, errlen, "redirect without Location"); break; }
            char next[2048];
            resolve_location(url, loc, next, sizeof(next));
            snprintf(url, sizeof(url), "%s", next);
            continue;
        }
        if (refused_status(st) && ua_k + 1 < N_UAS) {
            sceHttpDeleteRequest(req); sceHttpDeleteConnection(conn); sceHttpDeleteTemplate(tpl);
            ua_k++;
            hop--;
            continue;
        }
        if (st >= 200 && st < 300) g_ua_ok = (g_ua_ok + ua_k) % N_UAS;
        int32_t res = 0;
        size_t clen = 0;
        long long cl = -1;
        if (sceHttpGetResponseContentLength(req, &res, &clen) >= 0 && res == 0) cl = (long long)clen;
        int go = sink->on_head ? sink->on_head(sink->ctx, st, cl, url) : 1;
        if (go && st >= 200 && st < 300) {
            if (!chunk) chunk = (unsigned char *)malloc(65536);
            while (chunk) {
                int n = sceHttpReadData(req, chunk, 65536);
                if (n <= 0) { if (n < 0) snprintf(err, errlen, "read 0x%08X", (unsigned)n); break; }
                if (!sink->on_data(sink->ctx, chunk, n)) { sceHttpAbortRequest(req); break; }
            }
        }
        sceHttpDeleteRequest(req); sceHttpDeleteConnection(conn); sceHttpDeleteTemplate(tpl);
        break;
    }
    free(chunk);
    return status;
}

/* PS4 sockets (BSD layout) */
typedef struct {
    uint8_t  sin_len;
    uint8_t  sin_family;
    uint16_t sin_port;
    uint32_t sin_addr;
    uint16_t sin_vport;
    char     sin_zero[6];
} Ps4SockaddrIn;

#define PS4_SOL_SOCKET    0xffff
#define PS4_SO_REUSEADDR  0x0004
#define PS4_SO_RCVTIMEO   0x1006
#define PS4_SO_SNDTIMEO   0x1005

int plat_tcp_listen(int port) {
    int s = sceNetSocket("iptv_httpd", ORBIS_NET_AF_INET, ORBIS_NET_SOCK_STREAM, 0);
    if (s < 0) return -1;
    int one = 1;
    sceNetSetsockopt(s, PS4_SOL_SOCKET, PS4_SO_REUSEADDR, &one, sizeof(one));
    Ps4SockaddrIn a;
    memset(&a, 0, sizeof(a));
    a.sin_len = sizeof(a);
    a.sin_family = ORBIS_NET_AF_INET;
    a.sin_port = sceNetHtons((uint16_t)port);
    a.sin_addr = 0;
    if (sceNetBind(s, (OrbisNetSockaddr *)&a, sizeof(a)) < 0 || sceNetListen(s, 4) < 0) {
        sceNetSocketClose(s);
        return -1;
    }
    return s;
}

int plat_tcp_accept(int s) {
    int c = sceNetAccept(s, NULL, NULL);
    if (c < 0) return -1;
    int tmo = 8 * 1000000;
    sceNetSetsockopt(c, PS4_SOL_SOCKET, PS4_SO_RCVTIMEO, &tmo, sizeof(tmo));
    sceNetSetsockopt(c, PS4_SOL_SOCKET, PS4_SO_SNDTIMEO, &tmo, sizeof(tmo));
    return c;
}
int plat_tcp_recv(int s, void *b, int n) { return sceNetRecv(s, b, (size_t)n, 0); }
int plat_tcp_send(int s, const void *b, int n) { return sceNetSend(s, b, (size_t)n, 0); }
void plat_tcp_close(int s) { sceNetSocketClose(s); }

/* ---------------------------------------------------------------- keyboard */
static uint16_t g_ime_buf[2049];
static uint16_t g_ime_title[128];
static int g_ime_ready, g_ime_open;

int plat_ime_open(const char *title, const char *initial) {
    if (!g_ime_ready) {
        sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_COMMON_DIALOG);
        sceSysmoduleLoadModule(ORBIS_SYSMODULE_IME_DIALOG);
        sceCommonDialogInitialize();
        g_ime_ready = 1;
    }
    memset(g_ime_buf, 0, sizeof(g_ime_buf));
    utf8_to_utf16(initial ? initial : "", g_ime_buf, 2048);
    utf8_to_utf16(title, g_ime_title, 127);

    OrbisImeDialogSetting s;
    memset(&s, 0, sizeof(s));
    s.userId = (uint32_t)g_user;
    s.type = ORBIS_TYPE_TYPE_URL;
    s.supportedLanguages = 0;
    s.enterLabel = ORBIS_BUTTON_LABEL_GO;
    s.inputMethod = ORBIS__DEFAULT;
    s.maxTextLength = 2048;
    s.inputTextBuffer = (wchar_t *)g_ime_buf;  /* the PS4 uses 16-bit characters */
    s.posx = W / 2.0f;
    s.posy = H / 2.0f;
    s.horizontalAlignment = ORBIS_H_CENTER;
    s.verticalAlignment = ORBIS_V_CENTER;
    s.title = (const wchar_t *)g_ime_title;
    int r = sceImeDialogInit(&s, NULL);
    if (r < 0) return 0;
    g_ime_open = 1;
    return 1;
}

int plat_ime_poll(char *out, size_t n) {
    if (!g_ime_open) return -1;
    OrbisDialogStatus st = sceImeDialogGetStatus();
    if (st == ORBIS_DIALOG_STATUS_RUNNING) return 0;
    int rc = -1;
    if (st == ORBIS_DIALOG_STATUS_STOPPED) {
        OrbisDialogResult res;
        memset(&res, 0, sizeof(res));
        sceImeDialogGetResult(&res);
        if (res.endstatus == ORBIS_DIALOG_OK) {
            utf16_to_utf8(g_ime_buf, out, n);
            rc = 1;
        }
    }
    sceImeDialogTerm();
    g_ime_open = 0;
    return rc;
}

/* ---------------------------------------------------------------- init / main */
int ps4_player_init(int user);

int plat_init(void) {
    OrbisUserServiceInitializeParams up;
    up.priority = 700;
    sceUserServiceInitialize(&up);
    sceUserServiceGetInitialUser(&g_user);
    scePadInit();
    if (!video_init()) return 0;
    net_init();
    ps4_player_init(g_user);
    sceSystemServiceHideSplashScreen();
    return 1;
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    if (!plat_init()) {
        printf("[iptv] platform init failed\n");
        for (;;) sceKernelUsleep(1000000);
    }
    app_init();
    for (;;) app_frame();
    return 0;
}
