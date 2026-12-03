#include "app.h"
#include "gfx.h"
#include "httpd.h"
#include "m3u.h"
#include "platform.h"
#include "qrcodegen.h"
#include "util.h"
#include "xtream.h"
#include "yuv.h"

#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* ------------------------------------------------------------------ */
/* look                                                                */
/* ------------------------------------------------------------------ */
#define SCREEN_W 1920
#define SCREEN_H 1080

#define C_BG_TOP     RGB(0x0B, 0x12, 0x20)
#define C_BG_BOT     RGB(0x12, 0x1B, 0x2E)
#define C_PANEL      RGB(0x16, 0x20, 0x34)
#define C_PANEL_HI   RGB(0x1E, 0x2B, 0x45)
#define C_ACCENT     RGB(0x2F, 0x7C, 0xF6)
#define C_ACCENT_DIM RGB(0x24, 0x3E, 0x6B)
#define C_TEXT       RGB(0xE8, 0xED, 0xF7)
#define C_TEXT2      RGB(0x93, 0xA3, 0xC0)
#define C_TEXT3      RGB(0x5E, 0x6E, 0x8C)
#define C_GOOD       RGB(0x3D, 0xD6, 0x8C)
#define C_STAR       RGB(0xFF, 0xC8, 0x3D)
#define C_BAD        RGB(0xFF, 0x6B, 0x6B)
#define C_BTN_X      RGB(0x8C, 0xB0, 0xFF)
#define C_BTN_O      RGB(0xFF, 0x7A, 0x7A)
#define C_BTN_T      RGB(0x4F, 0xD8, 0xB0)
#define C_BTN_S      RGB(0xF0, 0x93, 0xE0)

#define SYM_X   "\xE2\x9C\x95"   /* ✕ */
#define SYM_O   "\xE2\x97\x8B"   /* ○ */
#define SYM_T   "\xE2\x96\xB3"   /* △ */
#define SYM_S   "\xE2\x96\xA1"   /* □ */
#define SYM_UPDN "\xE2\x96\xB2\xE2\x96\xBC" /* ▲▼ */
#define SYM_STAR "\xE2\x98\x85"  /* ★ */

/* ------------------------------------------------------------------ */
/* state                                                               */
/* ------------------------------------------------------------------ */
typedef enum { SCR_HOME, SCR_PHONE, SCR_USB, SCR_LOADING, SCR_CHANNELS, SCR_PLAYING } Screen;
typedef enum { SRC_NONE, SRC_URL, SRC_FILE, SRC_TEXT } SrcKind;
enum { GE_ALL, GE_FAV, GE_SEARCH, GE_GROUP };
enum { IME_NONE, IME_URL, IME_SEARCH };

typedef struct { int kind, gidx; } GroupEntry;
typedef struct { char path[512]; char label[256]; uint64_t size; } UsbFile;

typedef struct {
    /* input */
    SrcKind kind;
    char   *src;
    /* output */
    int      ok;
    int      autoplay;
    Playlist pl;
    SrcKind  save_kind;
    char    *save_src;
    char     err[512];
} LoadJob;

static struct {
    Screen scr, back_scr;
    int dirty;
    uint64_t now;

    /* input */
    uint32_t held, pressed;
    uint64_t rep_next;
    uint32_t rep_btn;
    uint64_t rep_start;

    /* home */
    int home_sel;

    /* usb */
    UsbFile usb[64];
    int usb_count, usb_sel;

    /* loading */
    pthread_t load_thr;
    int loading;
    volatile int load_done;
    int load_cancelled;
    LoadJob *job;
    char load_desc[512];
    uint64_t load_start;

    /* playlist */
    Playlist pl;
    int have_pl;
    SrcKind src_kind;
    char src[2048];
    SrcKind saved_kind;
    char saved_src[2048];

    /* channel browser */
    GroupEntry *ge;
    int ge_count, ge_cap;
    int ge_sel, ge_scroll;
    int focus; /* 0 groups, 1 channels */
    int *view;
    int view_count, view_cap;
    int ch_sel, ch_scroll;
    char search[256];
    int search_count;

    /* favourites (urls) */
    char **fav;
    int fav_count, fav_cap;

    /* playing */
    int play_pos;              /* index into view */
    int play_ch;               /* channel index in playlist */
    uint64_t banner_until;
    int info;
    int uv_mode;
    VideoFrame frame;
    int have_frame;
    uint64_t play_start, last_frame_ms;
    int last_pstate;
    char try_url[4][2048];     /* versions of the channel link to try in turn */
    int try_count, try_idx;
    int frame_phase;           /* 0 none yet, 1 first frame noted, 2 playing fine (phase cleared) */
    uint64_t first_frame_ms;

    /* overlays */
    char toast[256];
    uint64_t toast_until;
    int  msg_open;
    char msg_title[160];
    char msg_body[1024];

    /* ime */
    int ime;

    /* phone */
    char ip[48];
    int port;
    char phone_url[96];
    uint8_t qr[qrcodegen_BUFFER_LEN_MAX];
    int qr_ok;
    uint64_t phone_received_at;
} A;

static Canvas *C;

/* ------------------------------------------------------------------ */
/* helpers                                                             */
/* ------------------------------------------------------------------ */
static void toast(const char *s) {
    snprintf(A.toast, sizeof(A.toast), "%s", s);
    A.toast_until = A.now + 3500;
    A.dirty = 1;
}

static void message(const char *title, const char *body) {
    snprintf(A.msg_title, sizeof(A.msg_title), "%s", title);
    snprintf(A.msg_body, sizeof(A.msg_body), "%s", body);
    A.msg_open = 1;
    A.dirty = 1;
}

static void path_join(char *out, size_t n, const char *a, const char *b) {
    snprintf(out, n, "%s/%s", a, b);
}

static int ends_with_ci(const char *s, const char *suf) {
    size_t a = strlen(s), b = strlen(suf);
    return a >= b && strcasecmp(s + a - b, suf) == 0;
}

static const char *url_path_ext(const char *url, char *buf, size_t n) {
    size_t len = strcspn(url, "?#");
    size_t dot = 0, slash = 0;
    for (size_t i = 0; i < len; i++) {
        if (url[i] == '/') slash = i;
        if (url[i] == '.') dot = i;
    }
    buf[0] = 0;
    if (dot > slash && len - dot < n) {
        memcpy(buf, url + dot, len - dot);
        buf[len - dot] = 0;
    }
    return buf;
}

static int is_http(const char *s) { return str_starts_with_ci(s, "http://") || str_starts_with_ci(s, "https://"); }

/* ------------------------------------------------------------------ */
/* settings                                                            */
/* ------------------------------------------------------------------ */
static void settings_path(char *out, size_t n, const char *file) { path_join(out, n, plat_data_dir(), file); }

static void save_last_source(SrcKind k, const char *src) {
    char p[600];
    settings_path(p, sizeof(p), "last.txt");
    Buf b = {0};
    buf_append_str(&b, k == SRC_FILE ? "file\n" : "url\n");
    buf_append_str(&b, src);
    buf_append_str(&b, "\n");
    write_whole_file(p, b.data, b.len);
    buf_free(&b);
    A.saved_kind = k;
    snprintf(A.saved_src, sizeof(A.saved_src), "%s", src);
}

static void load_last_source(void) {
    char p[600], *data = NULL;
    size_t len;
    settings_path(p, sizeof(p), "last.txt");
    A.saved_kind = SRC_NONE;
    if (!read_whole_file(p, &data, &len, 65536)) return;
    char *nl = strchr(data, '\n');
    if (nl) {
        *nl = 0;
        char *src = nl + 1;
        str_trim_inplace(src);
        if (*src) {
            A.saved_kind = strcmp(data, "file") == 0 ? SRC_FILE : SRC_URL;
            snprintf(A.saved_src, sizeof(A.saved_src), "%s", src);
        }
    }
    free(data);
}

/* Crash tracing: note what we are about to do; cleared when it worked. If the
 * app dies, the next launch finds the note, explains it and skips auto-loading. */
static void phase_set(const char *code, const char *detail) {
    char p[600];
    settings_path(p, sizeof(p), "phase.txt");
    char buf[1400];
    int n = snprintf(buf, sizeof(buf), "%s|%s", code, detail ? detail : "");
    if (n > (int)sizeof(buf) - 1) n = (int)sizeof(buf) - 1;
    write_whole_file(p, buf, (size_t)n);
}

static void phase_clear(void) { phase_set("", ""); }

