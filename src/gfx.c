#include "gfx.h"
#include "util.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_STATIC
#include "stb_truetype.h"

/* ------------------------------------------------------------------ */
/* primitives                                                          */
/* ------------------------------------------------------------------ */

static inline uint32_t blend(uint32_t dst, uint32_t src, unsigned a) {
    /* a: 0..255 */
    unsigned ia = 255 - a;
    unsigned rb = (((src & 0xFF00FFu) * a + (dst & 0xFF00FFu) * ia) >> 8) & 0xFF00FFu;
    unsigned g = (((src & 0x00FF00u) * a + (dst & 0x00FF00u) * ia) >> 8) & 0x00FF00u;
    return 0xFF000000u | rb | g;
}

void gfx_clear(Canvas *c, uint32_t color) {
    for (int y = 0; y < c->h; y++) {
        uint32_t *row = c->px + (size_t)y * c->stride;
        for (int x = 0; x < c->w; x++) row[x] = color;
    }
}

static int clip(Canvas *c, int *x, int *y, int *w, int *h) {
    if (*x < 0) { *w += *x; *x = 0; }
    if (*y < 0) { *h += *y; *y = 0; }
    if (*x + *w > c->w) *w = c->w - *x;
    if (*y + *h > c->h) *h = c->h - *y;
    return *w > 0 && *h > 0;
}

void gfx_fill_rect(Canvas *c, int x, int y, int w, int h, uint32_t color) {
    if (!clip(c, &x, &y, &w, &h)) return;
    unsigned a = color >> 24;
    if (a == 0) return;
    for (int j = 0; j < h; j++) {
        uint32_t *row = c->px + (size_t)(y + j) * c->stride + x;
        if (a == 255) {
            for (int i = 0; i < w; i++) row[i] = color;
        } else {
            for (int i = 0; i < w; i++) row[i] = blend(row[i], color, a);
        }
    }
}

static inline void put_aa(Canvas *c, int x, int y, uint32_t color, float cov) {
    if (x < 0 || y < 0 || x >= c->w || y >= c->h || cov <= 0.f) return;
    if (cov > 1.f) cov = 1.f;
    unsigned a = (unsigned)((color >> 24) * cov + 0.5f);
    uint32_t *p = c->px + (size_t)y * c->stride + x;
    *p = blend(*p, color, a);
}

/* coverage of pixel (px,py) against rounded rectangle, for corner pixels only */
static float corner_cov(float px, float py, float cx, float cy, float r) {
    float dx = px - cx, dy = py - cy;
    float d = sqrtf(dx * dx + dy * dy);
    float cov = r - d + 0.5f;
    return cov < 0 ? 0 : (cov > 1 ? 1 : cov);
}

void gfx_fill_round_rect(Canvas *c, int x, int y, int w, int h, int r, uint32_t color) {
    if (r * 2 > w) r = w / 2;
    if (r * 2 > h) r = h / 2;
    if (r <= 0) { gfx_fill_rect(c, x, y, w, h, color); return; }
    gfx_fill_rect(c, x, y + r, w, h - 2 * r, color);
    gfx_fill_rect(c, x + r, y, w - 2 * r, r, color);
    gfx_fill_rect(c, x + r, y + h - r, w - 2 * r, r, color);
    for (int j = 0; j < r; j++) {
        for (int i = 0; i < r; i++) {
            float px = i + 0.5f, py = j + 0.5f;
            float cov = corner_cov(px, py, (float)r, (float)r, (float)r);
            put_aa(c, x + i, y + j, color, cov);
            put_aa(c, x + w - 1 - i, y + j, color, cov);
            put_aa(c, x + i, y + h - 1 - j, color, cov);
            put_aa(c, x + w - 1 - i, y + h - 1 - j, color, cov);
        }
    }
}

void gfx_stroke_round_rect(Canvas *c, int x, int y, int w, int h, int r, int t, uint32_t color) {
    if (r * 2 > w) r = w / 2;
    if (r * 2 > h) r = h / 2;
    gfx_fill_rect(c, x + r, y, w - 2 * r, t, color);
    gfx_fill_rect(c, x + r, y + h - t, w - 2 * r, t, color);
    gfx_fill_rect(c, x, y + r, t, h - 2 * r, color);
    gfx_fill_rect(c, x + w - t, y + r, t, h - 2 * r, color);
    float ro = (float)r, ri = (float)(r - t);
    for (int j = 0; j < r; j++) {
        for (int i = 0; i < r; i++) {
            float px = i + 0.5f, py = j + 0.5f;
            float outer = corner_cov(px, py, ro, ro, ro);
            float inner = ri > 0 ? corner_cov(px, py, ro, ro, ri) : 0;
            float cov = outer - inner;
            put_aa(c, x + i, y + j, color, cov);
            put_aa(c, x + w - 1 - i, y + j, color, cov);
            put_aa(c, x + i, y + h - 1 - j, color, cov);
            put_aa(c, x + w - 1 - i, y + h - 1 - j, color, cov);
        }
    }
}

