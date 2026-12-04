/* Desktop tests: unit checks plus a scripted walk through every screen with screenshots. */
#define _GNU_SOURCE
#include "../src/app.h"
#include "../src/httpd.h"
#include "../src/m3u.h"
#include "../src/platform.h"
#include "../src/util.h"
#include "../src/yuv.h"
#include "../src/xtream.h"
#include "../src/proxy.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

extern uint64_t host_time_ms;
extern uint32_t host_buttons_now;
extern const char *host_snapshot_path;
extern const char *host_ime_text;
extern const char *host_data_dir;
extern const char *host_http_root;
extern int host_player_state, host_player_has_frame;

void build_try_list(const char *url);
const char *try_url_at(int i);
int try_relay_at(int i);
static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static void frames(int n) {
    for (int i = 0; i < n; i++) {
        host_time_ms += 16;
        app_frame();
        usleep(500);
    }
}
static void press(uint32_t b) {
    host_buttons_now = b;
    frames(1);
    host_buttons_now = 0;
    frames(1);
}
static void snap(const char *name) {
    static char path[256];
    snprintf(path, sizeof(path), "/home/claude/ps4iptv/host/shots/%s.png", name);
    host_snapshot_path = path;
    /* force a redraw by nudging a frame with no input */
    frames(1);
    if (host_snapshot_path) { /* nothing was drawn this frame: press a no-op button */
        host_buttons_now = BTN_TOUCH; frames(1); host_buttons_now = 0; frames(1);
    }
    printf("  shot %s\n", name);
}

static void phone_post(int port, const char *path, const char *body) {
    int s = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = {0};
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    CHECK(connect(s, (struct sockaddr *)&a, sizeof(a)) == 0);
    char hdr[256];
    int hl = snprintf(hdr, sizeof(hdr), "POST %s HTTP/1.1\r\nHost: x\r\nContent-Length: %zu\r\n\r\n", path, strlen(body));
    send(s, hdr, (size_t)hl, 0);
    send(s, body, strlen(body), 0);
    char resp[16384];
    int n = 0, r;
    while ((r = (int)recv(s, resp + n, sizeof(resp) - 1 - (size_t)n, 0)) > 0) n += r;
    resp[n] = 0;
    CHECK(strstr(resp, "Sent!") != NULL);
    close(s);
}

/* plain GET against 127.0.0.1:port, returns malloc'd full response */
static char *http_get_local(const char *url, size_t *len) {
    int port = 0;
    char path[512];
    if (sscanf(url, "http://127.0.0.1:%d%511s", &port, path) != 2) return NULL;
    int s = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = {0};
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(s, (struct sockaddr *)&a, sizeof(a)) != 0) { close(s); return NULL; }
    char rq[700];
    int rl = snprintf(rq, sizeof(rq), "GET %s HTTP/1.1\r\nHost: x\r\nUser-Agent: Lavf\r\n\r\n", path);
    send(s, rq, (size_t)rl, 0);
    Buf b = {0};
    char tmp[8192];
    int r;
    while ((r = (int)recv(s, tmp, sizeof(tmp), 0)) > 0) buf_append(&b, tmp, (size_t)r);
    close(s);
    *len = b.len;
    return b.data;
}

static int file_exists(const char *p) { FILE *f = fopen(p, "rb"); if (f) fclose(f); return f != NULL; }

static void phone_send(int port, const char *link) {
    int s = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = {0};
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    CHECK(connect(s, (struct sockaddr *)&a, sizeof(a)) == 0);
    Buf body = {0};
    buf_append_str(&body, "link=");
    for (const char *p = link; *p; p++) {
        char t[4];
        if ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || *p == '.' || *p == '-') {
            t[0] = *p; t[1] = 0;
        } else snprintf(t, sizeof(t), "%%%02X", (unsigned char)*p);
        buf_append_str(&body, t);
    }
    char hdr[256];
    int hl = snprintf(hdr, sizeof(hdr),
                      "POST /send HTTP/1.1\r\nHost: x\r\nContent-Type: application/x-www-form-urlencoded\r\n"
                      "Content-Length: %zu\r\n\r\n", body.len);
    send(s, hdr, (size_t)hl, 0);
    send(s, body.data, body.len, 0);
    char resp[8192];
    int n = 0, r;
    while ((r = (int)recv(s, resp + n, sizeof(resp) - 1 - (size_t)n, 0)) > 0) n += r;
    resp[n] = 0;
    CHECK(strstr(resp, "Sent!") != NULL);
    close(s);
    buf_free(&body);
}

