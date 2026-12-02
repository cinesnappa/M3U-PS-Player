#include "m3u.h"
#include "util.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static int arena_add(Playlist *pl, const char *s, size_t n, uint32_t *off) {
    if (pl->arena_len + n + 1 > pl->arena_cap) {
        size_t ncap = pl->arena_cap ? pl->arena_cap : 65536;
        while (ncap < pl->arena_len + n + 1) ncap *= 2;
        char *a = (char *)realloc(pl->arena, ncap);
        if (!a) return 0;
        pl->arena = a;
        pl->arena_cap = ncap;
    }
    *off = (uint32_t)pl->arena_len;
    memcpy(pl->arena + pl->arena_len, s, n);
    pl->arena[pl->arena_len + n] = 0;
    pl->arena_len += n + 1;
    return 1;
}

/* --- group lookup (open addressing hash on group name) --- */
typedef struct {
    int     *slots;   /* group index + 1, 0 = empty */
    int      cap;
} GroupMap;

static uint32_t hash_str(const char *s, size_t n) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++) { h ^= (unsigned char)s[i]; h *= 16777619u; }
    return h;
}

static int group_find_or_add(Playlist *pl, GroupMap *gm, const char *name, size_t n) {
    if (n == 0) { name = "Other"; n = 5; }
    if (pl->group_count * 2 >= gm->cap) {
        int ncap = gm->cap ? gm->cap * 2 : 256;
        int *ns = (int *)calloc((size_t)ncap, sizeof(int));
        if (!ns) return -1;
        for (int g = 0; g < pl->group_count; g++) {
            const char *gn = pl_str(pl, pl->groups[g].name);
            uint32_t h = hash_str(gn, strlen(gn)) & (uint32_t)(ncap - 1);
            while (ns[h]) h = (h + 1) & (uint32_t)(ncap - 1);
            ns[h] = g + 1;
        }
        free(gm->slots);
        gm->slots = ns;
        gm->cap = ncap;
    }
    uint32_t h = hash_str(name, n) & (uint32_t)(gm->cap - 1);
    while (gm->slots[h]) {
        int g = gm->slots[h] - 1;
        const char *gn = pl_str(pl, pl->groups[g].name);
        if (strlen(gn) == n && memcmp(gn, name, n) == 0) return g;
        h = (h + 1) & (uint32_t)(gm->cap - 1);
    }
    if (pl->group_count >= 65535) return 0;
    if (pl->group_count >= pl->group_cap) {
        int ncap = pl->group_cap ? pl->group_cap * 2 : 64;
        Group *ng = (Group *)realloc(pl->groups, (size_t)ncap * sizeof(Group));
        if (!ng) return -1;
        pl->groups = ng;
        pl->group_cap = ncap;
    }
    uint32_t off;
    if (!arena_add(pl, name, n, &off)) return -1;
    int g = pl->group_count++;
    pl->groups[g].name = off;
    pl->groups[g].count = 0;
    gm->slots[h] = g + 1;
    return g;
}

/* Find attr="value" inside an #EXTINF line. Returns pointer/length of value. */
static int find_attr(const char *line, size_t len, const char *key, const char **val, size_t *vlen) {
    size_t klen = strlen(key);
    for (size_t i = 0; i + klen + 2 <= len; i++) {
        if ((i == 0 || line[i - 1] == ' ' || line[i - 1] == ',' || line[i - 1] == ':') &&
            strncasecmp(line + i, key, klen) == 0 && line[i + klen] == '=') {
            size_t p = i + klen + 1;
            char q = 0;
            if (p < len && (line[p] == '"' || line[p] == '\'')) q = line[p++];
            size_t start = p;
            while (p < len && (q ? line[p] != q : (line[p] != ' ' && line[p] != ','))) p++;
            *val = line + start;
            *vlen = p - start;
            return 1;
        }
    }
    return 0;
}