void gfx_fill_circle(Canvas *c, int cx, int cy, int r, uint32_t color) {
    for (int j = -r - 1; j <= r + 1; j++) {
        for (int i = -r - 1; i <= r + 1; i++) {
            float d = sqrtf((i + 0.5f) * (i + 0.5f) + (j + 0.5f) * (j + 0.5f));
            float cov = r - d + 0.5f;
            put_aa(c, cx + i, cy + j, color, cov);
        }
    }
}

void gfx_vgradient(Canvas *c, int x, int y, int w, int h, uint32_t top, uint32_t bottom) {
    for (int j = 0; j < h; j++) {
        unsigned t = h > 1 ? (unsigned)(j * 255 / (h - 1)) : 0;
        uint32_t col = blend(top, bottom, t);
        gfx_fill_rect(c, x, y + j, w, 1, col);
    }
}

void gfx_blend_mask(Canvas *c, int x, int y, const uint8_t *mask, int mw, int mh, int mstride, uint32_t color) {
    unsigned ca = color >> 24;
    for (int j = 0; j < mh; j++) {
        int yy = y + j;
        if (yy < 0 || yy >= c->h) continue;
        uint32_t *row = c->px + (size_t)yy * c->stride;
        const uint8_t *m = mask + (size_t)j * mstride;
        for (int i = 0; i < mw; i++) {
            int xx = x + i;
            if (xx < 0 || xx >= c->w) continue;
            unsigned a = m[i];
            if (!a) continue;
            a = a * ca / 255;
            row[xx] = blend(row[xx], color, a);
        }
    }
}

/* ------------------------------------------------------------------ */
/* fonts                                                               */
/* ------------------------------------------------------------------ */

typedef struct {
    uint32_t cp;
    int      used;
    int      w, h, xoff, yoff, adv;
    uint8_t *bmp;
} Glyph;

struct Font {
    stbtt_fontinfo *info;
    int    px, bold;
    float  scale;
    int    ascent, descent, linegap;
    Glyph *table;
    int    cap, count;
};

static stbtt_fontinfo g_info[2];
static int g_font_ok[2];
#define MAX_FONTS 24
static Font g_fonts[MAX_FONTS];
static int g_font_count;

int font_system_init(const unsigned char *ttf_regular, const unsigned char *ttf_bold) {
    g_font_ok[0] = stbtt_InitFont(&g_info[0], ttf_regular, stbtt_GetFontOffsetForIndex(ttf_regular, 0));
    g_font_ok[1] = ttf_bold ? stbtt_InitFont(&g_info[1], ttf_bold, stbtt_GetFontOffsetForIndex(ttf_bold, 0)) : 0;
    if (!g_font_ok[1]) { g_info[1] = g_info[0]; g_font_ok[1] = g_font_ok[0]; }
    return g_font_ok[0];
}

Font *font_get(int bold, int px) {
    bold = bold ? 1 : 0;
    for (int i = 0; i < g_font_count; i++)
        if (g_fonts[i].px == px && g_fonts[i].bold == bold) return &g_fonts[i];
    if (g_font_count >= MAX_FONTS) return &g_fonts[0];
    Font *f = &g_fonts[g_font_count++];
    memset(f, 0, sizeof(*f));
    f->info = &g_info[bold];
    f->px = px;
    f->bold = bold;
    f->scale = stbtt_ScaleForPixelHeight(f->info, (float)px);
    int a, d, l;
    stbtt_GetFontVMetrics(f->info, &a, &d, &l);
    f->ascent = (int)ceilf(a * f->scale);
    f->descent = (int)floorf(d * f->scale);
    f->linegap = (int)(l * f->scale);
    f->cap = 512;
    f->table = (Glyph *)calloc((size_t)f->cap, sizeof(Glyph));
    return f;
}

int font_line_height(Font *f) { return f->ascent - f->descent + f->linegap; }
int font_ascent(Font *f) { return f->ascent; }

static Glyph *glyph_get(Font *f, uint32_t cp);

static void font_grow(Font *f) {
    Glyph *old = f->table;
    int ocap = f->cap;
    f->cap *= 2;
    f->table = (Glyph *)calloc((size_t)f->cap, sizeof(Glyph));
    f->count = 0;
    for (int i = 0; i < ocap; i++) {
        if (!old[i].used) continue;
        uint32_t h = (old[i].cp * 2654435761u) & (uint32_t)(f->cap - 1);
        while (f->table[h].used) h = (h + 1) & (uint32_t)(f->cap - 1);
        f->table[h] = old[i];
        f->count++;
    }
    free(old);
}

