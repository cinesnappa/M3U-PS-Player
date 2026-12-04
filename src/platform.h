#ifndef PLATFORM_H
#define PLATFORM_H

/* Everything the app needs from the console. Implemented in ps4_*.c for the
 * real build and in host/host_platform.c for desktop tests. */

#include <stddef.h>
#include <stdint.h>
#include "gfx.h"
#include "yuv.h"

/* buttons */
enum {
    BTN_UP = 1 << 0, BTN_DOWN = 1 << 1, BTN_LEFT = 1 << 2, BTN_RIGHT = 1 << 3,
    BTN_CROSS = 1 << 4, BTN_CIRCLE = 1 << 5, BTN_SQUARE = 1 << 6, BTN_TRIANGLE = 1 << 7,
    BTN_L1 = 1 << 8, BTN_R1 = 1 << 9, BTN_L2 = 1 << 10, BTN_R2 = 1 << 11,
    BTN_OPTIONS = 1 << 12, BTN_L3 = 1 << 13, BTN_R3 = 1 << 14, BTN_TOUCH = 1 << 15
};

int      plat_init(void);                 /* video, pad, audio, network */
Canvas  *plat_canvas(void);               /* 1920x1080 drawing surface */
void     plat_present(void);              /* show the canvas (waits for vsync) */
uint32_t plat_buttons(void);              /* currently held buttons */
uint64_t plat_now_ms(void);
void     plat_sleep_ms(int ms);
const char *plat_data_dir(void);          /* writable folder for settings */

/* Network */
int  plat_get_ip(char *buf, size_t n);    /* 1 if connected */
/* Blocking HTTP GET into memory.
 * Returns 1 on success (text in *out), 2 if the server is sending video data
 * rather than a text playlist (nothing returned), 0 on error (message in err). */
#define HTTP_GET_MAX (96u * 1024u * 1024u)
int  plat_http_get(const char *url, char **out, size_t *outlen, char *err, size_t errlen);
/* Streaming GET used by the stream relay. Follows redirects itself so the
 * final address is known. Returns the final HTTP status (0 = couldn't connect).
 * on_head is called once before any data; returning 0 from either callback stops. */
typedef struct {
    int (*on_head)(void *ctx, int status, long long content_length, const char *final_url);
    int (*on_data)(void *ctx, const void *data, int n);
    void *ctx;
} HttpSink;
int  plat_http_stream(const char *url, HttpSink *sink, char *err, size_t errlen);
/* Shared check used by the HTTP code: does this first chunk look like video bytes? */
int  looks_binary(const unsigned char *p, size_t n);

/* Phone server sockets (thin wrappers so httpd.c is portable) */
int  plat_tcp_listen(int port);           /* returns socket or -1 */
int  plat_tcp_accept(int s);
int  plat_tcp_recv(int s, void *buf, int n);
int  plat_tcp_send(int s, const void *buf, int n);
void plat_tcp_close(int s);

/* Files */
typedef void (*DirCb)(void *ud, const char *name, int is_dir, uint64_t size);
int  plat_list_dir(const char *path, DirCb cb, void *ud);
void plat_mkdir(const char *path);
void plat_remove(const char *path);

/* On-screen keyboard */
int  plat_ime_open(const char *title, const char *initial);  /* 1 if started */
int  plat_ime_poll(char *out, size_t n);  /* 0 = still open, 1 = text entered, -1 = cancelled */

/* Player */
enum { PLAYER_IDLE = 0, PLAYER_CONNECTING, PLAYER_BUFFERING, PLAYER_PLAYING, PLAYER_ENDED, PLAYER_ERROR };
int  player_open(const char *url);
void player_close(void);
int  player_state(void);
/* Fetch the newest decoded frame. Returns 1 if a new one is available. */
int  player_get_frame(VideoFrame *f);
const char *player_debug(void);           /* short status text for the info overlay */

#endif