/* Title of an #EXTINF line: text after the first comma that is not inside quotes. */
static void extinf_title(const char *line, size_t len, const char **t, size_t *tlen) {
    char q = 0;
    for (size_t i = 0; i < len; i++) {
        char c = line[i];
        if (q) { if (c == q) q = 0; continue; }
        if (c == '"') { q = c; continue; }
        if (c == ',') {
            size_t a = i + 1;
            while (a < len && isspace((unsigned char)line[a])) a++;
            size_t b = len;
            while (b > a && isspace((unsigned char)line[b - 1])) b--;
            *t = line + a;
            *tlen = b - a;
            return;
        }
    }
    *t = NULL;
    *tlen = 0;
}

int m3u_looks_like_hls(const char *text, size_t len) {
    /* Only scan the first 64KB; HLS tags appear near the top */
    size_t n = len < 65536 ? len : 65536;
    char *tmp = str_ndup(text, n);
    if (!tmp) return 0;
    int hls = strstr(tmp, "#EXT-X-TARGETDURATION") || strstr(tmp, "#EXT-X-STREAM-INF") ||
              strstr(tmp, "#EXT-X-MEDIA-SEQUENCE") || strstr(tmp, "#EXT-X-PLAYLIST-TYPE");
    free(tmp);
    return hls;
}

static void resolve_url(Buf *out, const char *base, const char *u, size_t ulen) {
    out->len = 0;
    if (out->data) out->data[0] = 0;
    int absolute = (memchr(u, ':', ulen < 12 ? ulen : 12) != NULL) || (ulen > 0 && u[0] == '/');
    if (absolute || !base || !*base) {
        buf_append(out, u, ulen);
        return;
    }
    /* directory part of base (strip query string first) */
    size_t blen = strcspn(base, "?#");
    size_t cut = 0;
    for (size_t i = 0; i < blen; i++) if (base[i] == '/') cut = i + 1;
    buf_append(out, base, cut);
    buf_append(out, u, ulen);
}

static const char *basename_of(const char *url, size_t ulen, size_t *n) {
    size_t len = 0;
    while (len < ulen && url[len] != '?' && url[len] != '#') len++;
    size_t start = 0;
    for (size_t i = 0; i < len; i++) if (url[i] == '/') start = i + 1;
    if (start >= len) { *n = len; return url; }
    *n = len - start;
    return url + start;
}

