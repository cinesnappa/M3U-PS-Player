/* Desktop stand-in for the PS4 so the app can be run and screenshotted in tests. */
#define _GNU_SOURCE
#include "../src/platform.h"
#include "../src/util.h"

#include <arpa/inet.h>
#include <dirent.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"

static Canvas g_canvas;
uint64_t host_time_ms = 1000;
uint32_t host_buttons_now;
const char *host_snapshot_path;
int host_present_count;
const char *host_ime_text;  /* text returned by the next keyboard */
const char *host_data_dir = "/tmp/ps4iptv-test";
const char *host_http_root; /* "http://test/x" -> host_http_root/x */
int host_player_state = PLAYER_PLAYING;
int host_player_has_frame = 1;

int plat_init(void) {
    g_canvas.w = 1920;
    g_canvas.h = 1080;
    g_canvas.stride = 1920;
    g_canvas.px = (uint32_t *)calloc(1920 * 1080, 4);
    return 1;
}

Canvas *plat_canvas(void) { return &g_canvas; }

void plat_present(void) {
    host_present_count++;
    if (!host_snapshot_path) return;
    unsigned char *rgb = (unsigned char *)malloc(1920 * 1080 * 3);
    for (int i = 0; i < 1920 * 1080; i++) {
        uint32_t p = g_canvas.px[i];
        rgb[i * 3] = (p >> 16) & 255;
        rgb[i * 3 + 1] = (p >> 8) & 255;
        rgb[i * 3 + 2] = p & 255;
    }
    stbi_write_png(host_snapshot_path, 1920, 1080, 3, rgb, 1920 * 3);
    free(rgb);
    host_snapshot_path = NULL;
}

uint32_t plat_buttons(void) { return host_buttons_now; }
uint64_t plat_now_ms(void) { return host_time_ms; }
void plat_sleep_ms(int ms) { (void)ms; }
const char *plat_data_dir(void) { return host_data_dir; }

int plat_get_ip(char *buf, size_t n) {
    snprintf(buf, n, "192.168.1.42");
    return 1;
}

int looks_binary(const unsigned char *p, size_t n) {
    if (n >= 188 * 2 && p[0] == 0x47 && p[188] == 0x47) return 1;
    size_t lim = n < 4096 ? n : 4096;
    for (size_t i = 0; i < lim; i++) if (p[i] == 0) return 1;
    return 0;
}

int plat_http_get(const char *url, char **out, size_t *outlen, char *err, size_t errlen) {
    const char *pfx = "http://test/";
    if (host_http_root && strncmp(url, pfx, strlen(pfx)) == 0) {
        char p[1024];
        snprintf(p, sizeof(p), "%s/%s", host_http_root, url + strlen(pfx));
        /* "file?a=1&b=2" -> "file_a_1_b_2" if that exists, else "file" */
        char alt[1024];
        snprintf(alt, sizeof(alt), "%s", p);
        for (char *c = alt + strlen(host_http_root); *c; c++) if (*c == '?' || *c == '&' || *c == '=') *c = '_';
        FILE *probe = fopen(alt, "rb");
        if (probe) { fclose(probe); snprintf(p, sizeof(p), "%s", alt); }
        char *q = strchr(p + strlen(host_http_root), '?');
        if (q) *q = 0;
        if (read_whole_file(p, out, outlen, HTTP_GET_MAX)) {
            if (looks_binary((unsigned char *)*out, *outlen)) { free(*out); *out = NULL; return 2; }
            return 1;
        }
    }
    snprintf(err, errlen, "Couldn't reach the server (test stub).\n%s", url);
    return 0;
}

