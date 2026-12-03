#include "httpd.h"
#include "platform.h"
#include "util.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define MAX_BODY (32 * 1024 * 1024)

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static char *g_pending;
static int   g_port;
static int   g_sock = -1;

static const char PAGE_HEAD[] =
    "<!doctype html><html><head><meta charset=utf-8>"
    "<meta name=viewport content='width=device-width,initial-scale=1'>"
    "<title>PS4 IPTV Player</title><style>"
    "body{margin:0;font-family:-apple-system,Segoe UI,Roboto,sans-serif;background:#0d1320;color:#e8edf7}"
    ".w{max-width:560px;margin:0 auto;padding:24px 18px}"
    "h1{font-size:24px;margin:8px 0 4px}p{color:#9fb0cc;line-height:1.45;margin:8px 0}"
    "input{width:100%;box-sizing:border-box;margin-top:10px;border-radius:12px;border:1px solid #2a3a57;"
    "background:#141d2e;color:#fff;font-size:16px;padding:14px}"
    "textarea{width:100%;box-sizing:border-box;min-height:140px;border-radius:12px;border:1px solid #2a3a57;"
    "background:#141d2e;color:#fff;font-size:16px;padding:12px}"
    "button{width:100%;margin-top:14px;padding:16px;border:0;border-radius:12px;background:#2f7cf6;color:#fff;"
    "font-size:18px;font-weight:600}"
    ".ok{background:#123a26;border:1px solid #1f7a4a;padding:14px;border-radius:12px;margin-top:14px}"
    "small{color:#6f819f}</style></head><body><div class=w>";

static const char PAGE_FORM[] =
    "<h1>Send to your PS4</h1>"
    "<p>Paste your playlist link (.m3u or .m3u8). A single channel link works too, "
    "and so does the whole playlist text.</p>"
    "<form method=post action=/send>"
    "<textarea name=link autofocus placeholder='http://example.com/playlist.m3u8'></textarea>"
    "<button type=submit>Send to PS4</button></form>"
    "<h1 style='margin-top:34px'>Xtream Codes login</h1>"
    "<p>Or enter the server, username and password from your IPTV provider.</p>"
    "<form method=post action=/xtream>"
    "<input name=server placeholder='Server, e.g. http://example.com:8080' autocapitalize=off autocorrect=off>"
    "<input name=username placeholder='Username' autocapitalize=off autocorrect=off>"
    "<input name=password placeholder='Password' autocapitalize=off autocorrect=off>"
    "<button type=submit>Send login to PS4</button></form>"
    "<p><small>Your phone and PS4 need to be on the same Wi-Fi network.</small></p>";

static const char PAGE_OK[] =
    "<h1>Sent!</h1><div class=ok>Your PS4 is loading it now. Look at your TV.</div>"
    "<p><a style='color:#7fb0ff' href='/'>Send another link</a></p>";

static const char PAGE_EMPTY[] =
    "<h1>Nothing was pasted</h1><p>Paste a link into the box first.</p>"
    "<p><a style='color:#7fb0ff' href='/'>Try again</a></p>";

static const char PAGE_TAIL[] = "</div></body></html>";

static char *make_response(int code, const char *status, const char *body_mid, int *len) {
    Buf body = {0};
    buf_append_str(&body, PAGE_HEAD);
    buf_append_str(&body, body_mid);
    buf_append_str(&body, PAGE_TAIL);
    char head[256];
    int hl = snprintf(head, sizeof(head),
                      "HTTP/1.1 %d %s\r\nContent-Type: text/html; charset=utf-8\r\n"
                      "Content-Length: %zu\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n",
                      code, status, body.len);
    Buf out = {0};
    buf_append(&out, head, (size_t)hl);
    buf_append(&out, body.data, body.len);
    buf_free(&body);
    *len = (int)out.len;
    return out.data;
}

static void set_pending(char *text) {
    pthread_mutex_lock(&g_lock);
    free(g_pending);
    g_pending = text;
    pthread_mutex_unlock(&g_lock);
}

int httpd_take(char **text) {
    pthread_mutex_lock(&g_lock);
    char *p = g_pending;
    g_pending = NULL;
    pthread_mutex_unlock(&g_lock);
    if (!p) return 0;
    *text = p;
    return 1;
}

/* Extract a form field from an x-www-form-urlencoded body */
static char *form_field(const char *body, int len, const char *name) {
    size_t nl = strlen(name);
    const char *p = body, *end = body + len;
    while (p < end) {
        const char *amp = memchr(p, '&', (size_t)(end - p));
        const char *fe = amp ? amp : end;
        if ((size_t)(fe - p) > nl && strncmp(p, name, nl) == 0 && p[nl] == '=') {
            char *v = str_ndup(p + nl + 1, (size_t)(fe - p - nl - 1));
            if (v) url_decode_inplace(v);
            return v;
        }
        p = fe + 1;
    }
    return NULL;
}

