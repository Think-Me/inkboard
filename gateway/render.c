#include <string.h>
#include "render.h"

static inline uint8_t get_pixel(const uint8_t *buf, int w, int x, int y)
{
    int idx = (y * w + x) / 4;
    int shift = 6 - ((y * w + x) & 3) * 2;
    return (uint8_t)((buf[idx] >> shift) & 0x03);
}

static inline void set_pixel(uint8_t *buf, int w, int x, int y, uint8_t val)
{
    int idx = (y * w + x) / 4;
    int shift = 6 - ((y * w + x) & 3) * 2;
    buf[idx] = (uint8_t)((buf[idx] & (uint8_t)~(0x03 << shift)) | ((val & 0x03) << shift));
}

void render_canvas_size(int visible_w, int visible_h, int transform, int *cw, int *ch)
{
    int rotation = transform & 3;
    if (rotation == 1 || rotation == 3) {
        *cw = visible_h;
        *ch = visible_w;
    } else {
        *cw = visible_w;
        *ch = visible_h;
    }
}

void render_transform(const uint8_t *src, int cw, int ch,
                      uint8_t *dst, int full_w, int full_h,
                      int visible_w, int visible_h, int visible_x, int visible_y,
                      int transform)
{
    int rotation = transform & 3;
    int mirror_x = (transform >> 2) & 1;
    int mirror_y = (transform >> 3) & 1;
    int x, y;

    render_fill(dst, full_w, full_h, 1);   /* 白底（含 padding 区） */

    for (y = 0; y < ch; y++) {
        for (x = 0; x < cw; x++) {
            int tx = x, ty = y;
            switch (rotation) {
                case 1: tx = ch - 1 - y; ty = x; break;
                case 2: tx = cw - 1 - x; ty = ch - 1 - y; break;
                case 3: tx = y; ty = cw - 1 - x; break;
                default: break;
            }
            if (mirror_x) {
                tx = visible_w - 1 - tx;
            }
            if (mirror_y) {
                ty = visible_h - 1 - ty;
            }
            set_pixel(dst, full_w, visible_x + tx, visible_y + ty,
                      get_pixel(src, cw, x, y));
        }
    }
}

void render_fill(uint8_t *buf, int w, int h, uint8_t color)
{
    uint8_t fill = color & 0x03;
    fill = (uint8_t)(fill | (fill << 2) | (fill << 4) | (fill << 6));
    memset(buf, fill, (w * h + 3) / 4);
}