static int check_previous_crash(void) {
    char p[600], *data = NULL;
    size_t len;
    settings_path(p, sizeof(p), "phase.txt");
    if (!read_whole_file(p, &data, &len, 4096)) return 0;
    int crashed = 0;
    char *bar = strchr(data, '|');
    if (bar && bar != data) {
        *bar = 0;
        const char *code = data, *detail = bar + 1, *what = NULL;
        if (!strcmp(code, "download")) what = "downloading the playlist";
        else if (!strcmp(code, "read")) what = "reading the playlist";
        else if (!strcmp(code, "open")) what = "starting a channel";
        else if (!strcmp(code, "frame")) what = "showing the first pictures of a channel";
        if (what) {
            crashed = 1;
            char body[1024];
            snprintf(body, sizeof(body),
                     "Last time, the app closed while %s.\n\n"
                     "Your last playlist wasn't opened automatically, so this won't happen again straight away. "
                     "Please send a photo of this screen to Claude.\n\nDetails: %s %s",
                     what, code, detail);
            message("The app crashed last time", body);
        }
    }
    free(data);
    phase_clear();
    return crashed;
}

/* favourites: one url per line */
static int fav_find(const char *url) {
    for (int i = 0; i < A.fav_count; i++)
        if (strcmp(A.fav[i], url) == 0) return i;
    return -1;
}

static void fav_save(void) {
    char p[600];
    settings_path(p, sizeof(p), "favourites.txt");
    Buf b = {0};
    for (int i = 0; i < A.fav_count; i++) { buf_append_str(&b, A.fav[i]); buf_append_str(&b, "\n"); }
    write_whole_file(p, b.data ? b.data : "", b.len);
    buf_free(&b);
}

static void fav_add(const char *url) {
    if (fav_find(url) >= 0) return;
    if (A.fav_count >= A.fav_cap) {
        int nc = A.fav_cap ? A.fav_cap * 2 : 64;
        char **n = (char **)realloc(A.fav, (size_t)nc * sizeof(char *));
        if (!n) return;
        A.fav = n;
        A.fav_cap = nc;
    }
    A.fav[A.fav_count++] = str_dup(url);
}

static void fav_remove(int i) {
    free(A.fav[i]);
    memmove(&A.fav[i], &A.fav[i + 1], (size_t)(A.fav_count - i - 1) * sizeof(char *));
    A.fav_count--;
}

static void fav_load(void) {
    char p[600], *data = NULL;
    size_t len;
    settings_path(p, sizeof(p), "favourites.txt");
    if (!read_whole_file(p, &data, &len, 8 * 1024 * 1024)) return;
    char *s = data;
    while (*s) {
        char *e = strchr(s, '\n');
        if (e) *e = 0;
        str_trim_inplace(s);
        if (*s) fav_add(s);
        if (!e) break;
        s = e + 1;
    }
    free(data);
}

/* ------------------------------------------------------------------ */
/* channel views                                                       */
/* ------------------------------------------------------------------ */
static void ge_push(int kind, int gidx) {
    if (A.ge_count >= A.ge_cap) {
        int nc = A.ge_cap ? A.ge_cap * 2 : 64;
        GroupEntry *n = (GroupEntry *)realloc(A.ge, (size_t)nc * sizeof(GroupEntry));
        if (!n) return;
        A.ge = n;
        A.ge_cap = nc;
    }
    A.ge[A.ge_count].kind = kind;
    A.ge[A.ge_count].gidx = gidx;
    A.ge_count++;
}

static void build_groups(void) {
    A.ge_count = 0;
    ge_push(GE_ALL, 0);
    ge_push(GE_FAV, 0);
    if (A.search[0]) ge_push(GE_SEARCH, 0);
    if (A.pl.group_count > 1 || (A.pl.group_count == 1 && A.pl.count > 1))
        for (int g = 0; g < A.pl.group_count; g++) ge_push(GE_GROUP, g);
    if (A.ge_sel >= A.ge_count) A.ge_sel = 0;
}

static int fav_count_in_playlist(void) {
    int n = 0;
    if (!A.fav_count) return 0;
    for (int i = 0; i < A.pl.count; i++)
        if (fav_find(pl_str(&A.pl, A.pl.ch[i].url)) >= 0) n++;
    return n;
}

static void view_push(int idx) {
    if (A.view_count >= A.view_cap) {
        int nc = A.view_cap ? A.view_cap * 2 : 1024;
        int *n = (int *)realloc(A.view, (size_t)nc * sizeof(int));
        if (!n) return;
        A.view = n;
        A.view_cap = nc;
    }
    A.view[A.view_count++] = idx;
}

static void build_view(void) {
    A.view_count = 0;
    if (!A.have_pl || A.ge_count == 0) return;
    GroupEntry *g = &A.ge[A.ge_sel];
    for (int i = 0; i < A.pl.count; i++) {
        const Channel *c = &A.pl.ch[i];
        int take = 0;
        switch (g->kind) {
        case GE_ALL: take = 1; break;
        case GE_FAV: take = A.fav_count && fav_find(pl_str(&A.pl, c->url)) >= 0; break;
        case GE_SEARCH: take = str_find_ci(pl_str(&A.pl, c->name), A.search) != NULL; break;
        case GE_GROUP: take = c->group == g->gidx; break;
        }
        if (take) view_push(i);
    }
    if (A.ch_sel >= A.view_count) A.ch_sel = A.view_count ? A.view_count - 1 : 0;
    if (A.ch_sel < 0) A.ch_sel = 0;
}

static void select_group(int sel) {
    if (sel < 0) sel = 0;
    if (sel >= A.ge_count) sel = A.ge_count - 1;
    if (sel == A.ge_sel && A.view_count) return;
    A.ge_sel = sel;
    A.ch_sel = 0;
    A.ch_scroll = 0;
    build_view();
}

static void ge_label(const GroupEntry *g, char *out, size_t n, int *count) {
    switch (g->kind) {
    case GE_ALL: snprintf(out, n, "All channels"); *count = A.pl.count; break;
    case GE_FAV: snprintf(out, n, SYM_STAR " Favourites"); *count = fav_count_in_playlist(); break;
    case GE_SEARCH: snprintf(out, n, "Search: %s", A.search); *count = A.search_count; break;
    default:
        snprintf(out, n, "%s", pl_str(&A.pl, A.pl.groups[g->gidx].name));
        *count = A.pl.groups[g->gidx].count;
        break;
    }
}

/* ------------------------------------------------------------------ */
/* loading                                                             */
/* ------------------------------------------------------------------ */
/* Log in to an Xtream-style account and build the channel list ourselves.
 * Used when the provider won't hand out the M3U file. */
static int try_xtream(LoadJob *j, char **text, size_t *len) {
    XtreamLogin x;
    if (!xtream_from_url(j->src, &x)) return 0;
    char url[2048], err[512] = "";
    char *cats = NULL, *streams = NULL;
    size_t cl = 0, sl = 0;
    xtream_api_url(&x, "get_live_categories", url, sizeof(url));
    phase_set("download", "xtream categories");
    if (plat_http_get(url, &cats, &cl, err, sizeof(err)) != 1) { cats = NULL; cl = 0; }
    xtream_api_url(&x, "get_live_streams", url, sizeof(url));
    phase_set("download", "xtream channels");
    int r = plat_http_get(url, &streams, &sl, err, sizeof(err));
    phase_clear();
    if (r != 1) {
        size_t l = strlen(j->err);
        snprintf(j->err + l, sizeof(j->err) - l, "\n\nLogging in to the account directly didn't work either: %s", err);
        free(cats);
        return 0;
    }
    int count = 0;
    phase_set("read", "xtream channel list");
    char *m3u = xtream_to_m3u(&x, cats, cl, streams, sl, len, &count);
    phase_clear();
    free(cats);
    free(streams);
    if (!m3u || count == 0) {
        free(m3u);
        size_t l = strlen(j->err);
        snprintf(j->err + l, sizeof(j->err) - l,
                 "\n\nThe account login worked but no channels came back. Check your subscription is active.");
        return 0;
    }
    *text = m3u;
    return 1;
}