static void wait_loaded(void) {
    for (int i = 0; i < 400; i++) frames(1);
}

static void write_file(const char *path, const char *text) {
    FILE *f = fopen(path, "wb");
    fputs(text, f);
    fclose(f);
}

static void unit_tests(void) {
    printf("unit tests\n");
    const char *t =
        "\xEF\xBB\xBF#EXTM3U x-tvg-url=\"http://epg\"\n"
        "#EXTINF:-1 tvg-id=\"bbc1\" tvg-name=\"BBC One\" tvg-logo=\"http://l/bbc1.png\" group-title=\"UK, Entertainment\",BBC One HD\r\n"
        "http://srv/live/u/p/1.m3u8\r\n"
        "#EXTINF:-1 group-title=\"Sports\",Sky Sports, Main Event\n"
        "#EXTVLCOPT:http-user-agent=VLC\n"
        "http://srv/live/u/p/2.ts\n"
        "\n"
        "#EXTINF:-1,No Group Channel\n"
        "relative/3.m3u8\n"
        "#EXTGRP:Movies\n"
        "#EXTINF:-1,Film One\n"
        "http://srv/movie/1.mp4\n"
        "http://srv/bare.m3u8\n";
    Playlist pl;
    int rc = m3u_parse(&pl, t, strlen(t), "http://host/dir/list.m3u?user=a");
    CHECK(rc == M3U_OK);
    CHECK(pl.count == 5);
    if (pl.count == 5) {
        CHECK(!strcmp(pl_str(&pl, pl.ch[0].name), "BBC One HD"));
        CHECK(!strcmp(pl_str(&pl, pl.groups[pl.ch[0].group].name), "UK, Entertainment"));
        CHECK(!strcmp(pl_str(&pl, pl.ch[0].logo), "http://l/bbc1.png"));
        CHECK(!strcmp(pl_str(&pl, pl.ch[1].name), "Sky Sports, Main Event"));
        CHECK(!strcmp(pl_str(&pl, pl.ch[1].url), "http://srv/live/u/p/2.ts"));
        CHECK(!strcmp(pl_str(&pl, pl.ch[2].url), "http://host/dir/relative/3.m3u8"));
        CHECK(!strcmp(pl_str(&pl, pl.groups[pl.ch[2].group].name), "Other"));
        CHECK(!strcmp(pl_str(&pl, pl.groups[pl.ch[3].group].name), "Movies"));
        CHECK(!strcmp(pl_str(&pl, pl.ch[4].name), "bare.m3u8"));
    }
    m3u_free(&pl);

    const char *hls = "#EXTM3U\n#EXT-X-VERSION:3\n#EXT-X-STREAM-INF:BANDWIDTH=800000\nlow/index.m3u8\n";
    CHECK(m3u_parse(&pl, hls, strlen(hls), NULL) == M3U_IS_STREAM);
    const char *media = "#EXTM3U\n#EXT-X-TARGETDURATION:6\n#EXTINF:6.0,\nseg1.ts\n";
    CHECK(m3u_parse(&pl, media, strlen(media), NULL) == M3U_IS_STREAM);
    CHECK(m3u_parse(&pl, "#EXTM3U\n\n", 9, NULL) == M3U_EMPTY);
    const char *plain = "http://a/1.ts\nhttp://a/2.ts\n";
    CHECK(m3u_parse(&pl, plain, strlen(plain), NULL) == M3U_OK && pl.count == 2);
    m3u_free(&pl);

    /* big playlist */
    Buf big = {0};
    buf_append_str(&big, "#EXTM3U\n");
    for (int i = 0; i < 60000; i++) {
        char l[256];
        snprintf(l, sizeof(l), "#EXTINF:-1 tvg-logo=\"http://logo/%d.png\" group-title=\"Group %d\",Channel %d\nhttp://srv/live/user/pass/%d.ts\n", i, i % 300, i, i);
        buf_append_str(&big, l);
    }
    rc = m3u_parse(&pl, big.data, big.len, NULL);
    CHECK(rc == M3U_OK && pl.count == 60000 && pl.group_count == 300);
    m3u_free(&pl);
    buf_free(&big);

    /* httpd */
    int rl;
    const char *get = "GET / HTTP/1.1\r\nHost: x\r\n\r\n";
    char *r = httpd_handle_request(get, (int)strlen(get), &rl);
    CHECK(r && strstr(r, "Send to PS4"));
    free(r);
    const char *post = "POST /send HTTP/1.1\r\nContent-Length: 39\r\n\r\nlink=http%3A%2F%2Fa.com%2Fx.m3u8%3Fa%3D1";
    r = httpd_handle_request(post, (int)strlen(post), &rl);
    CHECK(r && strstr(r, "Sent!"));
    free(r);
    char *got = NULL;
    CHECK(httpd_take(&got) && got && !strcmp(got, "http://a.com/x.m3u8?a=1"));
    free(got);

    /* channel link fallbacks: relay first (.m3u8 then .ts for Xtream live), then direct */
    proxy_start();
    build_try_list("https://srv.live:443/live/u/p/123.ts");
    CHECK(try_url_at(0) && !strcmp(try_url_at(0), "https://srv.live:443/live/u/p/123.m3u8") && try_relay_at(0) == 1);
    CHECK(try_url_at(1) && !strcmp(try_url_at(1), "https://srv.live:443/live/u/p/123.ts") && try_relay_at(1) == 1);
    CHECK(try_url_at(2) && !strcmp(try_url_at(2), "https://srv.live:443/live/u/p/123.m3u8") && try_relay_at(2) == 0);
    CHECK(try_url_at(3) && !strcmp(try_url_at(3), "http://srv.live:443/live/u/p/123.m3u8") && try_relay_at(3) == 0);
    build_try_list("http://a/b/index.m3u8?token=1");
    CHECK(try_url_at(0) && try_relay_at(0) == 1 && try_url_at(1) && try_relay_at(1) == 0 && !try_url_at(2));

    /* relay: url resolving and playlist rewriting */
    char rs[512];
    proxy_resolve("http://edge.cdn:8080/hls/abc/index.m3u8?token=9", "seg_1.ts", rs, sizeof(rs));
    CHECK(!strcmp(rs, "http://edge.cdn:8080/hls/abc/seg_1.ts"));
    proxy_resolve("http://edge.cdn:8080/hls/abc/index.m3u8", "/live/x/1.ts", rs, sizeof(rs));
    CHECK(!strcmp(rs, "http://edge.cdn:8080/live/x/1.ts"));
    proxy_resolve("https://edge.cdn/index.m3u8", "//other.cdn/a.ts", rs, sizeof(rs));
    CHECK(!strcmp(rs, "https://other.cdn/a.ts"));
    proxy_resolve("http://edge.cdn", "a.ts", rs, sizeof(rs));
    CHECK(!strcmp(rs, "http://edge.cdn/a.ts"));
    const char *hlsx = "#EXTM3U\r\n#EXT-X-TARGETDURATION:6\r\n#EXT-X-KEY:METHOD=AES-128,URI=\"key.bin\"\r\n#EXTINF:6.0,\r\nseg1.ts?t=1\r\n\r\n";
    size_t rwl = 0;
    char *rw = proxy_rewrite_playlist(hlsx, strlen(hlsx), "http://edge/h/i.m3u8", &rwl);
    CHECK(rw && strstr(rw, "#EXT-X-TARGETDURATION:6\n") && strstr(rw, "URI=\"http://127.0.0.1:") &&
          strstr(rw, "\nhttp://127.0.0.1:") && !strstr(rw, "seg1.ts"));
    free(rw);

    /* xtream */
    XtreamLogin xl;
    CHECK(xtream_from_url("https://gloriouss.live/get.php?username=ab%40c&password=p1&type=m3u_plus&output=ts", &xl));
    CHECK(!strcmp(xl.base, "https://gloriouss.live/") && !strcmp(xl.user, "ab@c") && !strcmp(xl.pass, "p1"));
    CHECK(xtream_from_url("http://h:8080/sub/player_api.php?username=u&password=p", &xl) && !strcmp(xl.base, "http://h:8080/sub/"));
    CHECK(!xtream_from_url("http://h/list.m3u?username=u&password=p", &xl));
    CHECK(!xtream_from_url("http://h/get.php?username=u", &xl));
    xtream_from_url("http://h:80/get.php?username=u&password=p", &xl);
    char au[512];
    xtream_api_url(&xl, "get_live_streams", au, sizeof(au));
    CHECK(!strcmp(au, "http://h:80/player_api.php?username=u&password=p&action=get_live_streams"));
    const char *cj = "[{\"category_id\":\"7\",\"category_name\":\"UK | Sports\",\"parent_id\":0},{\"category_id\":\"9\",\"category_name\":\"Shqip \\u00cb\"}]";
    const char *sj = " [ {\"num\":1,\"name\":\"Sky Sports \\\"Main\\\" Event\",\"stream_type\":\"live\",\"stream_id\":101,"
                     "\"stream_icon\":\"http:\\/\\/logo\\/a.png\",\"epg_channel_id\":null,\"category_id\":\"7\",\"tv_archive\":0,"
                     "\"category_ids\":[7],\"extra\":{\"a\":[1,2]}},"
                     "{\"name\":\"Top Channel\",\"stream_id\":\"202\",\"category_id\":\"9\"},"
                     "{\"name\":\"No Cat\",\"stream_id\":303,\"category_id\":null} ]";
    size_t ml = 0; int mc = 0;
    char *m3 = xtream_to_m3u(&xl, cj, strlen(cj), sj, strlen(sj), &ml, &mc);
    CHECK(mc == 3);
    Playlist xp;
    CHECK(m3 && m3u_parse(&xp, m3, ml, NULL) == M3U_OK && xp.count == 3);
    if (xp.count == 3) {
        CHECK(!strcmp(pl_str(&xp, xp.ch[0].name), "Sky Sports \"Main\" Event"));
        CHECK(!strcmp(pl_str(&xp, xp.ch[0].url), "http://h:80/live/u/p/101.ts"));
        CHECK(!strcmp(pl_str(&xp, xp.ch[0].logo), "http://logo/a.png"));
        CHECK(!strcmp(pl_str(&xp, xp.groups[xp.ch[0].group].name), "UK | Sports"));
        CHECK(!strcmp(pl_str(&xp, xp.groups[xp.ch[1].group].name), "Shqip \xC3\x8B"));
        CHECK(!strcmp(pl_str(&xp, xp.groups[xp.ch[2].group].name), "Other"));
    }
    m3u_free(&xp);
    free(m3);

    /* utf16 round trip */
    uint16_t w[64];
    char back[128];
    utf8_to_utf16("Caf\xC3\xA9 \xE2\x98\x85", w, 64);
    utf16_to_utf8(w, back, sizeof(back));
    CHECK(!strcmp(back, "Caf\xC3\xA9 \xE2\x98\x85"));

    yuv_init(3);
    /* yuv: white, black and pure red in limited range BT.709 */
    static uint8_t nv[64 * 16 * 3 / 2];
    memset(nv, 0, sizeof(nv));
    for (int y = 0; y < 16; y++)
        for (int x = 0; x < 64; x++) nv[y * 64 + x] = x < 32 ? 235 : 16;
    for (int y = 0; y < 8; y++)
        for (int x = 0; x < 64; x += 2) { nv[64 * 16 + y * 64 + x] = 128; nv[64 * 16 + y * 64 + x + 1] = 128; }
    Canvas c = {0};
    c.w = 64; c.h = 16; c.stride = 64;
    c.px = (uint32_t *)calloc(64 * 16, 4);
    VideoFrame f = {0};
    f.data = nv; f.width = 64; f.height = 16; f.pitch = 64; f.aspect = 4.0f;
    yuv_draw_frame(&c, &f);
    CHECK((c.px[8 * 64 + 5] & 0xFFFFFF) == 0xFFFFFF);
    CHECK((c.px[8 * 64 + 50] & 0xFFFFFF) == 0x000000);
    free(c.px);
}