static Glyph *glyph_get(Font *f, uint32_t cp) {
    if (!f->table) return NULL;
    uint32_t h = (cp * 2654435761u) & (uint32_t)(f->cap - 1);
    while (f->table[h].used) {
        if (f->table[h].cp == cp) return &f->table[h];
        h = (h + 1) & (uint32_t)(f->cap - 1);
    }
    if ((f->count + 1) * 2 > f->cap) {
        font_grow(f);
        return glyph_get(f, cp);
    }
    Glyph *g = &f->table[h];
    g->used = 1;
    g->cp = cp;
    f->count++;
    int gi = stbtt_FindGlyphIndex(f->info, (int)cp);
    if (gi == 0 && cp != ' ') gi = stbtt_FindGlyphIndex(f->info, '?');
    int adv, lsb;
    stbtt_GetGlyphHMetrics(f->info, gi, &adv, &lsb);
    g->adv = (int)(adv * f->scale + 0.5f);
    g->bmp = stbtt_GetGlyphBitmap(f->info, 0, f->scale, gi, &g->w, &g->h, &g->xoff, &g->yoff);
    return g;
}

int text_width(Font *f, const char *s) {
    int w = 0;
    uint32_t cp;
    while ((cp = utf8_next(&s)) != 0) {
        Glyph *g = glyph_get(f, cp);
        if (g) w += g->adv;
    }
    return w;
}

static int draw_run(Canvas *c, Font *f, int x, int y, uint32_t color, const char *s, const char *end) {
    int pen = x;
    int base = y + f->ascent;
    uint32_t cp;
    while ((!end || s < end) && (cp = utf8_next(&s)) != 0) {
        Glyph *g = glyph_get(f, cp);
        if (!g) continue;
        if (g->bmp) gfx_blend_mask(c, pen + g->xoff, base + g->yoff, g->bmp, g->w, g->h, g->w, color);
        pen += g->adv;
    }
    return pen - x;
}

int draw_text(Canvas *c, Font *f, int x, int y, uint32_t color, const char *s, int maxw) {
    if (!s) return 0;
    if (maxw <= 0 || text_width(f, s) <= maxw) return draw_run(c, f, x, y, color, s, NULL);
    const char *ell = "\xE2\x80\xA6"; /* ... */
    int ew = text_width(f, ell);
    int w = 0;
    const char *p = s, *cut = s;
    uint32_t cp;
    while ((cp = utf8_next(&p)) != 0) {
        Glyph *g = glyph_get(f, cp);
        int a = g ? g->adv : 0;
        if (w + a + ew > maxw) break;
        w += a;
        cut = p;
    }
    int drawn = draw_run(c, f, x, y, color, s, cut);
    drawn += draw_run(c, f, x + drawn, y, color, ell, NULL);
    return drawn;
}

void draw_text_centered(Canvas *c, Font *f, int cx, int y, uint32_t color, const char *s, int maxw) {
    int w = text_width(f, s);
    if (maxw > 0 && w > maxw) w = maxw;
    draw_text(c, f, cx - w / 2, y, color, s, maxw);
}

int draw_text_wrapped(Canvas *c, Font *f, int x, int y, int w, uint32_t color, const char *s, int line_gap) {
    int lh = font_line_height(f) + line_gap;
    int yy = y;
    const char *line_start = s;
    while (*line_start) {
        if (*line_start == '\n') { yy += lh; line_start++; continue; }
        /* find how much fits */
        const char *p = line_start, *last_break = NULL, *fit_end = line_start;
        int width = 0;
        uint32_t cp;
        while (1) {
            const char *before = p;
            cp = utf8_next(&p);
            if (cp == 0 || cp == '\n') { fit_end = before; last_break = NULL; break; }
            Glyph *g = glyph_get(f, cp);
            int a = g ? g->adv : 0;
            if (width + a > w) { fit_end = before; break; }
            width += a;
            if (cp == ' ' || cp == '/' || cp == '-' || cp == '&' || cp == '?') last_break = p;
            fit_end = p;
        }
        const char *end = fit_end;
        if (*fit_end && *fit_end != '\n' && last_break && last_break > line_start) end = last_break;
        if (end == line_start) { /* single glyph wider than box */
            const char *q = line_start; utf8_next(&q); end = q;
        }
        if (c) draw_run(c, f, x, yy, color, line_start, end);
        yy += lh;
        line_start = end;
        if (*line_start == '\n') line_start++;
        while (*line_start == ' ') line_start++;
    }
    return yy - y;
}