static void *load_main(void *arg) {
    LoadJob *j = (LoadJob *)arg;
    char *text = NULL;
    size_t len = 0;
    const char *base = NULL;
    j->ok = 0;

    if (j->kind == SRC_URL) {
        char ext[16];
        url_path_ext(j->src, ext, sizeof(ext));
        /* Direct video links: play them, never download them */
        if (!strcasecmp(ext, ".ts") || !strcasecmp(ext, ".mp4") || !strcasecmp(ext, ".mkv") ||
            !strcasecmp(ext, ".m4v") || !strcasecmp(ext, ".mov") || !strcasecmp(ext, ".avi")) {
            if (m3u_single(&j->pl, j->src, NULL) == M3U_OK) { j->ok = 1; j->autoplay = 1; }
            else snprintf(j->err, sizeof(j->err), "Out of memory.");
            j->save_kind = SRC_URL;
            j->save_src = str_dup(j->src);
            return NULL;
        }
        phase_set("download", j->src);
        int r = plat_http_get(j->src, &text, &len, j->err, sizeof(j->err));
        phase_clear();
        if (r == 2) {
            if (m3u_single(&j->pl, j->src, NULL) == M3U_OK) { j->ok = 1; j->autoplay = 1; }
            j->save_kind = SRC_URL;
            j->save_src = str_dup(j->src);
            return NULL;
        }
        if (r != 1 && !try_xtream(j, &text, &len)) return NULL;
        base = j->src;
        j->save_kind = SRC_URL;
        j->save_src = str_dup(j->src);
    } else if (j->kind == SRC_FILE) {
        if (!read_whole_file(j->src, &text, &len, HTTP_GET_MAX)) {
            snprintf(j->err, sizeof(j->err), "Couldn't read the file:\n%s", j->src);
            return NULL;
        }
        base = j->src;
        j->save_kind = SRC_FILE;
        j->save_src = str_dup(j->src);
    } else { /* pasted playlist text: keep a copy so it reloads next time */
        text = j->src;
        len = strlen(text);
        j->src = NULL;
        char p[600];
        settings_path(p, sizeof(p), "pasted.m3u");
        write_whole_file(p, text, len);
        j->save_kind = SRC_FILE;
        j->save_src = str_dup(p);
    }

    char pd[200];
    snprintf(pd, sizeof(pd), "%zu bytes from %s", len, j->kind == SRC_URL ? "link" : j->kind == SRC_FILE ? "file" : "phone text");
    phase_set("read", pd);
    int rc = m3u_parse(&j->pl, text, len, base);
    phase_clear();
    if (rc == M3U_OK) {
        j->ok = 1;
        /* A list with exactly one entry plays straight away */
        j->autoplay = j->pl.count == 1;
    } else if (rc == M3U_IS_STREAM) {
        const char *u = j->kind == SRC_URL ? j->save_src : NULL;
        if (u && m3u_single(&j->pl, u, NULL) == M3U_OK) { j->ok = 1; j->autoplay = 1; }
        else snprintf(j->err, sizeof(j->err),
                      "This file is a single video stream, not a list of channels. "
                      "Send its web link instead.");
    } else if (rc == M3U_EMPTY && j->kind == SRC_URL && (free(text), text = NULL, try_xtream(j, &text, &len)) &&
               m3u_parse(&j->pl, text, len, NULL) == M3U_OK) {
        j->ok = 1;
    } else if (rc == M3U_EMPTY) {
        snprintf(j->err, sizeof(j->err),
                 "No channels were found. Check the link is a playlist (.m3u or .m3u8) "
                 "and that it hasn't expired.");
    } else {
        snprintf(j->err, sizeof(j->err), "The playlist is too big to load.");
    }
    free(text);
    return NULL;
}

static void *load_thread(void *arg) {
    load_main(arg);
    A.load_done = 1;
    return NULL;
}

static void start_load(SrcKind kind, const char *src) {
    if (A.loading) {
        toast("Still finishing the last request. Try again in a moment.");
        return;
    }
    if (A.scr == SCR_PLAYING) player_close();
    LoadJob *j = (LoadJob *)calloc(1, sizeof(LoadJob));
    if (!j) return;
    j->kind = kind;
    j->src = str_dup(src);
    A.job = j;
    A.loading = 1;
    A.load_done = 0;
    A.load_cancelled = 0;
    A.load_start = A.now;
    if (kind == SRC_TEXT) snprintf(A.load_desc, sizeof(A.load_desc), "Playlist pasted from your phone");
    else snprintf(A.load_desc, sizeof(A.load_desc), "%s", src);
    if (A.scr != SCR_LOADING) A.back_scr = A.scr == SCR_PLAYING ? SCR_CHANNELS : A.scr;
    A.scr = SCR_LOADING;
    A.dirty = 1;
    if (thread_start(&A.load_thr, load_thread, j, 2 * 1024 * 1024) != 0) {
        A.loading = 0;
        free(j->src);
        free(j);
        A.job = NULL;
        A.scr = A.back_scr;
        message("Something went wrong", "Couldn't start loading. Please try again.");
    }
}

/* Text typed or sent from the phone: decide what it is */
static void handle_user_input(const char *raw) {
    char *t = str_dup(raw);
    if (!t) return;
    str_trim_inplace(t);
    if (!*t) { free(t); return; }
    int single_line = strchr(t, '\n') == NULL;
    if (single_line && is_http(t)) start_load(SRC_URL, t);
    else if (single_line && t[0] == '/') start_load(SRC_FILE, t);
    else if (single_line && strchr(t, '.') && !strchr(t, ' ')) {
        /* "example.com/list.m3u" without http:// */
        char *u = (char *)malloc(strlen(t) + 8);
        if (u) { sprintf(u, "http://%s", t); start_load(SRC_URL, u); free(u); }
    } else start_load(SRC_TEXT, t);
    free(t);
}

static void start_playing(int view_pos);

static void finish_load(void) {
    pthread_join(A.load_thr, NULL);
    LoadJob *j = A.job;
    A.job = NULL;
    A.loading = 0;
    A.dirty = 1;
    if (A.load_cancelled) {
        if (j->ok) m3u_free(&j->pl);
    } else if (j->ok) {
        if (A.have_pl) m3u_free(&A.pl);
        A.pl = j->pl;
        A.have_pl = 1;
        A.src_kind = j->save_kind;
        snprintf(A.src, sizeof(A.src), "%s", j->save_src ? j->save_src : "");
        if (j->save_src) save_last_source(j->save_kind, j->save_src);
        A.search[0] = 0;
        A.ge_sel = 0;
        A.ge_scroll = 0;
        A.ch_sel = 0;
        A.ch_scroll = 0;
        A.focus = 1;
        build_groups();
        build_view();
        A.scr = SCR_CHANNELS;
        if (j->autoplay) start_playing(0);
        else {
            char t[128];
            snprintf(t, sizeof(t), "Loaded %d channel%s", A.pl.count, A.pl.count == 1 ? "" : "s");
            toast(t);
        }
    } else {
        A.scr = A.back_scr == SCR_LOADING ? SCR_HOME : A.back_scr;
        if (A.scr == SCR_CHANNELS && !A.have_pl) A.scr = SCR_HOME;
        message("Couldn't load the playlist", j->err[0] ? j->err : "Unknown error.");
    }
    free(j->src);
    free(j->save_src);
    free(j);
}

/* ------------------------------------------------------------------ */
/* usb                                                                 */
/* ------------------------------------------------------------------ */
typedef struct { const char *dir; int depth; } ScanCtx;

static void usb_add(const char *dir, const char *name, uint64_t size) {
    if (A.usb_count >= (int)(sizeof(A.usb) / sizeof(A.usb[0]))) return;
    UsbFile *f = &A.usb[A.usb_count++];
    path_join(f->path, sizeof(f->path), dir, name);
    snprintf(f->label, sizeof(f->label), "%s", name);
    f->size = size;
}

static void scan_cb_files(void *ud, const char *name, int is_dir, uint64_t size) {
    ScanCtx *s = (ScanCtx *)ud;
    if (is_dir || name[0] == '.') return;
    if (ends_with_ci(name, ".m3u") || ends_with_ci(name, ".m3u8")) usb_add(s->dir, name, size);
}

static void scan_cb_dirs(void *ud, const char *name, int is_dir, uint64_t size) {
    (void)size;
    ScanCtx *s = (ScanCtx *)ud;
    if (!is_dir || name[0] == '.') return;
    if (strcasecmp(name, "IPTV") == 0 || strcasecmp(name, "playlists") == 0 || strcasecmp(name, "PS4") == 0) {
        char sub[512];
        path_join(sub, sizeof(sub), s->dir, name);
        ScanCtx c2 = {sub, s->depth + 1};
        plat_list_dir(sub, scan_cb_files, &c2);
    }
}

