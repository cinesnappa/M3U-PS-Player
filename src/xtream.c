#include "xtream.h"
#include "util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* copy query parameter `key` from url into out (url-decoded) */
static int query_param(const char *url, const char *key, char *out, size_t n) {
    const char *q = strchr(url, '?');
    if (!q) return 0;
    size_t kl = strlen(key);
    const char *p = q + 1;
    while (*p) {
        const char *e = p + strcspn(p, "&#");
        if ((size_t)(e - p) > kl && strncasecmp(p, key, kl) == 0 && p[kl] == '=') {
            size_t vl = (size_t)(e - p - kl - 1);
            if (vl >= n) vl = n - 1;
            memcpy(out, p + kl + 1, vl);
            out[vl] = 0;
            url_decode_inplace(out);
            return out[0] != 0;
        }
        if (!*e || *e == '#') break;
        p = e + 1;
    }
    return 0;
}

int xtream_from_url(const char *url, XtreamLogin *x) {
    memset(x, 0, sizeof(*x));
    if (!str_starts_with_ci(url, "http://") && !str_starts_with_ci(url, "https://")) return 0;
    const char *path = strchr(url + (url[4] == 's' || url[4] == 'S' ? 8 : 7), '/');
    if (!path) return 0;
    const char *qs = strchr(path, '?');
    size_t plen = qs ? (size_t)(qs - path) : strlen(path);
    int is_get = plen >= 8 && !strncasecmp(path + plen - 8, "/get.php", 8);
    int is_api = plen >= 15 && !strncasecmp(path + plen - 15, "/player_api.php", 15);
    if (!is_get && !is_api) return 0;
    if (!query_param(url, "username", x->user, sizeof(x->user))) return 0;
    if (!query_param(url, "password", x->pass, sizeof(x->pass))) return 0;
    size_t blen = (size_t)(path - url) + plen - (is_get ? 7 : 14); /* keep the trailing '/' */
    if (blen >= sizeof(x->base)) return 0;
    memcpy(x->base, url, blen);
    x->base[blen] = 0;
    return 1;
}

int xtream_make(XtreamLogin *x, const char *server, const char *user, const char *pass) {
    char s[600];
    snprintf(s, sizeof(s), "%s", server ? server : "");
    str_trim_inplace(s);
    memset(x, 0, sizeof(*x));
    if (!s[0]) return 0;
    char full[700];
    if (!str_starts_with_ci(s, "http://") && !str_starts_with_ci(s, "https://")) snprintf(full, sizeof(full), "http://%s", s);
    else snprintf(full, sizeof(full), "%s", s);
    XtreamLogin from_link;
    int had_link = xtream_from_url(full, &from_link);
    if (had_link) *x = from_link;
    else {
        /* drop any query and a trailing get.php / player_api.php, keep the rest of the path */
        full[strcspn(full, "?#")] = 0;
        size_t n = strlen(full);
        if (n >= 7 && !strcasecmp(full + n - 7, "get.php")) full[n - 7] = 0;
        else if (n >= 14 && !strcasecmp(full + n - 14, "player_api.php")) full[n - 14] = 0;
        n = strlen(full);
        if (n == 0 || full[n - 1] != '/') { if (n + 1 < sizeof(full)) { full[n] = '/'; full[n + 1] = 0; } }
        snprintf(x->base, sizeof(x->base), "%s", full);
    }
    if (user && *user) snprintf(x->user, sizeof(x->user), "%s", user);
    if (pass && *pass) snprintf(x->pass, sizeof(x->pass), "%s", pass);
    str_trim_inplace(x->user);
    str_trim_inplace(x->pass);
    return x->base[0] && x->user[0] && x->pass[0];
}

int xtream_check_auth(const char *json, size_t len, char *err, size_t errlen) {
    char *t = str_ndup(json, len < 65536 ? len : 65536);
    if (!t) return 1;
    /* remove spaces so "auth": 0 and "auth":0 look the same */
    char *w = t;
    for (char *r = t; *r; r++) if (*r != ' ' && *r != '\n' && *r != '\r' && *r != '\t') *w++ = *r;
    *w = 0;
    int ok = 1;
    if (strstr(t, "\"auth\":0") || strstr(t, "\"auth\":\"0\"")) {
        snprintf(err, errlen, "The server says the username or password is wrong.");
        ok = 0;
    } else if (str_find_ci(t, "\"status\":\"Expired\"")) {
        snprintf(err, errlen, "The server says this account has expired.");
        ok = 0;
    } else if (str_find_ci(t, "\"status\":\"Banned\"") || str_find_ci(t, "\"status\":\"Disabled\"")) {
        snprintf(err, errlen, "The server says this account is disabled.");
        ok = 0;
    } else if (!strstr(t, "user_info") && !strstr(t, "server_info")) {
        snprintf(err, errlen, "That server didn't answer like an Xtream Codes server. Check the server address.");
        ok = 0;
    }
    free(t);
    return ok;
}

void xtream_api_url(const XtreamLogin *x, const char *action, char *out, size_t n) {
    snprintf(out, n, "%splayer_api.php?username=%s&password=%s%s%s", x->base, x->user, x->pass,
             action ? "&action=" : "", action ? action : "");
}