char *httpd_handle_request(const char *req, int reqlen, int *resp_len) {
    const char *hdr_end = NULL;
    for (int i = 0; i + 3 < reqlen; i++) {
        if (req[i] == '\r' && req[i + 1] == '\n' && req[i + 2] == '\r' && req[i + 3] == '\n') { hdr_end = req + i + 4; break; }
    }
    if (!hdr_end) return make_response(400, "Bad Request", "<h1>Bad request</h1>", resp_len);

    int is_post = strncmp(req, "POST ", 5) == 0;
    const char *path = strchr(req, ' ');
    path = path ? path + 1 : "/";

    if (is_post && strncmp(path, "/send", 5) == 0) {
        const char *body = hdr_end;
        int blen = reqlen - (int)(hdr_end - req);
        char *link = form_field(body, blen, "link");
        if (!link) {
            /* allow raw text/plain posts too */
            link = str_ndup(body, (size_t)blen);
        }
        if (link) str_trim_inplace(link);
        if (!link || !*link) {
            free(link);
            return make_response(200, "OK", PAGE_EMPTY, resp_len);
        }
        set_pending(link);
        return make_response(200, "OK", PAGE_OK, resp_len);
    }
    if (is_post && strncmp(path, "/xtream", 7) == 0) {
        const char *body = hdr_end;
        int blen = reqlen - (int)(hdr_end - req);
        char *sv = form_field(body, blen, "server"), *us = form_field(body, blen, "username"),
             *pw = form_field(body, blen, "password");
        char *resp = NULL;
        if (sv && us && pw) { str_trim_inplace(sv); str_trim_inplace(us); str_trim_inplace(pw); }
        if (!sv || !us || !pw || !*sv || !*us || !*pw) {
            resp = make_response(200, "OK", "<h1>Something's missing</h1><p>Fill in the server, username and password.</p>"
                                            "<p><a style='color:#7fb0ff' href='/'>Try again</a></p>", resp_len);
        } else {
            Buf b = {0};
            buf_append_str(&b, XTREAM_MARK);
            buf_append_str(&b, sv); buf_append_str(&b, "\n");
            buf_append_str(&b, us); buf_append_str(&b, "\n");
            buf_append_str(&b, pw);
            set_pending(b.data);
            resp = make_response(200, "OK", PAGE_OK, resp_len);
        }
        free(sv); free(us); free(pw);
        return resp;
    }
    if (strncmp(path, "/favicon", 8) == 0) {
        const char *nf = "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
        *resp_len = (int)strlen(nf);
        return str_dup(nf);
    }
    return make_response(200, "OK", PAGE_FORM, resp_len);
}

static long content_length(const char *hdr, int hlen) {
    const char *p = hdr, *end = hdr + hlen;
    while (p < end) {
        const char *nl = memchr(p, '\n', (size_t)(end - p));
        if (!nl) break;
        if (strncasecmp(p, "Content-Length:", 15) == 0) return strtol(p + 15, NULL, 10);
        p = nl + 1;
    }
    return 0;
}

static void serve_client(int c) {
    Buf in = {0};
    static char tmp[16384]; /* only one client at a time */
    int hdr_len = -1;
    long need = -1;
    for (;;) {
        int n = plat_tcp_recv(c, tmp, sizeof(tmp));
        if (n <= 0) break;
        if (!buf_append(&in, tmp, (size_t)n)) break;
        if (hdr_len < 0) {
            char *e = in.data ? strstr(in.data, "\r\n\r\n") : NULL;
            if (e) {
                hdr_len = (int)(e - in.data) + 4;
                need = content_length(in.data, hdr_len);
                if (need < 0 || need > MAX_BODY) need = 0;
            } else if (in.len > 65536) {
                break;
            }
        }
        if (hdr_len >= 0 && (long)in.len >= hdr_len + need) break;
    }
    if (in.len > 0 && hdr_len >= 0) {
        int rl = 0;
        char *resp = httpd_handle_request(in.data, (int)in.len, &rl);
        if (resp) {
            int off = 0;
            while (off < rl) {
                int s = plat_tcp_send(c, resp + off, rl - off);
                if (s <= 0) break;
                off += s;
            }
            free(resp);
        }
    }
    buf_free(&in);
    plat_tcp_close(c);
}

static void *server_main(void *arg) {
    (void)arg;
    for (;;) {
        int c = plat_tcp_accept(g_sock);
        if (c < 0) { plat_sleep_ms(200); continue; }
        serve_client(c);
    }
    return NULL;
}

int httpd_start(void) {
    if (g_port) return g_port;
    static const int ports[] = {8080, 8088, 8181, 8888, 9080};
    for (unsigned i = 0; i < sizeof(ports) / sizeof(ports[0]); i++) {
        g_sock = plat_tcp_listen(ports[i]);
        if (g_sock >= 0) { g_port = ports[i]; break; }
    }
    if (g_sock < 0) return 0;
    pthread_t t;
    if (thread_start(&t, server_main, NULL, 1024 * 1024) != 0) return 0;
    pthread_detach(t);
    return g_port;
}

int httpd_port(void) { return g_port; }