static void usb_scan(void) {
    A.usb_count = 0;
    A.usb_sel = 0;
    char dir[64];
    for (int i = 0; i < 8; i++) {
        snprintf(dir, sizeof(dir), "/mnt/usb%d", i);
        ScanCtx c = {dir, 0};
        if (plat_list_dir(dir, scan_cb_files, &c)) plat_list_dir(dir, scan_cb_dirs, &c);
    }
    ScanCtx d = {plat_data_dir(), 0};
    plat_list_dir(plat_data_dir(), scan_cb_files, &d);
    /* label with the drive */
    for (int i = 0; i < A.usb_count; i++) {
        UsbFile *f = &A.usb[i];
        if (strncmp(f->path, "/mnt/usb", 8) == 0) {
            char lab[300];
            const char *rest = strchr(f->path + 5, '/');
            snprintf(lab, sizeof(lab), "USB %c  %s", f->path[8] + 1, rest ? rest + 1 : f->label);
            snprintf(f->label, sizeof(f->label), "%s", lab);
        } else {
            char lab[300];
            snprintf(lab, sizeof(lab), "Saved on PS4  %s", f->label);
            snprintf(f->label, sizeof(f->label), "%s", lab);
        }
    }
    A.dirty = 1;
}

/* ------------------------------------------------------------------ */
/* playback                                                            */
/* ------------------------------------------------------------------ */
/* Versions of a channel link worth trying. Xtream-style /live/.../123.ts links
 * also exist as .m3u8 (HLS), which the PS4 player handles best; https links
 * that won't connect may work over plain http. */
static void add_try(const char *u) {
    if (A.try_count >= 4) return;
    for (int i = 0; i < A.try_count; i++) if (!strcmp(A.try_url[i], u)) return;
    snprintf(A.try_url[A.try_count++], sizeof(A.try_url[0]), "%s", u);
}

static void add_try_with_http(const char *u) {
    add_try(u);
    if (str_starts_with_ci(u, "https://")) {
        char alt[2048];
        snprintf(alt, sizeof(alt), "http://%s", u + 8);
        add_try(alt);
    }
}

void build_try_list(const char *url) {
    A.try_count = 0;
    A.try_idx = 0;
    size_t len = strcspn(url, "?#");
    int is_ts = len > 3 && strncasecmp(url + len - 3, ".ts", 3) == 0;
    char m3u8[2048] = "";
    if (is_ts && len + 3 < sizeof(m3u8)) {
        snprintf(m3u8, sizeof(m3u8), "%.*s.m3u8%s", (int)(len - 3), url, url + len);
    }
    int xtream = is_ts && strstr(url, "/live/") != NULL;
    if (xtream) { add_try_with_http(m3u8); add_try_with_http(url); }
    else { add_try_with_http(url); if (m3u8[0]) add_try_with_http(m3u8); }
}

const char *try_url_at(int i) { return i < A.try_count ? A.try_url[i] : NULL; }

static void open_try(void) {
    const char *u = A.try_url[A.try_idx];
    A.have_frame = 0;
    A.play_start = A.now;
    A.last_frame_ms = 0;
    A.frame_phase = 0;
    phase_set("open", u);
    player_open(u);
}

static void start_playing(int view_pos) {
    if (!A.view_count) return;
    if (view_pos < 0) view_pos = A.view_count - 1;
    if (view_pos >= A.view_count) view_pos = 0;
    A.play_pos = view_pos;
    A.play_ch = A.view[view_pos];
    A.ch_sel = view_pos;
    player_close();
    A.have_frame = 0;
    A.play_start = A.now;
    A.last_frame_ms = 0;
    A.banner_until = A.now + 5000;
    A.scr = SCR_PLAYING;
    A.dirty = 1;
    build_try_list(pl_str(&A.pl, A.pl.ch[A.play_ch].url));
    open_try();
}

static void stop_playing(void) {
    player_close();
    phase_clear();
    A.have_frame = 0;
    A.scr = SCR_CHANNELS;
    A.focus = 1;
    A.dirty = 1;
}

/* ------------------------------------------------------------------ */
/* ime                                                                 */
/* ------------------------------------------------------------------ */
static void open_ime(int purpose) {
    const char *title = purpose == IME_SEARCH ? "Search channels" : "Playlist link";
    const char *init = purpose == IME_SEARCH ? A.search : "http://";
    if (plat_ime_open(title, init)) A.ime = purpose;
    else message("Keyboard unavailable", "The on-screen keyboard couldn't be opened. Use the phone option instead.");
}

static void poll_ime(void) {
    if (!A.ime) return;
    char out[4096];
    int r = plat_ime_poll(out, sizeof(out));
    if (r == 0) return;
    int purpose = A.ime;
    A.ime = IME_NONE;
    A.dirty = 1;
    if (r < 0) return;
    str_trim_inplace(out);
    if (purpose == IME_URL) {
        if (*out && strcmp(out, "http://") != 0) handle_user_input(out);
    } else {
        snprintf(A.search, sizeof(A.search), "%s", out);
        build_groups();
        if (A.search[0]) {
            for (int i = 0; i < A.ge_count; i++)
                if (A.ge[i].kind == GE_SEARCH) { A.ge_sel = -1; select_group(i); break; }
            A.search_count = A.view_count;
            A.focus = 1;
            if (!A.view_count) toast("No channels match your search");
        } else {
            A.ge_sel = -1;
            select_group(0);
        }
    }
}

/* ------------------------------------------------------------------ */
/* drawing helpers                                                     */
/* ------------------------------------------------------------------ */
static void draw_background(void) { gfx_vgradient(C, 0, 0, SCREEN_W, SCREEN_H, C_BG_TOP, C_BG_BOT); }

typedef struct { const char *sym; uint32_t col; const char *label; } Hint;

static void draw_hints(const Hint *h, int n, int y) {
    Font *fs = font_get(0, 36), *ft = font_get(0, 30);
    int x = 80;
    for (int i = 0; i < n; i++) {
        if (h[i].sym) {
            x += draw_text(C, fs, x, y - 3, h[i].col, h[i].sym, 0) + 12;
        }
        x += draw_text(C, ft, x, y, C_TEXT2, h[i].label, 0) + 46;
    }
}

static void draw_topbar(const char *title, const char *right) {
    Font *fb = font_get(1, 50), *fr = font_get(0, 30);
    draw_text(C, fb, 80, 44, C_TEXT, title, 1100);
    if (right) {
        int w = text_width(fr, right);
        if (w > 700) w = 700;
        draw_text(C, fr, SCREEN_W - 80 - w, 58, C_TEXT2, right, 700);
    }
    gfx_fill_rect(C, 80, 124, SCREEN_W - 160, 2, RGBA(255, 255, 255, 22));
}

static void draw_spinner(int cx, int cy, int r) {
    int n = 12;
    int phase = (int)((A.now / 80) % (uint64_t)n);
    for (int i = 0; i < n; i++) {
        float a = (float)i / n * 6.2831853f;
        int d = (i - phase + n) % n;
        unsigned alpha = (unsigned)(255 - d * 18);
        gfx_fill_circle(C, cx + (int)(sinf(a) * r), cy - (int)(cosf(a) * r), r / 6 + 1, RGBA(0x8C, 0xB0, 0xFF, alpha));
    }
}

static void draw_toast(void) {
    if (!A.toast[0] || A.now > A.toast_until) return;
    Font *f = font_get(0, 32);
    int w = text_width(f, A.toast) + 80;
    if (w > 1400) w = 1400;
    int x = (SCREEN_W - w) / 2, y = 26;
    gfx_fill_round_rect(C, x, y, w, 76, 38, RGB(0x10, 0x18, 0x28));
    gfx_stroke_round_rect(C, x, y, w, 76, 38, 2, RGBA(0x2F, 0x7C, 0xF6, 200));
    draw_text_centered(C, f, SCREEN_W / 2, y + 18, C_TEXT, A.toast, w - 60);
}

