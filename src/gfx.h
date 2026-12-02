#ifndef GFX_H
#define GFX_H

#include <stdint.h>

/* Canvas pixels are 0xAARRGGBB (matches the PS4 A8R8G8B8 scan-out format). */
typedef struct {
    uint32_t *px;
    int w, h, stride; /* stride in pixels */
} Canvas;

#define RGB(r, g, b)      (0xFF000000u | ((uint32_t)(r) << 16) | ((uint32_t)(g) << 8) | (uint32_t)(b))
#define RGBA(r, g, b, a)  (((uint32_t)(a) << 24) | ((uint32_t)(r) << 16) | ((uint32_t)(g) << 8) | (uint32_t)(b))

void gfx_clear(Canvas *c, uint32_t color);
void gfx_fill_rect(Canvas *c, int x, int y, int w, int h, uint32_t color);           /* honours alpha */
void gfx_fill_round_rect(Canvas *c, int x, int y, int w, int h, int r, uint32_t color);
void gfx_stroke_round_rect(Canvas *c, int x, int y, int w, int h, int r, int t, uint32_t color);
void gfx_fill_circle(Canvas *c, int cx, int cy, int r, uint32_t color);
void gfx_vgradient(Canvas *c, int x, int y, int w, int h, uint32_t top, uint32_t bottom);
void gfx_blend_mask(Canvas *c, int x, int y, const uint8_t *mask, int mw, int mh, int mstride, uint32_t color);

/* ---- text ---- */
typedef struct Font Font;

int   font_system_init(const unsigned char *ttf_regular, const unsigned char *ttf_bold);
Font *font_get(int bold, int px);   /* cached font object for a pixel size */
int   font_line_height(Font *f);
int   font_ascent(Font *f);
int   text_width(Font *f, const char *utf8);
/* Draw text with its top-left at (x,y). maxw > 0 truncates with an ellipsis. Returns drawn width. */
int   draw_text(Canvas *c, Font *f, int x, int y, uint32_t color, const char *utf8, int maxw);
/* Word-wrapped text inside a box; returns height used. */
int   draw_text_wrapped(Canvas *c, Font *f, int x, int y, int w, uint32_t color, const char *utf8, int line_gap);
void  draw_text_centered(Canvas *c, Font *f, int cx, int y, uint32_t color, const char *utf8, int maxw);

#endif
