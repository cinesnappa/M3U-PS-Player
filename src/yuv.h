#ifndef YUV_H
#define YUV_H

#include <stdint.h>
#include "gfx.h"

typedef struct {
    const uint8_t *data;   /* NV12: Y plane then interleaved UV plane */
    int width, height;     /* decoded size reported by the decoder */
    int pitch;             /* bytes per row; 0 = width aligned to 64 */
    int crop_left, crop_right, crop_top, crop_bottom;
    float aspect;          /* display aspect ratio, 0 = width/height */
    int full_range;
    int uv_mode;           /* 0 = UV plane after pitch*align16(height), 1 = after pitch*height */
} VideoFrame;

void yuv_init(int threads);
/* Scale and convert the frame into the canvas, letterboxed and centred.
 * Areas outside the picture are filled black. */
void yuv_draw_frame(Canvas *dst, const VideoFrame *f);

#endif