static void draw_message(void) {
    if (!A.msg_open) return;
    gfx_fill_rect(C, 0, 0, SCREEN_W, SCREEN_H, RGBA(0, 0, 0, 170));
    int w = 1100;
    Font *ft = font_get(1, 46), *fb = font_get(0, 34);
    int bh = draw_text_wrapped(NULL, fb, 0, 0, w - 120, 0, A.msg_body, 10);
    int h = 120 + 70 + bh + 130;
    int x = (SCREEN_W - w) / 2, y = (SCREEN_H - h) / 2;
    gfx_fill_round_rect(C, x, y, w, h, 28, C_PANEL);
    gfx_stroke_round_rect(C, x, y, w, h, 28, 2, RGBA(255, 255, 255, 30));
    draw_text(C, ft, x + 60, y + 56, C_TEXT, A.msg_title, w - 120);
    draw_text_wrapped(C, fb, x + 60, y + 140, w - 120, C_TEXT2, A.msg_body, 10);
    int by = y + h - 100;
    gfx_fill_round_rect(C, x + w / 2 - 130, by, 260, 70, 35, C_ACCENT);
    Font *fbtn = font_get(1, 34);
    char lab[32];
    snprintf(lab, sizeof(lab), SYM_X "  OK");
    draw_text_centered(C, fbtn, x + w / 2, by + 14, RGB(255, 255, 255), lab, 0);
}

/* ------------------------------------------------------------------ */
/* screens                                                             */
/* ------------------------------------------------------------------ */
typedef struct { const char *title, *desc; int action; } HomeItem;
enum { HA_PHONE, HA_USB, HA_TYPE, HA_CHANNELS, HA_RELOAD };

static int home_items(HomeItem *it) {
    int n = 0;
    if (A.have_pl) it[n++] = (HomeItem){"Back to my channels", NULL, HA_CHANNELS};
    else if (A.saved_kind != SRC_NONE) it[n++] = (HomeItem){"Open my last playlist", NULL, HA_RELOAD};
    it[n++] = (HomeItem){"Send a link from my phone", "Scan a QR code with your phone, paste your link, tap Send.", HA_PHONE};
    it[n++] = (HomeItem){"Open a playlist from USB", "Reads .m3u and .m3u8 files from a USB drive.", HA_USB};
    it[n++] = (HomeItem){"Type a link", "Use the PS4 on-screen keyboard.", HA_TYPE};
    return n;
}

static void draw_home(void) {
    draw_background();
    Font *fbig = font_get(1, 84), *fsub = font_get(0, 36);
    draw_text(C, fbig, 140, 110, C_TEXT, "IPTV Player", 0);
    draw_text(C, fsub, 144, 220, C_TEXT2, "Watch your M3U / M3U8 playlists on PS4", 0);

    HomeItem it[6];
    int n = home_items(it);
    if (A.home_sel >= n) A.home_sel = n - 1;
    Font *ft = font_get(1, 44), *fd = font_get(0, 30);
    int y = 330;
    for (int i = 0; i < n; i++) {
        int sel = i == A.home_sel;
        int h = 140;
        gfx_fill_round_rect(C, 140, y, 1100, h, 26, sel ? C_ACCENT : C_PANEL);
        if (!sel) gfx_stroke_round_rect(C, 140, y, 1100, h, 26, 2, RGBA(255, 255, 255, 18));
        const char *desc = it[i].desc;
        char tmp[300];
        if (it[i].action == HA_CHANNELS) {
            snprintf(tmp, sizeof(tmp), "%d channels loaded", A.pl.count);
            desc = tmp;
        } else if (it[i].action == HA_RELOAD) {
            snprintf(tmp, sizeof(tmp), "%s", A.saved_src);
            desc = tmp;
        }
        draw_text(C, ft, 190, y + 26, RGB(255, 255, 255), it[i].title, 1000);
        draw_text(C, fd, 192, y + 86, sel ? RGB(0xDD, 0xE8, 0xFF) : C_TEXT2, desc, 1000);
        y += h + 24;
    }

    /* phone address card on the right */
    int px = 1320, py = 330, pw = 460;
    gfx_fill_round_rect(C, px, py, pw, 300, 26, C_PANEL);
    Font *fh = font_get(1, 32), *fp = font_get(0, 28);
    draw_text(C, fh, px + 36, py + 34, C_TEXT, "Phone link", 0);
    if (A.port && A.ip[0]) {
        draw_text_wrapped(C, fp, px + 36, py + 92, pw - 72, C_TEXT2,
                          "On your phone, open this address any time to send a new link:", 6);
        draw_text(C, font_get(1, 32), px + 36, py + 212, C_GOOD, A.phone_url, pw - 72);
    } else {
        draw_text_wrapped(C, fp, px + 36, py + 92, pw - 72, C_TEXT2,
                          "Connect the PS4 to your network to use your phone.", 6);
    }

    Hint h[] = {{SYM_X, C_BTN_X, "Select"}};
    draw_hints(h, 1, 1000);
    char v[64];
    snprintf(v, sizeof(v), "v" APP_VERSION);
    draw_text(C, font_get(0, 26), SCREEN_W - 80 - text_width(font_get(0, 26), v), 1004, C_TEXT3, v, 0);
}

static void draw_qr(int x, int y, int size) {
    gfx_fill_round_rect(C, x, y, size, size, 24, RGB(255, 255, 255));
    if (!A.qr_ok) return;
    int n = qrcodegen_getSize(A.qr);
    int border = 4;
    int mod = size / (n + border * 2);
    int off_x = x + (size - mod * n) / 2, off_y = y + (size - mod * n) / 2;
    for (int j = 0; j < n; j++)
        for (int i = 0; i < n; i++)
            if (qrcodegen_getModule(A.qr, i, j)) gfx_fill_rect(C, off_x + i * mod, off_y + j * mod, mod, mod, RGB(0, 0, 0));
}

static void draw_phone(void) {
    draw_background();
    draw_topbar("Send a link from your phone", NULL);
    if (!A.port || !A.ip[0]) {
        Font *f = font_get(0, 38);
        draw_text_wrapped(C, f, 160, 300, 1600, C_TEXT2,
                          "Your PS4 isn't connected to a network, or the phone link couldn't start.\n\n"
                          "Check Settings > Network on the PS4, then come back here.", 10);
    } else {
        draw_qr(160, 200, 640);
        Font *fs = font_get(1, 44), *ft = font_get(0, 36);
        int x = 900, y = 210;
        const char *steps[] = {
            "Connect your phone to the same Wi-Fi as your PS4.",
            "Point your phone's camera at this code and open the link.",
            "Paste your playlist link and tap Send to PS4.",
        };
        for (int i = 0; i < 3; i++) {
            gfx_fill_circle(C, x + 30, y + 30, 30, C_ACCENT);
            char num[4];
            snprintf(num, sizeof(num), "%d", i + 1);
            draw_text_centered(C, fs, x + 30, y + 3, RGB(255, 255, 255), num, 0);
            int hgt = draw_text_wrapped(C, ft, x + 90, y + 8, 860, C_TEXT, steps[i], 8);
            y += (hgt > 70 ? hgt : 70) + 44;
        }
        Font *fu = font_get(0, 30);
        draw_text(C, fu, x, y + 10, C_TEXT2, "Or type this address into your phone's browser:", 0);
        draw_text(C, font_get(1, 44), x, y + 56, C_GOOD, A.phone_url, 900);
        y += 160;
        if (A.phone_received_at && A.now - A.phone_received_at < 4000) {
            draw_text(C, font_get(1, 36), x, y, C_GOOD, "Received from your phone!", 0);
        } else {
            draw_spinner(x + 22, y + 22, 18);
            draw_text(C, font_get(0, 34), x + 60, y + 2, C_TEXT2, "Waiting for your phone...", 0);
        }
    }
    Hint h[] = {{SYM_O, C_BTN_O, "Back"}};
    draw_hints(h, 1, 1000);
}

static void fmt_size(uint64_t b, char *out, size_t n) {
    if (b >= 1024 * 1024) snprintf(out, n, "%.1f MB", b / 1048576.0);
    else snprintf(out, n, "%llu KB", (unsigned long long)((b + 1023) / 1024));
}