int m3u_parse(Playlist *pl, const char *text, size_t len, const char *base) {
    memset(pl, 0, sizeof(*pl));
    GroupMap gm = {0};
    Buf urlbuf = {0};
    int rc = M3U_OK;

    if (len >= 3 && (unsigned char)text[0] == 0xEF && (unsigned char)text[1] == 0xBB && (unsigned char)text[2] == 0xBF) {
        text += 3;
        len -= 3;
    }
    if (m3u_looks_like_hls(text, len)) return M3U_IS_STREAM;

    const char *pend_name = NULL, *pend_group = NULL, *pend_logo = NULL, *extgrp = NULL;
    size_t pend_name_len = 0, pend_group_len = 0, pend_logo_len = 0, extgrp_len = 0;

    size_t pos = 0;
    while (pos < len) {
        size_t e = pos;
        while (e < len && text[e] != '\n' && text[e] != '\r') e++;
        const char *line = text + pos;
        size_t ll = e - pos;
        pos = e;
        while (pos < len && (text[pos] == '\n' || text[pos] == '\r')) pos++;

        while (ll && isspace((unsigned char)*line)) { line++; ll--; }
        while (ll && isspace((unsigned char)line[ll - 1])) ll--;
        if (!ll) continue;

        if (line[0] == '#') {
            if (ll > 8 && strncasecmp(line, "#EXTINF:", 8) == 0) {
                const char *v; size_t vl;
                extinf_title(line + 8, ll - 8, &pend_name, &pend_name_len);
                if (!pend_name_len && find_attr(line, ll, "tvg-name", &v, &vl)) { pend_name = v; pend_name_len = vl; }
                pend_group = NULL; pend_group_len = 0;
                if (find_attr(line, ll, "group-title", &v, &vl)) { pend_group = v; pend_group_len = vl; }
                pend_logo = NULL; pend_logo_len = 0;
                if (find_attr(line, ll, "tvg-logo", &v, &vl)) { pend_logo = v; pend_logo_len = vl; }
            } else if (ll > 8 && strncasecmp(line, "#EXTGRP:", 8) == 0) {
                extgrp = line + 8; extgrp_len = ll - 8;
            } else if (ll > 10 && strncasecmp(line, "#PLAYLIST:", 10) == 0) {
                size_t n = ll - 10 < sizeof(pl->title) - 1 ? ll - 10 : sizeof(pl->title) - 1;
                memcpy(pl->title, line + 10, n);
                pl->title[n] = 0;
            }
            continue;
        }

        /* A stream entry */
        if (pl->count >= pl->ch_cap) {
            int ncap = pl->ch_cap ? pl->ch_cap * 2 : 1024;
            Channel *nc = (Channel *)realloc(pl->ch, (size_t)ncap * sizeof(Channel));
            if (!nc) { rc = M3U_NOMEM; break; }
            pl->ch = nc;
            pl->ch_cap = ncap;
        }
        Channel *c = &pl->ch[pl->count];
        memset(c, 0, sizeof(*c));

        resolve_url(&urlbuf, base, line, ll);
        if (!urlbuf.data || !arena_add(pl, urlbuf.data, urlbuf.len, &c->url)) { rc = M3U_NOMEM; break; }

        const char *nm = pend_name; size_t nml = pend_name_len;
        if (!nm || !nml) nm = basename_of(line, ll, &nml);
        if (!arena_add(pl, nm, nml, &c->name)) { rc = M3U_NOMEM; break; }
        if (!arena_add(pl, pend_logo ? pend_logo : "", pend_logo ? pend_logo_len : 0, &c->logo)) { rc = M3U_NOMEM; break; }

        const char *g = pend_group; size_t gl = pend_group_len;
        if ((!g || !gl) && extgrp) { g = extgrp; gl = extgrp_len; }
        int gi = group_find_or_add(pl, &gm, g ? g : "", g ? gl : 0);
        if (gi < 0) { rc = M3U_NOMEM; break; }
        c->group = (uint16_t)gi;
        pl->groups[gi].count++;
        pl->count++;

        pend_name = pend_group = pend_logo = NULL;
        pend_name_len = pend_group_len = pend_logo_len = 0;
    }

    free(gm.slots);
    buf_free(&urlbuf);
    if (rc != M3U_OK) { m3u_free(pl); return rc; }
    if (pl->count == 0) { m3u_free(pl); return M3U_EMPTY; }
    return M3U_OK;
}

int m3u_single(Playlist *pl, const char *url, const char *name) {
    memset(pl, 0, sizeof(*pl));
    GroupMap gm = {0};
    pl->ch = (Channel *)calloc(1, sizeof(Channel));
    if (!pl->ch) return M3U_NOMEM;
    pl->ch_cap = 1;
    Channel *c = &pl->ch[0];
    size_t nl;
    const char *nm = name && *name ? name : basename_of(url, strlen(url), &nl);
    if (name && *name) nl = strlen(name);
    if (!arena_add(pl, url, strlen(url), &c->url) || !arena_add(pl, nm, nl, &c->name) ||
        !arena_add(pl, "", 0, &c->logo)) {
        m3u_free(pl);
        free(gm.slots);
        return M3U_NOMEM;
    }
    int gi = group_find_or_add(pl, &gm, "Stream", 6);
    free(gm.slots);
    if (gi < 0) { m3u_free(pl); return M3U_NOMEM; }
    c->group = (uint16_t)gi;
    pl->groups[gi].count = 1;
    pl->count = 1;
    return M3U_OK;
}

void m3u_free(Playlist *pl) {
    free(pl->arena);
    free(pl->ch);
    free(pl->groups);
    memset(pl, 0, sizeof(*pl));
}