int main(void) {
    mkdir("/home/claude/ps4iptv/host/shots", 0777);
    system("rm -rf /tmp/ps4iptv-test && mkdir -p /tmp/ps4iptv-test/usb0/IPTV /tmp/ps4iptv-test/web");
    host_http_root = "/tmp/ps4iptv-test/web";

    /* test web content */
    Buf pl = {0};
    buf_append_str(&pl, "#EXTM3U\n");
    const char *groups[] = {"UK Entertainment", "UK Sports", "Movies", "Kids", "News", "Music", "Documentaries"};
    const char *names[] = {"BBC One HD", "BBC Two HD", "ITV1 HD", "Channel 4 HD", "Channel 5", "Sky Sports Main Event",
                           "Sky Sports Premier League", "TNT Sports 1", "Eurosport 1", "Film4", "Sky Cinema Premiere",
                           "Cartoon Network", "CBeebies", "Sky News", "BBC News", "MTV Hits", "Discovery",
                           "National Geographic", "Al Jazeera English", "Rai 1 HD", "Top Channel (AL)", "Klan Kosova",
                           "Very long channel name that goes on and on to test truncation in the list view FHD 50fps"};
    for (int i = 0; i < 64; i++) {
        char l[512];
        int gi = i % 7;
        snprintf(l, sizeof(l), "#EXTINF:-1 tvg-logo=\"\" group-title=\"%s\",%s%s\nhttp://test/live/%d.ts\n",
                 groups[gi], names[i % 23], i >= 23 ? " (backup)" : "", i);
        buf_append_str(&pl, l);
    }
    write_file("/tmp/ps4iptv-test/web/list.m3u", pl.data);
    write_file("/tmp/ps4iptv-test/usb0/IPTV/my channels.m3u8", pl.data);
    write_file("/tmp/ps4iptv-test/usb0/backup.m3u", pl.data);
    write_file("/tmp/ps4iptv-test/web/player_api.php_username_u_password_p_action_get_live_categories",
               "[{\"category_id\":\"1\",\"category_name\":\"UK Entertainment\"},{\"category_id\":\"2\",\"category_name\":\"Albania\"}]");
    write_file("/tmp/ps4iptv-test/web/player_api.php_username_u_password_p_action_get_live_streams",
               "[{\"name\":\"BBC One HD\",\"stream_id\":11,\"category_id\":\"1\"},"
               "{\"name\":\"ITV1 HD\",\"stream_id\":12,\"category_id\":\"1\"},"
               "{\"name\":\"Top Channel\",\"stream_id\":21,\"category_id\":\"2\"},"
               "{\"name\":\"Klan Kosova\",\"stream_id\":22,\"category_id\":\"2\"}]");
    write_file("/tmp/ps4iptv-test/web/player_api.php_username_u_password_p",
               "{\"user_info\":{\"username\":\"u\",\"auth\":1,\"status\":\"Active\"},\"server_info\":{\"url\":\"test\"}}");
    write_file("/tmp/ps4iptv-test/web/player_api.php_username_bad_password_x",
               "{\"user_info\":{\"auth\":0}}");
    write_file("/tmp/ps4iptv-test/web/stream.m3u8", "#EXTM3U\n#EXT-X-STREAM-INF:BANDWIDTH=1\nlow.m3u8\n");
    buf_free(&pl);

    /* relay end to end */
    mkdir("/tmp/ps4iptv-test/web/hls", 0777);
    write_file("/tmp/ps4iptv-test/web/hls/index.m3u8",
               "#EXTM3U\n#EXT-X-VERSION:3\n#EXT-X-TARGETDURATION:4\n#EXTINF:4.0,\nseg1.ts\n#EXTINF:4.0,\n/hls/seg2.ts\n");
    {
        unsigned char ts[188 * 40];
        for (int i = 0; i < (int)sizeof(ts); i++) ts[i] = (unsigned char)(i % 188 == 0 ? 0x47 : (i * 7) & 0xFF);
        FILE *f = fopen("/tmp/ps4iptv-test/web/hls/seg1.ts", "wb"); fwrite(ts, 1, sizeof(ts), f); fclose(f);
    }
    unit_tests();
    printf("relay test\n");
    {
        char pu[160];
        CHECK(proxy_url("http://test/redir/hls/index.m3u8", pu, sizeof(pu)));
        CHECK(strstr(pu, ".m3u8") != NULL);
        size_t l = 0;
        char *resp = http_get_local(pu, &l);
        CHECK(resp && strstr(resp, "200 OK") && strstr(resp, "mpegurl"));
        char *body = resp ? strstr(resp, "\r\n\r\n") : NULL;
        CHECK(body && strstr(body, "#EXT-X-TARGETDURATION:4"));
        char *seg = body ? strstr(body, "http://127.0.0.1:") : NULL;
        CHECK(seg != NULL);
        if (seg) {
            char su[160];
            sscanf(seg, "%159s", su);
            size_t sl = 0;
            char *sr = http_get_local(su, &sl);
            char *sb = sr ? strstr(sr, "\r\n\r\n") : NULL;
            CHECK(sb && strstr(sr, "video/mp2t") && sl - (size_t)(sb + 4 - sr) == 188 * 40 && (unsigned char)sb[4] == 0x47);
            free(sr);
            /* second segment doesn't exist upstream: relay answers an error, not a hang */
            char *seg2 = strstr(seg + 10, "http://127.0.0.1:");
            if (seg2) {
                char su2[160];
                sscanf(seg2, "%159s", su2);
                char *er = http_get_local(su2, &sl);
                CHECK(er && strstr(er, "404"));
                free(er);
            }
        }
        free(resp);
        printf("%s\n", proxy_debug());
    }

    printf("ui walk\n");
    plat_init();
    app_init();
    frames(2);
    snap("01_home");

    press(BTN_DOWN); press(BTN_UP);
    press(BTN_CROSS);
    snap("02_phone");

    phone_send(httpd_port(), "http://test/list.m3u");
    frames(3);
    snap("03_loading");
    wait_loaded();
    snap("04_channels");

    press(BTN_DOWN); press(BTN_DOWN);
    press(BTN_SQUARE);
    press(BTN_DOWN); press(BTN_SQUARE);
    snap("05_channels_fav_toast");
    host_time_ms += 5000; frames(2);

    press(BTN_LEFT);
    press(BTN_DOWN); press(BTN_DOWN); press(BTN_DOWN);
    snap("06_group_focus");
    press(BTN_RIGHT);

    host_ime_text = "sport";
    press(BTN_TRIANGLE);
    frames(2);
    host_time_ms += 5000; frames(2);
    snap("07_search");

    press(BTN_CROSS);
    frames(2);
    snap("08_playing_banner");
    host_time_ms += 7000; frames(3);
    snap("09_playing_clean");
    press(BTN_R3);
    snap("10_playing_info");
    press(BTN_R3);

    host_player_state = PLAYER_ERROR;
    press(BTN_DOWN);
    frames(3);
    snap("11_playing_error");
    host_player_state = PLAYER_BUFFERING;
    host_player_has_frame = 0;
    press(BTN_CROSS);
    frames(3);
    snap("12_tuning_in");
    host_player_state = PLAYER_PLAYING;
    host_player_has_frame = 1;

    press(BTN_CIRCLE);
    press(BTN_OPTIONS);
    snap("13_home_with_playlist");

    press(BTN_DOWN); press(BTN_DOWN); press(BTN_DOWN); press(BTN_DOWN);   /* Open a playlist from USB */
    press(BTN_CROSS);
    snap("14_usb");
    press(BTN_CROSS);
    wait_loaded();
    snap("15_usb_loaded");

    phone_send(httpd_port(), "http://test/stream.m3u8");
    wait_loaded();
    snap("16_single_stream_autoplay");

    press(BTN_CIRCLE);
    phone_send(httpd_port(), "http://nowhere.example/list.m3u");
    wait_loaded();
    snap("17_error_message");
    press(BTN_CROSS);

    /* provider refuses get.php: falls back to the account login */
    press(BTN_CIRCLE);
    phone_send(httpd_port(), "http://test/get.php?username=u&password=p&type=m3u_plus&output=ts");
    wait_loaded();
    snap("19_xtream_fallback");

    /* ---- v1.10: Xtream login form, saved playlists, deleting ---- */
    press(BTN_OPTIONS);
    snap("20_home");
    press(BTN_DOWN); press(BTN_DOWN);   /* Log in with Xtream Codes */
    press(BTN_CROSS);
    host_ime_text = "http://test"; press(BTN_CROSS); frames(2);
    host_ime_text = "u"; press(BTN_CROSS); frames(2);
    host_ime_text = "p"; press(BTN_CROSS); frames(2);
    snap("21_xtream_form");
    press(BTN_CROSS);                   /* Log in */
    wait_loaded();
    snap("22_xtream_loaded");
    CHECK(file_exists("/tmp/ps4iptv-test/playlists.txt"));

    /* wrong password sent from the phone */
    phone_post(httpd_port(), "/xtream", "server=http%3A%2F%2Ftest&username=bad&password=x");
    wait_loaded();
    snap("23_xtream_bad_login");
    press(BTN_CROSS);

    /* a pasted playlist (creates a pasted_ file we own) */
    phone_send(httpd_port(), "#EXTM3U\n#EXTINF:-1,Pasted One\nhttp://test/live/1.ts\n");
    wait_loaded();

    press(BTN_OPTIONS);
    press(BTN_DOWN);                    /* My playlists */
    press(BTN_CROSS);
    snap("24_playlists");
    press(BTN_SQUARE);
    snap("25_confirm_delete");
    press(BTN_CROSS);                   /* deletes the pasted playlist (top of the list) */
    {
        int pasted_left = 0;
        char *d = NULL; size_t dl;
        system("ls /tmp/ps4iptv-test | grep -c '^pasted' > /tmp/ps4iptv-count.txt");
        if (read_whole_file("/tmp/ps4iptv-count.txt", &d, &dl, 64)) { pasted_left = atoi(d); free(d); }
        CHECK(pasted_left == 0);
    }
    snap("26_after_delete");
    press(BTN_TRIANGLE);
    press(BTN_CROSS);
    snap("27_deleted_everything");
    CHECK(!file_exists("/tmp/ps4iptv-test/playlists.txt"));
    CHECK(!file_exists("/tmp/ps4iptv-test/last.txt"));
    press(BTN_CIRCLE);
    snap("28_home_after_delete");

    /* restart after a crash while downloading: report it, don't auto-load */
    write_file("/tmp/ps4iptv-test/phase.txt", "download|http://example.com/get.php?type=m3u_plus");
    app_init();
    frames(5);
    snap("18_crash_report");
    {
        char *ph = NULL; size_t pl2 = 0;
        CHECK(read_whole_file("/tmp/ps4iptv-test/phase.txt", &ph, &pl2, 4096) && ph[0] == '|');
        free(ph);
    }
    /* phase is cleared after a normal load */
    press(BTN_CROSS);
    phone_send(httpd_port(), "http://test/list.m3u");
    wait_loaded();
    {
        char *ph = NULL; size_t pl2 = 0;
        CHECK(read_whole_file("/tmp/ps4iptv-test/phase.txt", &ph, &pl2, 4096) && ph[0] == '|');
        free(ph);
    }
    printf("\n%s (%d failures)\n", fails ? "FAILED" : "ALL PASSED", fails);
    return fails ? 1 : 0;
}