static void draw_usb(void) {
    draw_background();
    draw_topbar("Open a playlist from USB", NULL);
    if (A.usb_count == 0) {
        Font *f = font_get(0, 38);
        draw_text_wrapped(C, f, 160, 260, 1600, C_TEXT2,
                          "No playlists found.\n\n"
                          "Copy your .m3u or .m3u8 file to a USB drive (exFAT or FAT32), either on the "
                          "top level or inside a folder called IPTV. Plug it into the PS4 and press " SYM_T " to look again.",
                          10);
    } else {
        Font *f = font_get(0, 38), *fs = font_get(0, 30);
        int rows = 10, rh = 76;
        int top = A.usb_sel - rows / 2;
        if (top > A.usb_count - rows) top = A.usb_count - rows;
        if (top < 0) top = 0;
        for (int i = top; i < A.usb_count && i < top + rows; i++) {
            int y = 170 + (i - top) * (rh + 8);
            int sel = i == A.usb_sel;
            gfx_fill_round_rect(C, 80, y, SCREEN_W - 160, rh, 18, sel ? C_ACCENT : C_PANEL);
            draw_text(C, f, 120, y + 16, sel ? RGB(255, 255, 255) : C_TEXT, A.usb[i].label, 1400);
            char sz[32];
            fmt_size(A.usb[i].size, sz, sizeof(sz));
            int w = text_width(fs, sz);
            draw_text(C, fs, SCREEN_W - 120 - w, y + 22, sel ? RGB(0xDD, 0xE8, 0xFF) : C_TEXT2, sz, 0);
        }
    }
    Hint h[] = {{SYM_X, C_BTN_X, "Open"}, {SYM_T, C_BTN_T, "Look again"}, {SYM_O, C_BTN_O, "Back"}};
    draw_hints(h, 3, 1000);
}

static void draw_loading(void) {
    draw_background();
    draw_spinner(SCREEN_W / 2, 430, 56);
    draw_text_centered(C, font_get(1, 50), SCREEN_W / 2, 540, C_TEXT, "Loading playlist...", 0);
    draw_text_centered(C, font_get(0, 30), SCREEN_W / 2, 620, C_TEXT2, A.load_desc, 1500);
    if (A.now - A.load_start > 8000)
        draw_text_centered(C, font_get(0, 30), SCREEN_W / 2, 680, C_TEXT3, "Big playlists can take a little while.", 0);
    Hint h[] = {{SYM_O, C_BTN_O, "Cancel"}};
    draw_hints(h, 1, 1000);
}

#define G_X 80
#define G_W 520
#define L_X 640
#define L_W (SCREEN_W - 80 - L_X)
#define LIST_Y 150
#define G_RH 66
#define C_RH 76
#define G_ROWS 12
#define C_ROWS 10

static void draw_channels(void) {
    draw_background();
    char right[300];
    const char *ttl = A.pl.title[0] ? A.pl.title : (A.src_kind == SRC_FILE ? "Playlist" : "My playlist");
    snprintf(right, sizeof(right), "%s  " "\xC2\xB7" "  %d channels", ttl, A.pl.count);
    draw_topbar("Channels", right);

    /* groups */
    Font *fg = font_get(0, 32), *fgc = font_get(0, 26);
    if (A.ge_sel < A.ge_scroll) A.ge_scroll = A.ge_sel;
    if (A.ge_sel >= A.ge_scroll + G_ROWS) A.ge_scroll = A.ge_sel - G_ROWS + 1;
    for (int i = A.ge_scroll; i < A.ge_count && i < A.ge_scroll + G_ROWS; i++) {
        int y = LIST_Y + (i - A.ge_scroll) * G_RH;
        int sel = i == A.ge_sel;
        if (sel) gfx_fill_round_rect(C, G_X, y, G_W, G_RH - 8, 16, A.focus == 0 ? C_ACCENT : C_ACCENT_DIM);
        char lab[300];
        int cnt;
        ge_label(&A.ge[i], lab, sizeof(lab), &cnt);
        char cs[16] = "";
        if (cnt >= 0) snprintf(cs, sizeof(cs), "%d", cnt);
        int cw = text_width(fgc, cs);
        uint32_t col = sel ? RGB(255, 255, 255) : C_TEXT2;
        if (A.ge[i].kind == GE_FAV && !sel) col = C_STAR;
        draw_text(C, fg, G_X + 24, y + 11, col, lab, G_W - 60 - cw);
        draw_text(C, fgc, G_X + G_W - 20 - cw, y + 16, sel ? RGB(0xDD, 0xE8, 0xFF) : C_TEXT3, cs, 0);
    }
    if (A.ge_count > G_ROWS) {
        int track = G_ROWS * G_RH - 8;
        int th = track * G_ROWS / A.ge_count;
        if (th < 30) th = 30;
        int ty = LIST_Y + (track - th) * A.ge_scroll / (A.ge_count - G_ROWS);
        gfx_fill_round_rect(C, G_X + G_W + 8, ty, 6, th, 3, RGBA(255, 255, 255, 50));
    }

    /* channels */
    gfx_fill_round_rect(C, L_X - 10, LIST_Y - 10, L_W + 20, C_ROWS * C_RH + 12, 24, RGBA(0, 0, 0, 60));
    if (A.view_count == 0) {
        Font *f = font_get(0, 36);
        const char *t = A.ge[A.ge_sel].kind == GE_FAV
                            ? "No favourites yet. Highlight a channel and press " SYM_S " to add it here."
                            : "No channels here.";
        draw_text_wrapped(C, f, L_X + 40, LIST_Y + 40, L_W - 80, C_TEXT2, t, 8);
    } else {
        if (A.ch_sel < A.ch_scroll) A.ch_scroll = A.ch_sel;
        if (A.ch_sel >= A.ch_scroll + C_ROWS) A.ch_scroll = A.ch_sel - C_ROWS + 1;
        Font *fn = font_get(0, 38), *fnum = font_get(0, 30), *fgr = font_get(0, 26);
        int show_group = A.ge[A.ge_sel].kind != GE_GROUP && A.pl.group_count > 1;
        for (int i = A.ch_scroll; i < A.view_count && i < A.ch_scroll + C_ROWS; i++) {
            int y = LIST_Y + (i - A.ch_scroll) * C_RH;
            int sel = i == A.ch_sel;
            const Channel *ch = &A.pl.ch[A.view[i]];
            if (sel) gfx_fill_round_rect(C, L_X, y, L_W, C_RH - 6, 16, A.focus == 1 ? C_ACCENT : C_ACCENT_DIM);
            char num[16];
            snprintf(num, sizeof(num), "%d", A.view[i] + 1);
            int nw = text_width(fnum, num);
            draw_text(C, fnum, L_X + 110 - nw, y + 20, sel ? RGB(0xDD, 0xE8, 0xFF) : C_TEXT3, num, 0);
            int x = L_X + 140;
            int is_fav = A.fav_count && fav_find(pl_str(&A.pl, ch->url)) >= 0;
            int right_w = 0;
            if (show_group) {
                const char *gname = pl_str(&A.pl, A.pl.groups[ch->group].name);
                int gw = text_width(fgr, gname);
                if (gw > 360) gw = 360;
                draw_text(C, fgr, L_X + L_W - 30 - gw, y + 24, sel ? RGB(0xDD, 0xE8, 0xFF) : C_TEXT3, gname, 360);
                right_w = gw + 40;
            }
            if (is_fav) {
                draw_text(C, fn, x, y + 14, C_STAR, SYM_STAR, 0);
                x += 50;
            }
            draw_text(C, fn, x, y + 14, sel ? RGB(255, 255, 255) : C_TEXT, pl_str(&A.pl, ch->name),
                      L_X + L_W - x - 30 - right_w);
        }
        if (A.view_count > C_ROWS) {
            int track = C_ROWS * C_RH - 6;
            int th = track * C_ROWS / A.view_count;
            if (th < 30) th = 30;
            int ty = LIST_Y + (track - th) * A.ch_scroll / (A.view_count - C_ROWS);
            gfx_fill_round_rect(C, L_X + L_W + 2, ty, 6, th, 3, RGBA(255, 255, 255, 50));
        }
    }

    Hint h[] = {{SYM_X, C_BTN_X, "Watch"}, {SYM_S, C_BTN_S, "Favourite"}, {SYM_T, C_BTN_T, "Search"},
                {NULL, 0, "L1/R1  Page"}, {NULL, 0, "OPTIONS  Menu"}};
    draw_hints(h, 5, 1000);
}