/* ------------------------------------------------------------------ */
/* minimal JSON reader for arrays of flat objects                      */
/* ------------------------------------------------------------------ */
typedef struct { const char *p, *end; } JS;

static void skip_ws(JS *j) {
    while (j->p < j->end && (*j->p == ' ' || *j->p == '\n' || *j->p == '\r' || *j->p == '\t')) j->p++;
}

static void put_utf8(Buf *b, unsigned c) {
    char t[4];
    size_t n;
    if (c < 0x80) { t[0] = (char)c; n = 1; }
    else if (c < 0x800) { t[0] = (char)(0xC0 | (c >> 6)); t[1] = (char)(0x80 | (c & 0x3F)); n = 2; }
    else if (c < 0x10000) { t[0] = (char)(0xE0 | (c >> 12)); t[1] = (char)(0x80 | ((c >> 6) & 0x3F)); t[2] = (char)(0x80 | (c & 0x3F)); n = 3; }
    else { t[0] = (char)(0xF0 | (c >> 18)); t[1] = (char)(0x80 | ((c >> 12) & 0x3F)); t[2] = (char)(0x80 | ((c >> 6) & 0x3F)); t[3] = (char)(0x80 | (c & 0x3F)); n = 4; }
    buf_append(b, t, n);
}

static unsigned hex4(const char *s) {
    unsigned v = 0;
    for (int i = 0; i < 4; i++) {
        char c = s[i];
        v <<= 4;
        if (c >= '0' && c <= '9') v |= (unsigned)(c - '0');
        else if (c >= 'a' && c <= 'f') v |= (unsigned)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') v |= (unsigned)(c - 'A' + 10);
    }
    return v;
}

/* read a JSON string at j->p (which points at the opening quote) into b */
static int read_string(JS *j, Buf *b) {
    b->len = 0;
    if (b->data) b->data[0] = 0;
    j->p++;
    while (j->p < j->end && *j->p != '"') {
        char c = *j->p++;
        if (c != '\\') { buf_append(b, &c, 1); continue; }
        if (j->p >= j->end) break;
        char e = *j->p++;
        switch (e) {
        case 'n': buf_append(b, " ", 1); break;
        case 't': buf_append(b, " ", 1); break;
        case 'r': case 'b': case 'f': break;
        case 'u':
            if (j->end - j->p >= 4) {
                unsigned u = hex4(j->p);
                j->p += 4;
                if (u >= 0xD800 && u <= 0xDBFF && j->end - j->p >= 6 && j->p[0] == '\\' && j->p[1] == 'u') {
                    unsigned lo = hex4(j->p + 2);
                    if (lo >= 0xDC00 && lo <= 0xDFFF) { u = 0x10000 + ((u - 0xD800) << 10) + (lo - 0xDC00); j->p += 6; }
                }
                put_utf8(b, u);
            }
            break;
        default: buf_append(b, &e, 1); break; /* \" \\ \/ */
        }
    }
    if (j->p < j->end) j->p++; /* closing quote */
    if (!b->data) buf_append(b, "", 0);
    return 1;
}

/* skip any JSON value */
static void skip_value(JS *j) {
    skip_ws(j);
    if (j->p >= j->end) return;
    if (*j->p == '"') {
        j->p++;
        while (j->p < j->end && *j->p != '"') { if (*j->p == '\\') j->p++; j->p++; }
        if (j->p < j->end) j->p++;
        return;
    }
    if (*j->p == '{' || *j->p == '[') {
        int depth = 0;
        while (j->p < j->end) {
            char c = *j->p;
            if (c == '"') { skip_value(j); continue; }
            if (c == '{' || c == '[') depth++;
            if (c == '}' || c == ']') { depth--; if (depth == 0) { j->p++; return; } }
            j->p++;
        }
        return;
    }
    while (j->p < j->end && *j->p != ',' && *j->p != '}' && *j->p != ']') j->p++;
}

/* read a scalar value (string or bare token) into b; nested values are skipped */
static void read_scalar(JS *j, Buf *b) {
    skip_ws(j);
    b->len = 0;
    if (b->data) b->data[0] = 0;
    if (j->p < j->end && *j->p == '"') { read_string(j, b); return; }
    if (j->p < j->end && (*j->p == '{' || *j->p == '[')) { skip_value(j); return; }
    const char *s = j->p;
    while (j->p < j->end && *j->p != ',' && *j->p != '}' && *j->p != ']' && *j->p != ' ' && *j->p != '\n') j->p++;
    if (j->p - s == 4 && !strncmp(s, "null", 4)) return;
    buf_append(b, s, (size_t)(j->p - s));
}

typedef void (*ObjCb)(void *ud, const char *key, const char *val);
typedef void (*ObjEnd)(void *ud);

