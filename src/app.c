#include "app.h"
#include "gfx.h"
#include "httpd.h"
#include "proxy.h"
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
typedef enum { SCR_HOME, SCR_PHONE, SCR_USB, SCR_LOADING, SCR_CHANNELS, SCR_PLAYING, SCR_PLAYLISTS, SCR_XTREAM } Screen;
typedef enum { SRC_NONE, SRC_URL, SRC_FILE, SRC_TEXT, SRC_XTREAM } SrcKind;
enum { GE_ALL, GE_FAV, GE_SEARCH, GE_GROUP };
enum { IME_NONE, IME_URL, IME_SEARCH, IME_XT_SERVER, IME_XT_USER, IME_XT_PASS };
enum { CONF_NONE, CONF_DEL_ONE, CONF_DEL_ALL };

#define MAX_SAVED 40
typedef struct {
    int  kind;        /* SRC_URL, SRC_FILE or SRC_XTREAM */
    char name[160];
    char src[1024];   /* link, file path, or Xtream server */
    char user[256];
    char pass[256];
} SavedPl;

typedef struct { int kind, gidx; } GroupEntry;
typedef struct { char path[512]; char label[256]; uint64_t size; } UsbFile;

typedef struct {
    /* input */
    SrcKind kind;
    char   *src;
    char   *user, *pass;      /* Xtream login */
    /* output */
    int      ok;
    int      autoplay;
    Playlist pl;
    SrcKind  save_kind;
    char    *save_src;
    char     err[768];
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
    char src_user[256], src_pass[256];
    SrcKind saved_kind;               /* last playlist (reopened at start) */
    char saved_src[2048];
    char saved_user[256], saved_pass[256];

    /* my playlists */
    SavedPl saved[MAX_SAVED];
    int saved_count, pls_sel;

    /* xtream form */
    char xt_server[512], xt_user[256], xt_pass[256];
    int xt_sel;

    /* confirm dialog */
    int  confirm;            /* CONF_* */
    int  confirm_arg;
    char confirm_title[160];
    char confirm_body[512];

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
    char try_url[6][2048];     /* versions of the channel link to try in turn */
    int try_relay[6];          /* 1 = through the in-app relay, 0 = direct */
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

static const char *kind_word(int k) { return k == SRC_FILE ? "file" : k == SRC_XTREAM ? "xtream" : "url"; }
static int kind_from_word(const char *w) {
    return !strcmp(w, "file") ? SRC_FILE : !strcmp(w, "xtream") ? SRC_XTREAM : !strcmp(w, "url") ? SRC_URL : SRC_NONE;
}

/* split text into up to n lines (in place); returns number of lines */
static int split_lines(char *s, char **out, int n, char sep) {
    int c = 0;
    while (c < n) {
        out[c++] = s;
        char *e = strchr(s, sep);
        if (!e) break;
        *e = 0;
        if (e > s && e[-1] == '\r') e[-1] = 0;
        s = e + 1;
    }
    return c;
}

static void save_last_source(SrcKind k, const char *src, const char *user, const char *pass) {
    char p[600];
    settings_path(p, sizeof(p), "last.txt");
    Buf b = {0};
    buf_append_str(&b, kind_word(k)); buf_append_str(&b, "\n");
    buf_append_str(&b, src); buf_append_str(&b, "\n");
    buf_append_str(&b, user ? user : ""); buf_append_str(&b, "\n");
    buf_append_str(&b, pass ? pass : ""); buf_append_str(&b, "\n");
    write_whole_file(p, b.data, b.len);
    buf_free(&b);
    A.saved_kind = k;
    snprintf(A.saved_src, sizeof(A.saved_src), "%s", src);
    snprintf(A.saved_user, sizeof(A.saved_user), "%s", user ? user : "");
    snprintf(A.saved_pass, sizeof(A.saved_pass), "%s", pass ? pass : "");
}

static void clear_last_source(void) {
    char p[600];
    settings_path(p, sizeof(p), "last.txt");
    plat_remove(p);
    A.saved_kind = SRC_NONE;
    A.saved_src[0] = A.saved_user[0] = A.saved_pass[0] = 0;
}

static void load_last_source(void) {
    char p[600], *data = NULL;
    size_t len;
    settings_path(p, sizeof(p), "last.txt");
    A.saved_kind = SRC_NONE;
    if (!read_whole_file(p, &data, &len, 65536)) return;
    char *ln[4] = {0};
    int n = split_lines(data, ln, 4, '\n');
    if (n >= 2 && ln[1][0]) {
        A.saved_kind = kind_from_word(ln[0]);
        snprintf(A.saved_src, sizeof(A.saved_src), "%s", ln[1]);
        snprintf(A.saved_user, sizeof(A.saved_user), "%s", n > 2 ? ln[2] : "");
        snprintf(A.saved_pass, sizeof(A.saved_pass), "%s", n > 3 ? ln[3] : "");
        str_trim_inplace(A.saved_src);
        if (A.saved_kind == SRC_XTREAM && (!A.saved_user[0] || !A.saved_pass[0])) A.saved_kind = SRC_NONE;
    }
    free(data);
}

/* ---- my playlists: one per line, kind TAB name TAB source TAB user TAB pass ---- */
static void clean_field(char *s) { for (; *s; s++) if (*s == '\t' || *s == '\n' || *s == '\r') *s = ' '; }

static void saved_write(void) {
    char p[600];
    settings_path(p, sizeof(p), "playlists.txt");
    Buf b = {0};
    for (int i = 0; i < A.saved_count; i++) {
        SavedPl *s = &A.saved[i];
        clean_field(s->name); clean_field(s->src); clean_field(s->user); clean_field(s->pass);
        buf_append_str(&b, kind_word(s->kind)); buf_append_str(&b, "\t");
        buf_append_str(&b, s->name); buf_append_str(&b, "\t");
        buf_append_str(&b, s->src); buf_append_str(&b, "\t");
        buf_append_str(&b, s->user); buf_append_str(&b, "\t");
        buf_append_str(&b, s->pass); buf_append_str(&b, "\n");
    }
    if (b.len) write_whole_file(p, b.data, b.len);
    else plat_remove(p);
    buf_free(&b);
}

static void saved_read(void) {
    char p[600], *data = NULL;
    size_t len;
    A.saved_count = 0;
    settings_path(p, sizeof(p), "playlists.txt");
    if (!read_whole_file(p, &data, &len, 1024 * 1024)) return;
    char *line = data;
    while (*line && A.saved_count < MAX_SAVED) {
        char *e = strchr(line, '\n');
        if (e) *e = 0;
        char *f[5] = {0};
        int n = split_lines(line, f, 5, '\t');
        if (n >= 3 && kind_from_word(f[0]) != SRC_NONE && f[2][0]) {
            SavedPl *s = &A.saved[A.saved_count++];
            memset(s, 0, sizeof(*s));
            s->kind = kind_from_word(f[0]);
            snprintf(s->name, sizeof(s->name), "%s", f[1]);
            snprintf(s->src, sizeof(s->src), "%s", f[2]);
            if (n > 3) snprintf(s->user, sizeof(s->user), "%s", f[3]);
            if (n > 4) snprintf(s->pass, sizeof(s->pass), "%s", f[4]);
        }
        if (!e) break;
        line = e + 1;
    }
    free(data);
}

static void host_of(const char *url, char *out, size_t n) {
    const char *h = strstr(url, "://");
    h = h ? h + 3 : url;
    size_t l = strcspn(h, "/?#:");
    if (l >= n) l = n - 1;
    memcpy(out, h, l);
    out[l] = 0;
}

static void make_saved_name(int kind, const char *src, const char *user, char *out, size_t n) {
    char host[200];
    if (kind == SRC_XTREAM) {
        host_of(src, host, sizeof(host));
        snprintf(out, n, "%s  \xC2\xB7  %s", host, user);
    } else if (kind == SRC_FILE) {
        const char *b = strrchr(src, '/');
        b = b ? b + 1 : src;
        if (!strncmp(b, "pasted", 6)) snprintf(out, n, "Pasted from phone");
        else snprintf(out, n, "%s", b);
    } else {
        host_of(src, host, sizeof(host));
        snprintf(out, n, "%s", host[0] ? host : src);
    }
}

static int saved_matches(const SavedPl *s, int kind, const char *src, const char *user) {
    return s->kind == kind && !strcmp(s->src, src) && !strcmp(s->user, user ? user : "");
}

/* add (or move to the top) after a successful load */
static void saved_add(int kind, const char *src, const char *user, const char *pass) {
    SavedPl e;
    memset(&e, 0, sizeof(e));
    e.kind = kind;
    snprintf(e.src, sizeof(e.src), "%s", src);
    snprintf(e.user, sizeof(e.user), "%s", user ? user : "");
    snprintf(e.pass, sizeof(e.pass), "%s", pass ? pass : "");
    make_saved_name(kind, src, e.user, e.name, sizeof(e.name));
    int at = -1;
    for (int i = 0; i < A.saved_count; i++) if (saved_matches(&A.saved[i], kind, src, e.user)) { at = i; break; }
    if (at < 0) at = A.saved_count < MAX_SAVED ? A.saved_count++ : MAX_SAVED - 1;
    memmove(&A.saved[1], &A.saved[0], (size_t)at * sizeof(SavedPl));
    A.saved[0] = e;
    saved_write();
}

/* a pasted playlist is a file we made ourselves, so deleting removes it too */
static int is_our_file(const char *path) {
    size_t dl = strlen(plat_data_dir());
    if (strncmp(path, plat_data_dir(), dl) != 0 || path[dl] != '/') return 0;
    return !strncmp(path + dl + 1, "pasted", 6);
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
/* Read an Xtream account's live channels through player_api.php and turn
 * them into M3U text. check_auth: first ask the server if the login is valid. */
static int xtream_fetch(const XtreamLogin *x, int check_auth, char **text, size_t *len, char *err, size_t errlen) {
    char url[2048];
    char *cats = NULL, *streams = NULL;
    size_t cl = 0, sl = 0;
    if (check_auth) {
        char *info = NULL;
        size_t il = 0;
        xtream_api_url(x, NULL, url, sizeof(url));
        phase_set("download", "xtream login");
        int r = plat_http_get(url, &info, &il, err, errlen);
        phase_clear();
        if (r != 1) return 0;
        int ok = xtream_check_auth(info, il, err, errlen);
        free(info);
        if (!ok) return 0;
    }
    xtream_api_url(x, "get_live_categories", url, sizeof(url));
    phase_set("download", "xtream categories");
    char e2[512];
    if (plat_http_get(url, &cats, &cl, e2, sizeof(e2)) != 1) { cats = NULL; cl = 0; }
    xtream_api_url(x, "get_live_streams", url, sizeof(url));
    phase_set("download", "xtream channels");
    int r = plat_http_get(url, &streams, &sl, err, errlen);
    phase_clear();
    if (r != 1) { free(cats); return 0; }
    int count = 0;
    phase_set("read", "xtream channel list");
    char *m3u = xtream_to_m3u(x, cats, cl, streams, sl, len, &count);
    phase_clear();
    free(cats);
    free(streams);
    if (!m3u || count == 0) {
        free(m3u);
        snprintf(err, errlen, "The login worked but no live channels came back. Check your subscription is active.");
        return 0;
    }
    *text = m3u;
    return 1;
}

/* A get.php link the provider refused: try the same account through the login API. */
static int try_xtream(LoadJob *j, char **text, size_t *len) {
    XtreamLogin x;
    if (!xtream_from_url(j->src, &x)) return 0;
    char err[512] = "";
    if (xtream_fetch(&x, 0, text, len, err, sizeof(err))) return 1;
    size_t l = strlen(j->err);
    snprintf(j->err + l, sizeof(j->err) - l, "\n\nLogging in to the account directly didn't work either: %s", err);
    return 0;
}

static void *load_main(void *arg) {
    LoadJob *j = (LoadJob *)arg;
    char *text = NULL;
    size_t len = 0;
    const char *base = NULL;
    j->ok = 0;

    if (j->kind == SRC_XTREAM) {
        XtreamLogin x;
        if (!xtream_make(&x, j->src, j->user, j->pass)) {
            snprintf(j->err, sizeof(j->err), "Fill in the server, username and password.");
            return NULL;
        }
        if (!xtream_fetch(&x, 1, &text, &len, j->err, sizeof(j->err))) return NULL;
        j->save_kind = SRC_XTREAM;
        j->save_src = str_dup(x.base);
        free(j->user); free(j->pass);
        j->user = str_dup(x.user);
        j->pass = str_dup(x.pass);
    } else if (j->kind == SRC_URL) {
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
        char p[600], fn[64];
        snprintf(fn, sizeof(fn), "pasted_%llu.m3u", (unsigned long long)plat_now_ms());
        settings_path(p, sizeof(p), fn);
        write_whole_file(p, text, len);
        j->save_kind = SRC_FILE;
        j->save_src = str_dup(p);
    }

    char pd[200];
    snprintf(pd, sizeof(pd), "%zu bytes from %s", len,
             j->kind == SRC_URL ? "link" : j->kind == SRC_FILE ? "file" : j->kind == SRC_XTREAM ? "xtream" : "phone text");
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

static void start_load_ex(SrcKind kind, const char *src, const char *user, const char *pass) {
    if (A.loading) {
        toast("Still finishing the last request. Try again in a moment.");
        return;
    }
    if (A.scr == SCR_PLAYING) player_close();
    LoadJob *j = (LoadJob *)calloc(1, sizeof(LoadJob));
    if (!j) return;
    j->kind = kind;
    j->src = str_dup(src);
    j->user = str_dup(user ? user : "");
    j->pass = str_dup(pass ? pass : "");
    A.job = j;
    A.loading = 1;
    A.load_done = 0;
    A.load_cancelled = 0;
    A.load_start = A.now;
    if (kind == SRC_TEXT) snprintf(A.load_desc, sizeof(A.load_desc), "Playlist pasted from your phone");
    else if (kind == SRC_XTREAM) snprintf(A.load_desc, sizeof(A.load_desc), "Logging in to %s as %s", src, user);
    else snprintf(A.load_desc, sizeof(A.load_desc), "%s", src);
    if (A.scr != SCR_LOADING) A.back_scr = A.scr == SCR_PLAYING ? SCR_CHANNELS : A.scr;
    A.scr = SCR_LOADING;
    A.dirty = 1;
    if (thread_start(&A.load_thr, load_thread, j, 2 * 1024 * 1024) != 0) {
        A.loading = 0;
        free(j->src);
        free(j->user);
        free(j->pass);
        free(j);
        A.job = NULL;
        A.scr = A.back_scr;
        message("Something went wrong", "Couldn't start loading. Please try again.");
    }
}

static void start_load(SrcKind kind, const char *src) { start_load_ex(kind, src, "", ""); }

static void start_xtream(const char *server, const char *user, const char *pass) {
    /* copy first: the arguments may be the form fields themselves */
    char sv[512], us[256], pw[256];
    snprintf(sv, sizeof(sv), "%s", server);
    snprintf(us, sizeof(us), "%s", user);
    snprintf(pw, sizeof(pw), "%s", pass);
    memcpy(A.xt_server, sv, sizeof(sv));
    memcpy(A.xt_user, us, sizeof(us));
    memcpy(A.xt_pass, pw, sizeof(pw));
    start_load_ex(SRC_XTREAM, sv, us, pw);
}

/* Text typed or sent from the phone: decide what it is */
static void handle_user_input(const char *raw) {
    size_t ml = strlen(XTREAM_MARK);
    if (!strncmp(raw, XTREAM_MARK, ml)) {
        char *t = str_dup(raw + ml);
        if (!t) return;
        char *f[3] = {0};
        if (split_lines(t, f, 3, '\n') == 3) start_xtream(f[0], f[1], f[2]);
        free(t);
        return;
    }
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
        snprintf(A.src_user, sizeof(A.src_user), "%s", j->save_kind == SRC_XTREAM && j->user ? j->user : "");
        snprintf(A.src_pass, sizeof(A.src_pass), "%s", j->save_kind == SRC_XTREAM && j->pass ? j->pass : "");
        if (j->save_src) {
            save_last_source(j->save_kind, j->save_src, A.src_user, A.src_pass);
            saved_add(j->save_kind, j->save_src, A.src_user, A.src_pass);
        }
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
    free(j->user);
    free(j->pass);
    free(j->save_src);
    free(j);
}

/* ------------------------------------------------------------------ */
/* deleting playlists                                                  */
/* ------------------------------------------------------------------ */
static void unload_current(void) {
    if (A.scr == SCR_PLAYING) player_close();
    if (A.have_pl) m3u_free(&A.pl);
    A.have_pl = 0;
    A.src[0] = A.src_user[0] = A.src_pass[0] = 0;
    A.view_count = 0;
    A.search[0] = 0;
}

static void delete_saved(int i) {
    if (i < 0 || i >= A.saved_count) return;
    SavedPl s = A.saved[i];
    if (s.kind == SRC_FILE && is_our_file(s.src)) plat_remove(s.src);
    if (A.have_pl && (int)A.src_kind == s.kind && !strcmp(A.src, s.src) && !strcmp(A.src_user, s.user)) unload_current();
    if ((int)A.saved_kind == s.kind && !strcmp(A.saved_src, s.src) && !strcmp(A.saved_user, s.user)) clear_last_source();
    memmove(&A.saved[i], &A.saved[i + 1], (size_t)(A.saved_count - i - 1) * sizeof(SavedPl));
    A.saved_count--;
    saved_write();
    if (A.pls_sel >= A.saved_count) A.pls_sel = A.saved_count ? A.saved_count - 1 : 0;
    toast("Playlist deleted");
}

static void remove_pasted_cb(void *ud, const char *name, int is_dir, uint64_t size) {
    (void)ud; (void)size;
    if (is_dir || strncmp(name, "pasted", 6) != 0) return;
    char p[600];
    settings_path(p, sizeof(p), name);
    plat_remove(p);
}

static void delete_all_saved(void) {
    unload_current();
    A.saved_count = 0;
    A.pls_sel = 0;
    saved_write();
    clear_last_source();
    plat_list_dir(plat_data_dir(), remove_pasted_cb, NULL);
    while (A.fav_count) fav_remove(A.fav_count - 1);
    fav_save();
    A.xt_server[0] = A.xt_user[0] = A.xt_pass[0] = 0;
    toast("All playlists, logins and favourites deleted");
}

static void ask_confirm(int action, int arg, const char *title, const char *body) {
    A.confirm = action;
    A.confirm_arg = arg;
    snprintf(A.confirm_title, sizeof(A.confirm_title), "%s", title);
    snprintf(A.confirm_body, sizeof(A.confirm_body), "%s", body);
    A.dirty = 1;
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
static void add_try(const char *u, int relay) {
    if (A.try_count >= 6) return;
    for (int i = 0; i < A.try_count; i++) if (A.try_relay[i] == relay && !strcmp(A.try_url[i], u)) return;
    A.try_relay[A.try_count] = relay;
    snprintf(A.try_url[A.try_count++], sizeof(A.try_url[0]), "%s", u);
}

/* Order of attempts for a channel:
 *  1. through the in-app relay (it follows redirects, uses the user agent the
 *     server accepted, falls back from https to http), .m3u8 version first for
 *     Xtream-style /live/.../ID.ts links, then the link as given;
 *  2. the link handed straight to the PS4 player, as a last resort. */
void build_try_list(const char *url) {
    A.try_count = 0;
    A.try_idx = 0;
    size_t len = strcspn(url, "?#");
    int is_ts = len > 3 && strncasecmp(url + len - 3, ".ts", 3) == 0;
    char m3u8[2048] = "";
    if (is_ts && len + 3 < sizeof(m3u8)) snprintf(m3u8, sizeof(m3u8), "%.*s.m3u8%s", (int)(len - 3), url, url + len);
    const char *v[2];
    int nv = 0;
    if (is_ts && strstr(url, "/live/")) { v[nv++] = m3u8; v[nv++] = url; }
    else { v[nv++] = url; if (m3u8[0]) v[nv++] = m3u8; }
    int relay_ok = proxy_start() > 0;
    if (relay_ok) for (int i = 0; i < nv; i++) add_try(v[i], 1);
    add_try(v[0], 0);
    if (str_starts_with_ci(v[0], "https://")) {
        char alt[2048];
        snprintf(alt, sizeof(alt), "http://%s", v[0] + 8);
        add_try(alt, 0);
    }
}

const char *try_url_at(int i) { return i < A.try_count ? A.try_url[i] : NULL; }
int try_relay_at(int i) { return i < A.try_count ? A.try_relay[i] : -1; }

static void open_try(void) {
    const char *u = A.try_url[A.try_idx];
    A.have_frame = 0;
    A.play_start = A.now;
    A.last_frame_ms = 0;
    A.frame_phase = 0;
    phase_set("open", u);
    proxy_new_session();
    char local[160];
    if (A.try_relay[A.try_idx] && proxy_url(u, local, sizeof(local))) player_open(local);
    else player_open(u);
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
    const char *title = "Playlist link", *init = "http://";
    switch (purpose) {
    case IME_SEARCH: title = "Search channels"; init = A.search; break;
    case IME_XT_SERVER: title = "Server address (e.g. http://example.com:8080)"; init = A.xt_server[0] ? A.xt_server : "http://"; break;
    case IME_XT_USER: title = "Username"; init = A.xt_user; break;
    case IME_XT_PASS: title = "Password"; init = A.xt_pass; break;
    }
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
    if (purpose == IME_XT_SERVER || purpose == IME_XT_USER || purpose == IME_XT_PASS) {
        if (purpose == IME_XT_SERVER) { snprintf(A.xt_server, sizeof(A.xt_server), "%s", strcmp(out, "http://") ? out : ""); }
        if (purpose == IME_XT_USER) snprintf(A.xt_user, sizeof(A.xt_user), "%s", out);
        if (purpose == IME_XT_PASS) snprintf(A.xt_pass, sizeof(A.xt_pass), "%s", out);
        if (out[0] && A.xt_sel < 3) A.xt_sel++;
        return;
    }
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
enum { HA_PHONE, HA_USB, HA_TYPE, HA_CHANNELS, HA_RELOAD, HA_PLAYLISTS, HA_XTREAM };

static int home_items(HomeItem *it) {
    int n = 0;
    if (A.have_pl) it[n++] = (HomeItem){"Back to my channels", NULL, HA_CHANNELS};
    else if (A.saved_kind != SRC_NONE) it[n++] = (HomeItem){"Open my last playlist", NULL, HA_RELOAD};
    it[n++] = (HomeItem){"My playlists", NULL, HA_PLAYLISTS};
    it[n++] = (HomeItem){"Log in with Xtream Codes", "Enter the server, username and password from your provider.", HA_XTREAM};
    it[n++] = (HomeItem){"Send a link from my phone", "Scan a QR code with your phone, paste your link, tap Send.", HA_PHONE};
    it[n++] = (HomeItem){"Open a playlist from USB", "Reads .m3u and .m3u8 files from a USB drive.", HA_USB};
    it[n++] = (HomeItem){"Type a link", "Use the PS4 on-screen keyboard.", HA_TYPE};
    return n;
}

static void draw_home(void) {
    draw_background();
    Font *fbig = font_get(1, 72), *fsub = font_get(0, 32);
    draw_text(C, fbig, 140, 80, C_TEXT, "IPTV Player", 0);
    draw_text(C, fsub, 144, 176, C_TEXT2, "Watch your M3U / M3U8 playlists and Xtream logins on PS4", 0);

    HomeItem it[8];
    int n = home_items(it);
    if (A.home_sel >= n) A.home_sel = n - 1;
    Font *ft = font_get(1, 38), *fd = font_get(0, 27);
    int y = 250, ih = 112, gap = 14;
    for (int i = 0; i < n; i++) {
        int sel = i == A.home_sel;
        gfx_fill_round_rect(C, 140, y, 1100, ih, 24, sel ? C_ACCENT : C_PANEL);
        if (!sel) gfx_stroke_round_rect(C, 140, y, 1100, ih, 24, 2, RGBA(255, 255, 255, 18));
        const char *desc = it[i].desc;
        char tmp[300];
        if (it[i].action == HA_CHANNELS) {
            snprintf(tmp, sizeof(tmp), "%d channels loaded", A.pl.count);
            desc = tmp;
        } else if (it[i].action == HA_RELOAD) {
            char nm[200];
            make_saved_name(A.saved_kind, A.saved_src, A.saved_user, nm, sizeof(nm));
            snprintf(tmp, sizeof(tmp), "%s", nm);
            desc = tmp;
        } else if (it[i].action == HA_PLAYLISTS) {
            if (A.saved_count) snprintf(tmp, sizeof(tmp), "%d saved. Open or delete them.", A.saved_count);
            else snprintf(tmp, sizeof(tmp), "Playlists and logins you open are saved here.");
            desc = tmp;
        }
        draw_text(C, ft, 186, y + 18, RGB(255, 255, 255), it[i].title, 1000);
        draw_text(C, fd, 188, y + 70, sel ? RGB(0xDD, 0xE8, 0xFF) : C_TEXT2, desc, 1000);
        y += ih + gap;
    }

    /* phone address card on the right */
    int px = 1320, py = 250, pw = 460;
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

static const char *kind_label(int k) {
    return k == SRC_XTREAM ? "Xtream login" : k == SRC_FILE ? "File" : "Link";
}

static void draw_playlists(void) {
    draw_background();
    draw_topbar("My playlists", NULL);
    if (A.saved_count == 0) {
        draw_text_wrapped(C, font_get(0, 38), 160, 260, 1600, C_TEXT2,
                          "No saved playlists yet.\n\nEvery playlist link, USB file or Xtream login you open is saved here, "
                          "so you can switch between them or delete them.", 10);
        Hint h[] = {{SYM_O, C_BTN_O, "Back"}};
        draw_hints(h, 1, 1000);
        return;
    }
    Font *fn = font_get(1, 36), *fs = font_get(0, 27), *ftag = font_get(1, 24);
    int rows = 7, rh = 104;
    int top = A.pls_sel - rows / 2;
    if (top > A.saved_count - rows) top = A.saved_count - rows;
    if (top < 0) top = 0;
    for (int i = top; i < A.saved_count && i < top + rows; i++) {
        SavedPl *s = &A.saved[i];
        int y = 160 + (i - top) * (rh + 10);
        int sel = i == A.pls_sel;
        gfx_fill_round_rect(C, 80, y, SCREEN_W - 160, rh, 20, sel ? C_ACCENT : C_PANEL);
        draw_text(C, fn, 120, y + 14, RGB(255, 255, 255), s->name, 1200);
        char sub_t[1200];
        if (s->kind == SRC_XTREAM) snprintf(sub_t, sizeof(sub_t), "%s  \xC2\xB7  %s  \xC2\xB7  user %s", kind_label(s->kind), s->src, s->user);
        else {
            char shown[1024];
            snprintf(shown, sizeof(shown), "%s", s->src);
            shown[strcspn(shown, "?")] = 0; /* don't show passwords in query strings */
            snprintf(sub_t, sizeof(sub_t), "%s  \xC2\xB7  %s", kind_label(s->kind), shown);
        }
        draw_text(C, fs, 122, y + 62, sel ? RGB(0xDD, 0xE8, 0xFF) : C_TEXT2, sub_t, 1400);
        int open_now = A.have_pl && (int)A.src_kind == s->kind && !strcmp(A.src, s->src) && !strcmp(A.src_user, s->user);
        if (open_now) {
            const char *tag = "OPEN NOW";
            int tw = text_width(ftag, tag) + 32;
            gfx_fill_round_rect(C, SCREEN_W - 120 - tw, y + 32, tw, 40, 20, sel ? RGBA(255, 255, 255, 60) : RGBA(0x3D, 0xD6, 0x8C, 50));
            draw_text(C, ftag, SCREEN_W - 120 - tw + 16, y + 39, sel ? RGB(255, 255, 255) : C_GOOD, tag, 0);
        }
    }
    Hint h[] = {{SYM_X, C_BTN_X, "Open"}, {SYM_S, C_BTN_S, "Delete"}, {SYM_T, C_BTN_T, "Delete everything"}, {SYM_O, C_BTN_O, "Back"}};
    draw_hints(h, 4, 1000);
}

static void draw_xtream(void) {
    draw_background();
    draw_topbar("Log in with Xtream Codes", NULL);
    const char *labels[3] = {"Server address", "Username", "Password"};
    const char *vals[3] = {A.xt_server, A.xt_user, A.xt_pass};
    Font *fl = font_get(0, 28), *fv = font_get(0, 38);
    int x = 120, w = 1040, y = 170;
    for (int i = 0; i < 3; i++) {
        int sel = A.xt_sel == i;
        draw_text(C, fl, x + 6, y, sel ? C_TEXT : C_TEXT2, labels[i], 0);
        gfx_fill_round_rect(C, x, y + 44, w, 92, 18, C_PANEL);
        if (sel) gfx_stroke_round_rect(C, x, y + 44, w, 92, 18, 4, C_ACCENT);
        else gfx_stroke_round_rect(C, x, y + 44, w, 92, 18, 2, RGBA(255, 255, 255, 25));
        char shown[600];
        uint32_t col = C_TEXT;
        if (!vals[i][0]) {
            snprintf(shown, sizeof(shown), i == 0 ? "e.g. http://example.com:8080" : "Press " SYM_X " to type");
            col = C_TEXT3;
        } else if (i == 2 && !sel) {
            size_t n = strlen(vals[i]);
            shown[0] = 0;
            for (size_t k = 0; k < n && k < 40; k++) strcat(shown, "\xE2\x80\xA2"); /* bullets */
        } else {
            snprintf(shown, sizeof(shown), "%s", vals[i]);
        }
        draw_text(C, fv, x + 30, y + 66, col, shown, w - 60);
        y += 170;
    }
    int ready = A.xt_server[0] && A.xt_user[0] && A.xt_pass[0];
    int sel = A.xt_sel == 3;
    gfx_fill_round_rect(C, x, y + 10, w, 100, 50, sel ? C_ACCENT : (ready ? C_ACCENT_DIM : C_PANEL));
    draw_text_centered(C, font_get(1, 40), x + w / 2, y + 36, ready || sel ? RGB(255, 255, 255) : C_TEXT3,
                       "Log in and load channels", 0);

    /* phone shortcut */
    int px = 1260, py = 170, pw = 540;
    gfx_fill_round_rect(C, px, py, pw, 720, 26, C_PANEL);
    draw_text(C, font_get(1, 34), px + 40, py + 36, C_TEXT, "Easier on your phone", 0);
    draw_text_wrapped(C, font_get(0, 28), px + 40, py + 96, pw - 80, C_TEXT2,
                      "Scan this, then fill in the Xtream Codes login form at the bottom of the page.", 6);
    if (A.qr_ok) draw_qr(px + (pw - 340) / 2, py + 240, 340);
    if (A.phone_url[0]) draw_text_centered(C, font_get(1, 30), px + pw / 2, py + 610, C_GOOD, A.phone_url, pw - 60);

    Hint h[] = {{SYM_X, C_BTN_X, A.xt_sel < 3 ? "Type" : "Log in"}, {SYM_O, C_BTN_O, "Back"}};
    draw_hints(h, 2, 1000);
}

static void draw_confirm(void) {
    if (!A.confirm) return;
    gfx_fill_rect(C, 0, 0, SCREEN_W, SCREEN_H, RGBA(0, 0, 0, 170));
    int w = 1100;
    Font *ft = font_get(1, 46), *fb = font_get(0, 34);
    int bh = draw_text_wrapped(NULL, fb, 0, 0, w - 120, 0, A.confirm_body, 10);
    int h = 120 + 70 + bh + 130;
    int x = (SCREEN_W - w) / 2, y = (SCREEN_H - h) / 2;
    gfx_fill_round_rect(C, x, y, w, h, 28, C_PANEL);
    gfx_stroke_round_rect(C, x, y, w, h, 28, 2, RGBA(255, 255, 255, 30));
    draw_text(C, ft, x + 60, y + 56, C_TEXT, A.confirm_title, w - 120);
    draw_text_wrapped(C, fb, x + 60, y + 140, w - 120, C_TEXT2, A.confirm_body, 10);
    int by = y + h - 100;
    Font *fbtn = font_get(1, 34);
    gfx_fill_round_rect(C, x + w / 2 - 300, by, 280, 70, 35, RGB(0xD9, 0x45, 0x45));
    draw_text_centered(C, fbtn, x + w / 2 - 160, by + 14, RGB(255, 255, 255), SYM_X "  Delete", 0);
    gfx_fill_round_rect(C, x + w / 2 + 20, by, 280, 70, 35, C_PANEL_HI);
    draw_text_centered(C, fbtn, x + w / 2 + 160, by + 14, C_TEXT, SYM_O "  Cancel", 0);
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
                          "Press " SYM_X " to try again, or R3 for details.", 8);
        A.banner_until = A.now + 1000;
    } else if (waiting) {
        if (!A.have_frame) {
            draw_spinner(SCREEN_W / 2, SCREEN_H / 2 - 60, 50);
            draw_text_centered(C, font_get(1, 40), SCREEN_W / 2, SCREEN_H / 2 + 20, C_TEXT, "Tuning in...", 0);
            draw_text_centered(C, font_get(0, 34), SCREEN_W / 2, SCREEN_H / 2 + 80, C_TEXT2, pl_str(&A.pl, ch->name), 1400);
            if (A.try_idx > 0) {
                char at[96];
                snprintf(at, sizeof(at), "Trying another way to connect (%d of %d)", A.try_idx + 1, A.try_count);
                draw_text_centered(C, font_get(0, 28), SCREEN_W / 2, SCREEN_H / 2 + 136, C_TEXT3, at, 0);
            }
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
        char t[2400];
        snprintf(t, sizeof(t),
                 "Stream (try %d of %d, %s): %s\n\nVideo: %dx%d  pitch %d  crop %d/%d/%d/%d  %s  colour fix %s\nPlayer: %s\n%s",
                 A.try_idx + 1, A.try_count, A.try_count && A.try_relay[A.try_idx] ? "relay" : "direct",
                 A.try_count ? A.try_url[A.try_idx] : pl_str(&A.pl, ch->url), A.frame.width, A.frame.height, A.frame.pitch, A.frame.crop_left,
                 A.frame.crop_right, A.frame.crop_top, A.frame.crop_bottom, A.frame.full_range ? "full" : "limited",
                 A.uv_mode ? "B" : "A", player_debug(), proxy_debug());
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
    HomeItem it[8];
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
        case HA_RELOAD: start_load_ex(A.saved_kind, A.saved_src, A.saved_user, A.saved_pass); break;
        case HA_PLAYLISTS: A.scr = SCR_PLAYLISTS; A.pls_sel = 0; break;
        case HA_XTREAM: A.scr = SCR_XTREAM; A.xt_sel = A.xt_server[0] ? (A.xt_user[0] ? (A.xt_pass[0] ? 3 : 2) : 1) : 0; break;
        }
    }
}

static void handle_playlists(uint32_t p) {
    if (p & BTN_CIRCLE) { A.scr = SCR_HOME; return; }
    if (!A.saved_count) return;
    if (p & BTN_UP) move_list(&A.pls_sel, A.saved_count, -1);
    if (p & BTN_DOWN) move_list(&A.pls_sel, A.saved_count, 1);
    SavedPl *s = &A.saved[A.pls_sel];
    if (p & BTN_CROSS) {
        if (s->kind == SRC_XTREAM) start_xtream(s->src, s->user, s->pass);
        else start_load_ex((SrcKind)s->kind, s->src, "", "");
    }
    if (p & BTN_SQUARE) {
        char body[600];
        snprintf(body, sizeof(body), "\"%s\" will be removed from the PS4%s.", s->name,
                 s->kind == SRC_XTREAM ? ", including its saved username and password" : "");
        ask_confirm(CONF_DEL_ONE, A.pls_sel, "Delete this playlist?", body);
    }
    if (p & BTN_TRIANGLE)
        ask_confirm(CONF_DEL_ALL, 0, "Delete everything?",
                    "All saved playlists, Xtream logins, pasted playlists and favourites will be removed from the PS4. "
                    "This can't be undone.");
}

static void handle_xtream(uint32_t p) {
    if (p & BTN_CIRCLE) { A.scr = SCR_HOME; return; }
    if (p & BTN_UP) move_list(&A.xt_sel, 4, -1);
    if (p & BTN_DOWN) move_list(&A.xt_sel, 4, 1);
    if (p & BTN_CROSS) {
        if (A.xt_sel == 0) open_ime(IME_XT_SERVER);
        else if (A.xt_sel == 1) open_ime(IME_XT_USER);
        else if (A.xt_sel == 2) open_ime(IME_XT_PASS);
        else if (!A.xt_server[0] || !A.xt_user[0] || !A.xt_pass[0])
            toast("Fill in the server, username and password first");
        else start_xtream(A.xt_server, A.xt_user, A.xt_pass);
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
    saved_read();
    fav_load();
    A.now = plat_now_ms();
    A.port = httpd_start();
    proxy_start();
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
    if (!crashed && A.saved_kind != SRC_NONE) start_load_ex(A.saved_kind, A.saved_src, A.saved_user, A.saved_pass);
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
    if (A.confirm) {
        if (p & BTN_CROSS) {
            if (A.confirm == CONF_DEL_ONE) delete_saved(A.confirm_arg);
            else if (A.confirm == CONF_DEL_ALL) delete_all_saved();
            A.confirm = CONF_NONE;
        } else if (p & BTN_CIRCLE) A.confirm = CONF_NONE;
        A.dirty = 1;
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
    case SCR_PLAYLISTS: handle_playlists(p); break;
    case SCR_XTREAM: handle_xtream(p); break;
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
            if (pst == PLAYER_ERROR || pst == PLAYER_ENDED || A.now - A.play_start > 12000) {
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
    case SCR_PLAYLISTS: draw_playlists(); break;
    case SCR_XTREAM: draw_xtream(); break;
    }
    draw_toast();
    draw_confirm();
    draw_message();
    toast_drawn = A.toast[0] && A.now <= A.toast_until;
    banner_drawn = A.scr == SCR_PLAYING && A.now < A.banner_until;
    plat_present();
}