static void draw_playing(void) {
    int pstate = player_state();
    if (A.have_frame) {
        yuv_draw_frame(C, &A.frame);
    } else {
        gfx_clear(C, RGB(0, 0, 0));
    }
    const Channel *ch = &A.pl.ch[A.play_ch];
    int last_try = A.try_idx + 1 >= A.try_count;
    int failed = (last_try || A.have_frame) &&
                 (pstate == PLAYER_ERROR || pstate == PLAYER_ENDED || (!A.have_frame && A.now - A.play_start > 30000));
    int waiting = !failed && (!A.have_frame || pstate == PLAYER_BUFFERING ||
                               (A.last_frame_ms && A.now - A.last_frame_ms > 1500));

    if (failed) {
        int w = 1100, h = 270, x = (SCREEN_W - w) / 2, y = (SCREEN_H - h) / 2 - 60;
        gfx_fill_round_rect(C, x, y, w, h, 28, RGB(0x16, 0x20, 0x34));
        draw_text_centered(C, font_get(1, 46), SCREEN_W / 2, y + 50, C_TEXT,
                           pstate == PLAYER_ENDED && A.have_frame ? "The stream stopped" : "Can't play this channel", 0);
        draw_text_wrapped(C, font_get(0, 32), x + 70, y + 130, w - 140, C_TEXT2,
                          "The channel may be offline, or it uses a format the PS4's video player doesn't support. "
                          "Press " SYM_X " to try again.", 8);
        A.banner_until = A.now + 1000;
    } else if (waiting) {
        if (!A.have_frame) {
            draw_spinner(SCREEN_W / 2, SCREEN_H / 2 - 60, 50);
            draw_text_centered(C, font_get(1, 40), SCREEN_W / 2, SCREEN_H / 2 + 20, C_TEXT, "Tuning in...", 0);
            draw_text_centered(C, font_get(0, 34), SCREEN_W / 2, SCREEN_H / 2 + 80, C_TEXT2, pl_str(&A.pl, ch->name), 1400);
        } else {
            gfx_fill_round_rect(C, SCREEN_W - 150, 60, 90, 90, 45, RGBA(0, 0, 0, 150));
            draw_spinner(SCREEN_W - 105, 105, 26);
        }
    }

    if (A.now < A.banner_until || failed) {
        int bh = 230, by = SCREEN_H - bh;
        for (int j = 0; j < bh; j++) {
            unsigned a = (unsigned)(j * 230 / bh);
            gfx_fill_rect(C, 0, by + j, SCREEN_W, 1, RGBA(0, 0, 0, a));
        }
        char num[16];
        snprintf(num, sizeof(num), "%d", A.play_ch + 1);
        Font *fnum = font_get(1, 64), *fname = font_get(1, 52), *fg = font_get(0, 30);
        int nw = draw_text(C, fnum, 90, SCREEN_H - 190, C_ACCENT, num, 0);
        int x = 90 + nw + 36;
        if (A.fav_count && fav_find(pl_str(&A.pl, ch->url)) >= 0) x += draw_text(C, fname, x, SCREEN_H - 184, C_STAR, SYM_STAR " ", 0);
        draw_text(C, fname, x, SCREEN_H - 184, C_TEXT, pl_str(&A.pl, ch->name), SCREEN_W - x - 90);
        draw_text(C, fg, 92, SCREEN_H - 100, C_TEXT2, pl_str(&A.pl, A.pl.groups[ch->group].name), 900);
        Font *fh = font_get(0, 28);
        const char *hint = SYM_UPDN " Change channel     " SYM_X " Info     " SYM_S " Favourite     " SYM_O " Back to list";
        int hw = text_width(fh, hint);
        draw_text(C, fh, SCREEN_W - 90 - hw, SCREEN_H - 98, C_TEXT2, hint, 0);
    }

    if (A.info) {
        char t[800];
        snprintf(t, sizeof(t),
                 "Stream (try %d of %d): %s\n\nVideo: %dx%d  pitch %d  crop %d/%d/%d/%d  %s  colour fix %s\nPlayer: %s",
                 A.try_idx + 1, A.try_count, A.try_count ? A.try_url[A.try_idx] : pl_str(&A.pl, ch->url), A.frame.width, A.frame.height, A.frame.pitch, A.frame.crop_left,
                 A.frame.crop_right, A.frame.crop_top, A.frame.crop_bottom, A.frame.full_range ? "full" : "limited",
                 A.uv_mode ? "B" : "A", player_debug());
        int w = 1500, x = (SCREEN_W - w) / 2, y = 80;
        int h = draw_text_wrapped(NULL, font_get(0, 28), 0, 0, w - 80, 0, t, 4) + 80;
        gfx_fill_round_rect(C, x, y, w, h, 20, RGBA(0, 0, 0, 200));
        draw_text_wrapped(C, font_get(0, 28), x + 40, y + 40, w - 80, C_TEXT, t, 4);
    }
}

/* ------------------------------------------------------------------ */
/* input                                                               */
/* ------------------------------------------------------------------ */
#define REPEATABLE (BTN_UP | BTN_DOWN | BTN_LEFT | BTN_RIGHT | BTN_L1 | BTN_R1)

static void read_input(void) {
    uint32_t now_held = plat_buttons();
    A.pressed = now_held & ~A.held;
    A.held = now_held;
    uint32_t rep = now_held & REPEATABLE;
    if (A.pressed & REPEATABLE) {
        A.rep_btn = A.pressed & REPEATABLE;
        A.rep_start = A.now;
        A.rep_next = A.now + 380;
    } else if (rep && (rep & A.rep_btn)) {
        if (A.now >= A.rep_next) {
            A.pressed |= rep & A.rep_btn;
            int fast = A.now - A.rep_start > 2500;
            A.rep_next = A.now + (fast ? 30 : 75);
        }
    } else {
        A.rep_btn = 0;
    }
    if (A.pressed) A.dirty = 1;
}

static void move_list(int *sel, int count, int delta) {
    if (count <= 0) return;
    int s = *sel + delta;
    if (s < 0) s = (delta == -1 && *sel == 0) ? count - 1 : 0;
    if (s >= count) s = (delta == 1 && *sel == count - 1) ? 0 : count - 1;
    *sel = s;
}

static void open_phone_screen(void) {
    A.scr = SCR_PHONE;
    A.dirty = 1;
}

static void handle_home(uint32_t p) {
    HomeItem it[6];
    int n = home_items(it);
    if (p & BTN_UP) move_list(&A.home_sel, n, -1);
    if (p & BTN_DOWN) move_list(&A.home_sel, n, 1);
    if (p & BTN_CIRCLE && A.have_pl) A.scr = SCR_CHANNELS;
    if (p & BTN_CROSS) {
        switch (it[A.home_sel].action) {
        case HA_PHONE: open_phone_screen(); break;
        case HA_USB: usb_scan(); A.scr = SCR_USB; break;
        case HA_TYPE: open_ime(IME_URL); break;
        case HA_CHANNELS: A.scr = SCR_CHANNELS; break;
        case HA_RELOAD: start_load(A.saved_kind, A.saved_src); break;
        }
    }
}

static void handle_channels(uint32_t p) {
    if (p & BTN_OPTIONS) { A.scr = SCR_HOME; A.home_sel = 0; return; }
    if (p & BTN_CIRCLE) {
        if (A.focus == 1 && A.ge_count > 1) A.focus = 0;
        else if (A.ge[A.ge_sel].kind == GE_SEARCH) { A.search[0] = 0; build_groups(); A.ge_sel = -1; select_group(0); }
        else { A.scr = SCR_HOME; A.home_sel = 0; }
        return;
    }
    if (p & BTN_TRIANGLE) { open_ime(IME_SEARCH); return; }
    if (A.focus == 0) {
        int s = A.ge_sel;
        if (p & BTN_UP) move_list(&s, A.ge_count, -1);
        if (p & BTN_DOWN) move_list(&s, A.ge_count, 1);
        if (p & BTN_L1) { s -= G_ROWS; if (s < 0) s = 0; }
        if (p & BTN_R1) { s += G_ROWS; if (s >= A.ge_count) s = A.ge_count - 1; }
        if (s != A.ge_sel) select_group(s);
        if ((p & (BTN_RIGHT | BTN_CROSS)) && A.view_count) A.focus = 1;
    } else {
        if (p & BTN_UP) move_list(&A.ch_sel, A.view_count, -1);
        if (p & BTN_DOWN) move_list(&A.ch_sel, A.view_count, 1);
        if (p & BTN_L1) { A.ch_sel -= C_ROWS; if (A.ch_sel < 0) A.ch_sel = 0; }
        if (p & BTN_R1) { A.ch_sel += C_ROWS; if (A.ch_sel >= A.view_count) A.ch_sel = A.view_count ? A.view_count - 1 : 0; }
        if (p & BTN_LEFT) A.focus = 0;
        if ((p & BTN_CROSS) && A.view_count) start_playing(A.ch_sel);
        if ((p & BTN_SQUARE) && A.view_count) {
            const char *url = pl_str(&A.pl, A.pl.ch[A.view[A.ch_sel]].url);
            int fi = fav_find(url);
            if (fi >= 0) { fav_remove(fi); toast("Removed from favourites"); }
            else { fav_add(url); toast("Added to favourites"); }
            fav_save();
            if (A.ge[A.ge_sel].kind == GE_FAV) build_view();
        }
    }
}

