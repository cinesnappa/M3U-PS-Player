#include "yuv.h"

#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include "util.h"

/* ---------------- tiny thread pool: run a job over row bands ---------------- */

typedef void (*BandFn)(void *ctx, int y0, int y1);

#define MAX_WORKERS 6
static pthread_t       g_thr[MAX_WORKERS];
static int             g_nthr;
static pthread_mutex_t g_mtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  g_cv_go = PTHREAD_COND_INITIALIZER;
static pthread_cond_t  g_cv_done = PTHREAD_COND_INITIALIZER;
static BandFn          g_fn;
static void           *g_ctx;
static int             g_rows;
static unsigned        g_gen;
static int             g_pending;

static void *worker_main(void *arg) {
    int idx = (int)(intptr_t)arg;
    unsigned seen = 0;
    for (;;) {
        pthread_mutex_lock(&g_mtx);
        while (g_gen == seen) pthread_cond_wait(&g_cv_go, &g_mtx);
        seen = g_gen;
        BandFn fn = g_fn;
        void *ctx = g_ctx;
        int rows = g_rows;
        int parts = g_nthr + 1;
        pthread_mutex_unlock(&g_mtx);

        int y0 = rows * (idx + 1) / parts;
        int y1 = rows * (idx + 2) / parts;
        if (y1 > y0) fn(ctx, y0, y1);

        pthread_mutex_lock(&g_mtx);
        if (--g_pending == 0) pthread_cond_signal(&g_cv_done);
        pthread_mutex_unlock(&g_mtx);
    }
    return NULL;
}

static void parallel_rows(BandFn fn, void *ctx, int rows) {
    if (g_nthr == 0) { fn(ctx, 0, rows); return; }
    pthread_mutex_lock(&g_mtx);
    g_fn = fn;
    g_ctx = ctx;
    g_rows = rows;
    g_pending = g_nthr;
    g_gen++;
    pthread_cond_broadcast(&g_cv_go);
    pthread_mutex_unlock(&g_mtx);

    int parts = g_nthr + 1;
    int y1 = rows / parts;
    if (y1 > 0) fn(ctx, 0, y1); /* calling thread does band 0 */

    pthread_mutex_lock(&g_mtx);
    while (g_pending > 0) pthread_cond_wait(&g_cv_done, &g_mtx);
    pthread_mutex_unlock(&g_mtx);
}

/* ---------------- colour tables ---------------- */

static int32_t t_y[2][256];             /* [full_range] */
static int32_t t_rv[2][256], t_gu[2][256], t_gv[2][256], t_bu[2][256]; /* [bt709] */
static int32_t t_rv_f[2][256], t_gu_f[2][256], t_gv_f[2][256], t_bu_f[2][256];
static uint8_t clamp_tab[1024 + 256 + 1024];
#define CLAMP(v) clamp_tab[(v) + 1024]