/* walk a top-level array of objects; calls cb for each key/value, end after each object */
static void walk_array(const char *json, size_t len, ObjCb cb, ObjEnd end, void *ud) {
    JS j = {json, json + len};
    Buf key = {0}, val = {0};
    skip_ws(&j);
    if (j.p >= j.end || *j.p != '[') { buf_free(&key); buf_free(&val); return; }
    j.p++;
    for (;;) {
        skip_ws(&j);
        if (j.p >= j.end || *j.p == ']') break;
        if (*j.p == ',') { j.p++; continue; }
        if (*j.p != '{') { skip_value(&j); continue; }
        j.p++;
        for (;;) {
            skip_ws(&j);
            if (j.p >= j.end) break;
            if (*j.p == '}') { j.p++; break; }
            if (*j.p == ',') { j.p++; continue; }
            if (*j.p != '"') { skip_value(&j); continue; }
            read_string(&j, &key);
            skip_ws(&j);
            if (j.p < j.end && *j.p == ':') j.p++;
            read_scalar(&j, &val);
            cb(ud, key.data ? key.data : "", val.data ? val.data : "");
        }
        end(ud);
    }
    buf_free(&key);
    buf_free(&val);
}

/* ---- categories ---- */
typedef struct { char *id, *name; } Cat;
typedef struct { Cat *v; int n, cap; char *cur_id, *cur_name; } CatList;

static void cat_kv(void *ud, const char *k, const char *v) {
    CatList *c = (CatList *)ud;
    if (!strcmp(k, "category_id")) { free(c->cur_id); c->cur_id = str_dup(v); }
    else if (!strcmp(k, "category_name")) { free(c->cur_name); c->cur_name = str_dup(v); }
}
static void cat_end(void *ud) {
    CatList *c = (CatList *)ud;
    if (c->cur_id && c->cur_name) {
        if (c->n >= c->cap) {
            int nc = c->cap ? c->cap * 2 : 64;
            Cat *nv = (Cat *)realloc(c->v, (size_t)nc * sizeof(Cat));
            if (nv) { c->v = nv; c->cap = nc; }
        }
        if (c->n < c->cap) {
            c->v[c->n].id = c->cur_id;
            c->v[c->n].name = c->cur_name;
            c->n++;
            c->cur_id = c->cur_name = NULL;
            return;
        }
    }
    free(c->cur_id); free(c->cur_name);
    c->cur_id = c->cur_name = NULL;
}

/* ---- streams ---- */
typedef struct {
    const XtreamLogin *x;
    CatList *cats;
    Buf *out;
    char name[512], id[64], cat[64], icon[1024];
    int count;
} StreamCtx;

static void str_cp(char *dst, size_t n, const char *s) { snprintf(dst, n, "%s", s); }

static void st_kv(void *ud, const char *k, const char *v) {
    StreamCtx *s = (StreamCtx *)ud;
    if (!strcmp(k, "name")) str_cp(s->name, sizeof(s->name), v);
    else if (!strcmp(k, "stream_id")) str_cp(s->id, sizeof(s->id), v);
    else if (!strcmp(k, "category_id")) str_cp(s->cat, sizeof(s->cat), v);
    else if (!strcmp(k, "stream_icon")) str_cp(s->icon, sizeof(s->icon), v);
}

static void clean_attr(char *s) { for (; *s; s++) if (*s == '"' || *s == '\n' || *s == '\r') *s = '\''; }
static void clean_line(char *s) { for (; *s; s++) if (*s == '\n' || *s == '\r') *s = ' '; }

static void st_end(void *ud) {
    StreamCtx *s = (StreamCtx *)ud;
    if (s->id[0]) {
        const char *group = "Other";
        for (int i = 0; i < s->cats->n; i++)
            if (!strcmp(s->cats->v[i].id, s->cat)) { group = s->cats->v[i].name; break; }
        char g[512];
        str_cp(g, sizeof(g), group);
        clean_attr(g);
        clean_attr(s->icon);
        clean_line(s->name);
        char line[3072];
        snprintf(line, sizeof(line), "#EXTINF:-1 tvg-logo=\"%s\" group-title=\"%s\",%s\n%slive/%s/%s/%s.ts\n",
                 s->icon, g, s->name[0] ? s->name : s->id, s->x->base, s->x->user, s->x->pass, s->id);
        buf_append_str(s->out, line);
        s->count++;
    }
    s->name[0] = s->id[0] = s->cat[0] = s->icon[0] = 0;
}

char *xtream_to_m3u(const XtreamLogin *x, const char *cats, size_t cats_len,
                    const char *streams, size_t streams_len, size_t *out_len, int *count) {
    CatList cl = {0};
    if (cats) walk_array(cats, cats_len, cat_kv, cat_end, &cl);
    Buf out = {0};
    buf_append_str(&out, "#EXTM3U\n");
    StreamCtx sc;
    memset(&sc, 0, sizeof(sc));
    sc.x = x;
    sc.cats = &cl;
    sc.out = &out;
    walk_array(streams, streams_len, st_kv, st_end, &sc);
    for (int i = 0; i < cl.n; i++) { free(cl.v[i].id); free(cl.v[i].name); }
    free(cl.v);
    free(cl.cur_id); free(cl.cur_name);
    *count = sc.count;
    *out_len = out.len;
    return out.data;
}