static void handle_playing(uint32_t p) {
    if (p & BTN_CIRCLE) { stop_playing(); return; }
    if (p & (BTN_UP | BTN_R1)) { start_playing(A.play_pos - 1); return; }
    if (p & (BTN_DOWN | BTN_L1)) { start_playing(A.play_pos + 1); return; }
    if (p & BTN_CROSS) {
        int st = player_state();
        if (st == PLAYER_ERROR || st == PLAYER_ENDED || (!A.have_frame && A.now - A.play_start > 30000)) {
            start_playing(A.play_pos);
        } else {
            A.banner_until = A.now < A.banner_until ? 0 : A.now + 6000;
        }
    }
    if (p & BTN_SQUARE) {
        const char *url = pl_str(&A.pl, A.pl.ch[A.play_ch].url);
        int fi = fav_find(url);
        if (fi >= 0) { fav_remove(fi); toast("Removed from favourites"); }
        else { fav_add(url); toast("Added to favourites"); }
        fav_save();
        A.banner_until = A.now + 4000;
    }
    if (p & BTN_R3) A.info = !A.info;
    if (p & BTN_L3) { A.uv_mode = !A.uv_mode; A.frame.uv_mode = A.uv_mode; toast(A.uv_mode ? "Colour fix B" : "Colour fix A"); }
    if (p & BTN_OPTIONS) { stop_playing(); A.scr = SCR_HOME; A.home_sel = 0; }
}

/* ------------------------------------------------------------------ */
/* main loop                                                           */
/* ------------------------------------------------------------------ */
extern const unsigned char font_regular_ttf[];
extern const unsigned char font_bold_ttf[];

int app_init(void) {
    memset(&A, 0, sizeof(A));
    C = plat_canvas();
    font_system_init(font_regular_ttf, font_bold_ttf);
    yuv_init(3);
    plat_mkdir(plat_data_dir());
    load_last_source();
    fav_load();
    A.now = plat_now_ms();
    A.port = httpd_start();
    plat_get_ip(A.ip, sizeof(A.ip));
    if (A.port && A.ip[0]) {
        snprintf(A.phone_url, sizeof(A.phone_url), "http://%s:%d", A.ip, A.port);
        uint8_t tmp[qrcodegen_BUFFER_LEN_MAX];
        A.qr_ok = qrcodegen_encodeText(A.phone_url, tmp, A.qr, qrcodegen_Ecc_MEDIUM, 1, 15, qrcodegen_Mask_AUTO, true);
    }
    A.scr = SCR_HOME;
    A.dirty = 1;
    /* Pick up where the user left off, unless that crashed last time */
    int crashed = check_previous_crash();
    if (!crashed && A.saved_kind != SRC_NONE) start_load(A.saved_kind, A.saved_src);
    return 1;
}

int app_needs_redraw(void) { return A.dirty; }

static void refresh_ip(void) {
    static uint64_t last;
    if (A.now - last < 5000) return;
    last = A.now;
    char ip[48] = "";
    plat_get_ip(ip, sizeof(ip));
    if (strcmp(ip, A.ip) != 0) {
        snprintf(A.ip, sizeof(A.ip), "%s", ip);
        A.qr_ok = 0;
        A.phone_url[0] = 0;
        if (A.port && A.ip[0]) {
            snprintf(A.phone_url, sizeof(A.phone_url), "http://%s:%d", A.ip, A.port);
            uint8_t tmp[qrcodegen_BUFFER_LEN_MAX];
            A.qr_ok = qrcodegen_encodeText(A.phone_url, tmp, A.qr, qrcodegen_Ecc_MEDIUM, 1, 15, qrcodegen_Mask_AUTO, true);
        }
        A.dirty = 1;
    }
}

void app_frame(void) {
    A.now = plat_now_ms();
    read_input();
    poll_ime();
    refresh_ip();

    /* phone submissions */
    char *sent;
    if (!A.ime && !A.loading && httpd_take(&sent)) {
        A.phone_received_at = A.now;
        A.msg_open = 0;
        toast("Received from your phone");
        handle_user_input(sent);
        free(sent);
    }

    if (A.loading && A.load_done) finish_load();

    uint32_t p = A.ime ? 0 : A.pressed;
    if (A.msg_open) {
        if (p & (BTN_CROSS | BTN_CIRCLE)) { A.msg_open = 0; A.dirty = 1; }
        p = 0;
    }

    switch (A.scr) {
    case SCR_HOME: handle_home(p); break;
    case SCR_PHONE: if (p & BTN_CIRCLE) A.scr = A.have_pl ? SCR_CHANNELS : SCR_HOME; break;
    case SCR_USB:
        if (p & BTN_UP) move_list(&A.usb_sel, A.usb_count, -1);
        if (p & BTN_DOWN) move_list(&A.usb_sel, A.usb_count, 1);
        if (p & BTN_TRIANGLE) usb_scan();
        if (p & BTN_CIRCLE) A.scr = SCR_HOME;
        if ((p & BTN_CROSS) && A.usb_count) start_load(SRC_FILE, A.usb[A.usb_sel].path);
        break;
    case SCR_LOADING:
        if (p & BTN_CIRCLE) {
            A.load_cancelled = 1;
            A.scr = A.have_pl ? SCR_CHANNELS : SCR_HOME;
            /* the thread finishes in the background and its result is dropped */
        }
        break;
    case SCR_CHANNELS: if (A.have_pl) handle_channels(p); else A.scr = SCR_HOME; break;
    case SCR_PLAYING: handle_playing(p); break;
    }

    /* animation / video need continuous redraws; timed overlays need one redraw when they expire */
    static int toast_drawn, banner_drawn;
    int animate = A.scr == SCR_LOADING || A.scr == SCR_PHONE;
    if (toast_drawn && A.now > A.toast_until) A.dirty = 1;
    if (banner_drawn && A.now >= A.banner_until) A.dirty = 1;
    if (A.scr == SCR_PLAYING) {
        VideoFrame f;
        if (player_get_frame(&f)) {
            f.uv_mode = A.uv_mode;
            if (A.frame_phase == 0) {
                char d[1400];
                snprintf(d, sizeof(d), "%dx%d pitch %d crop %d/%d/%d/%d %s", f.width, f.height, f.pitch,
                         f.crop_left, f.crop_right, f.crop_top, f.crop_bottom, pl_str(&A.pl, A.pl.ch[A.play_ch].url));
                phase_set("frame", d);
                A.frame_phase = 1;
                A.first_frame_ms = A.now;
            }
            A.frame = f;
            A.have_frame = 1;
            A.last_frame_ms = A.now;
            A.dirty = 1;
        }
        if (A.frame_phase == 1 && A.now - A.first_frame_ms > 5000) { phase_clear(); A.frame_phase = 2; }
        if (!A.have_frame && A.try_idx + 1 < A.try_count) {
            int pst = player_state();
            if (pst == PLAYER_ERROR || pst == PLAYER_ENDED || A.now - A.play_start > 15000) {
                A.try_idx++;
                open_try();
                A.dirty = 1;
            }
        }
        int st = player_state();
        if (st != A.last_pstate) { A.last_pstate = st; A.dirty = 1; }
        if (!A.have_frame) animate = 1;
        if (A.last_frame_ms && A.now - A.last_frame_ms > 1500) animate = 1;
        if (A.info && A.now % 1000 < 20) A.dirty = 1;
    }
    if (animate) A.dirty = 1;

    if (!A.dirty) {
        plat_sleep_ms(8);
        return;
    }
    A.dirty = 0;

    switch (A.scr) {
    case SCR_HOME: draw_home(); break;
    case SCR_PHONE: draw_phone(); break;
    case SCR_USB: draw_usb(); break;
    case SCR_LOADING: draw_loading(); break;
    case SCR_CHANNELS: if (A.have_pl) draw_channels(); else draw_home(); break;
    case SCR_PLAYING: draw_playing(); break;
    }
    draw_toast();
    draw_message();
    toast_drawn = A.toast[0] && A.now <= A.toast_until;
    banner_drawn = A.scr == SCR_PLAYING && A.now < A.banner_until;
    plat_present();
}