int host_stream_redirect; /* when set, test/redir/X answers 302 -> test/X */
int plat_http_stream(const char *url, HttpSink *sink, char *err, size_t errlen) {
    char *data = NULL;
    size_t len = 0;
    char final_url[1024];
    snprintf(final_url, sizeof(final_url), "%s", url);
    const char *rd = "http://test/redir/";
    if (!strncmp(url, rd, strlen(rd))) snprintf(final_url, sizeof(final_url), "http://test/%s", url + strlen(rd));
    char e2[256];
    int r = plat_http_get(final_url, &data, &len, e2, sizeof(e2));
    if (r == 2) { /* binary: read the file directly */
        char p[1024];
        snprintf(p, sizeof(p), "%s/%s", host_http_root, final_url + strlen("http://test/"));
        p[strcspn(p + strlen(host_http_root), "?") + strlen(host_http_root)] = 0;
        r = read_whole_file(p, &data, &len, HTTP_GET_MAX);
    }
    if (r != 1) { snprintf(err, errlen, "%s", e2); if (sink->on_head) sink->on_head(sink->ctx, 404, -1, final_url); return 404; }
    if (sink->on_head && !sink->on_head(sink->ctx, 200, (long long)len, final_url)) { free(data); return 200; }
    for (size_t off = 0; off < len; off += 4096) {
        int n = (int)(len - off > 4096 ? 4096 : len - off);
        if (!sink->on_data(sink->ctx, data + off, n)) break;
    }
    free(data);
    return 200;
}

int plat_tcp_listen(int port) {
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) return -1;
    int one = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in a = {0};
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(s, (struct sockaddr *)&a, sizeof(a)) < 0 || listen(s, 4) < 0) { close(s); return -1; }
    return s;
}
int plat_tcp_accept(int s) { return accept(s, NULL, NULL); }
int plat_tcp_recv(int s, void *b, int n) { return (int)recv(s, b, (size_t)n, 0); }
int plat_tcp_send(int s, const void *b, int n) { return (int)send(s, b, (size_t)n, 0); }
void plat_tcp_close(int s) { close(s); }

int plat_list_dir(const char *path, DirCb cb, void *ud) {
    char real[1024];
    /* map /mnt/usbN to a test folder */
    if (strncmp(path, "/mnt/usb", 8) == 0) snprintf(real, sizeof(real), "%s/usb%s", host_data_dir, path + 8);
    else snprintf(real, sizeof(real), "%s", path);
    DIR *d = opendir(real);
    if (!d) return 0;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char full[1400];
        snprintf(full, sizeof(full), "%s/%s", real, e->d_name);
        struct stat st;
        if (stat(full, &st) != 0) continue;
        cb(ud, e->d_name, S_ISDIR(st.st_mode), (uint64_t)st.st_size);
    }
    closedir(d);
    return 1;
}

void plat_mkdir(const char *path) { mkdir(path, 0777); }
void plat_remove(const char *path) { unlink(path); }

static int ime_open;
int plat_ime_open(const char *title, const char *initial) {
    (void)title; (void)initial;
    ime_open = 1;
    return 1;
}
int plat_ime_poll(char *out, size_t n) {
    if (!ime_open) return -1;
    ime_open = 0;
    if (!host_ime_text) return -1;
    snprintf(out, n, "%s", host_ime_text);
    return 1;
}

/* Player stub: a synthetic 1280x720 NV12 test card */
static uint8_t *g_nv12;
static char g_url[1024];
int player_open(const char *url) {
    snprintf(g_url, sizeof(g_url), "%s", url);
    if (!g_nv12) {
        int w = 1280, h = 720, pitch = 1280;
        g_nv12 = (uint8_t *)malloc((size_t)pitch * h * 3 / 2);
        static const uint8_t bars[7][3] = {{180, 128, 128}, {162, 44, 142}, {131, 156, 44}, {112, 72, 58},
                                           {84, 184, 198}, {65, 100, 212}, {35, 212, 114}};
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) g_nv12[y * pitch + x] = bars[x * 7 / w][0];
        uint8_t *uv = g_nv12 + pitch * h;
        for (int y = 0; y < h / 2; y++)
            for (int x = 0; x < w; x += 2) {
                uv[y * pitch + x] = bars[x * 7 / w][1];
                uv[y * pitch + x + 1] = bars[x * 7 / w][2];
            }
    }
    return 1;
}
void player_close(void) { g_url[0] = 0; }
int player_state(void) { return g_url[0] ? host_player_state : PLAYER_IDLE; }
int player_get_frame(VideoFrame *f) {
    if (!g_url[0] || !host_player_has_frame) return 0;
    memset(f, 0, sizeof(*f));
    f->data = g_nv12;
    f->width = 1280;
    f->height = 720;
    f->pitch = 1280;
    return 1;
}
const char *player_debug(void) { return "host stub"; }