void yuv_init(int threads) {
    static int done;
    if (done) return;
    done = 1;
    for (int i = 0; i < (int)sizeof(clamp_tab); i++) {
        int v = i - 1024;
        clamp_tab[i] = (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
    }
    /* fixed point 8.8 */
    for (int i = 0; i < 256; i++) {
        t_y[0][i] = (i - 16) * 298;   /* limited range */
        t_y[1][i] = i * 256;          /* full range */
        int c = i - 128;
        /* limited range chroma, BT.601 [0] and BT.709 [1] */
        t_rv[0][i] = c * 409;  t_gu[0][i] = c * 100;  t_gv[0][i] = c * 208;  t_bu[0][i] = c * 516;
        t_rv[1][i] = c * 459;  t_gu[1][i] = c * 55;   t_gv[1][i] = c * 136;  t_bu[1][i] = c * 541;
        /* full range chroma */
        t_rv_f[0][i] = c * 359; t_gu_f[0][i] = c * 88; t_gv_f[0][i] = c * 183; t_bu_f[0][i] = c * 454;
        t_rv_f[1][i] = c * 403; t_gu_f[1][i] = c * 48; t_gv_f[1][i] = c * 120; t_bu_f[1][i] = c * 475;
    }
    if (threads > MAX_WORKERS) threads = MAX_WORKERS;
    for (int i = 0; i < threads; i++) {
        if (thread_start(&g_thr[g_nthr], worker_main, (void *)(intptr_t)g_nthr, 256 * 1024) == 0) g_nthr++;
    }
}

typedef struct {
    Canvas *dst;
    const VideoFrame *f;
    int dx, dy, dw, dh;
    int src_x0, src_y0, src_w, src_h;
    const uint8_t *yp, *uvp;
    int pitch;
    int *xmap;
    const int32_t *ty, *trv, *tgu, *tgv, *tbu;
} ConvJob;

static void conv_band(void *vctx, int y0, int y1) {
    ConvJob *j = (ConvJob *)vctx;
    Canvas *c = j->dst;
    for (int y = y0; y < y1; y++) {
        uint32_t *row = c->px + (size_t)y * c->stride;
        if (y < j->dy || y >= j->dy + j->dh) {
            for (int x = 0; x < c->w; x++) row[x] = 0xFF000000u;
            continue;
        }
        for (int x = 0; x < j->dx; x++) row[x] = 0xFF000000u;
        for (int x = j->dx + j->dw; x < c->w; x++) row[x] = 0xFF000000u;

        int sy = j->src_y0 + (int)((int64_t)(y - j->dy) * j->src_h / j->dh);
        const uint8_t *yrow = j->yp + (size_t)sy * j->pitch;
        const uint8_t *uvrow = j->uvp + (size_t)(sy >> 1) * j->pitch;
        uint32_t *out = row + j->dx;
        const int *xm = j->xmap;
        for (int x = 0; x < j->dw; x++) {
            int sx = xm[x];
            int Y = j->ty[yrow[sx]];
            int ui = sx & ~1;
            int U = uvrow[ui], V = uvrow[ui + 1];
            int r = (Y + j->trv[V] + 128) >> 8;
            int g = (Y - j->tgu[U] - j->tgv[V] + 128) >> 8;
            int b = (Y + j->tbu[U] + 128) >> 8;
            out[x] = 0xFF000000u | ((uint32_t)CLAMP(r) << 16) | ((uint32_t)CLAMP(g) << 8) | CLAMP(b);
        }
    }
}

static int *g_xmap;
static int g_xmap_cap;

void yuv_draw_frame(Canvas *dst, const VideoFrame *f) {
    int vis_w = f->width - f->crop_left - f->crop_right;
    int vis_h = f->height - f->crop_top - f->crop_bottom;
    if (vis_w <= 0 || vis_h <= 0 || !f->data) {
        gfx_clear(dst, 0xFF000000u);
        return;
    }
    int pitch = f->pitch > 0 ? f->pitch : ((f->width + 63) & ~63);
    int plane_h = f->uv_mode == 1 ? f->height : ((f->height + 15) & ~15);

    float aspect = f->aspect > 0.1f ? f->aspect : (float)vis_w / (float)vis_h;
    int dw = dst->w, dh = (int)(dst->w / aspect + 0.5f);
    if (dh > dst->h) { dh = dst->h; dw = (int)(dst->h * aspect + 0.5f); }
    if (dw > dst->w) dw = dst->w;
    dw &= ~1;

    if (g_xmap_cap < dw) {
        free(g_xmap);
        g_xmap = (int *)malloc((size_t)dw * sizeof(int));
        g_xmap_cap = g_xmap ? dw : 0;
        if (!g_xmap) return;
    }
    for (int x = 0; x < dw; x++) g_xmap[x] = f->crop_left + (int)((int64_t)x * vis_w / dw);

    ConvJob j;
    j.dst = dst;
    j.f = f;
    j.dw = dw;
    j.dh = dh;
    j.dx = (dst->w - dw) / 2;
    j.dy = (dst->h - dh) / 2;
    j.src_x0 = f->crop_left;
    j.src_y0 = f->crop_top;
    j.src_w = vis_w;
    j.src_h = vis_h;
    j.pitch = pitch;
    j.yp = f->data;
    j.uvp = f->data + (size_t)pitch * plane_h;
    j.xmap = g_xmap;
    int hd = vis_h >= 700 || vis_w >= 1200;
    int fr = f->full_range ? 1 : 0;
    j.ty = t_y[fr];
    if (fr) { j.trv = t_rv_f[hd]; j.tgu = t_gu_f[hd]; j.tgv = t_gv_f[hd]; j.tbu = t_bu_f[hd]; }
    else    { j.trv = t_rv[hd];   j.tgu = t_gu[hd];   j.tgv = t_gv[hd];   j.tbu = t_bu[hd]; }
    parallel_rows(conv_band, &j, dst->h);
}
