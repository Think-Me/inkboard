#include <string.h>
#include "render.h"

static inline uint8_t get_pixel(const uint8_t *buf, int w, int x, int y)
{
    int idx = (y * w + x) / 4;
    int shift = 6 - (x & 3) * 2;
    return (uint8_t)((buf[idx] >> shift) & 0x03);
}

static inline void set_pixel(uint8_t *buf, int w, int x, int y, uint8_t val)
{
    int idx = (y * w + x) / 4;
    int shift = 6 - (x & 3) * 2;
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

/* Produce the exact same bytes as render_transform() would write to dst, but only
 * for destination bytes [byte_off, byte_off+byte_len). Destination packing mirrors
 * set_pixel(): flat pixel p = y*full_w + x goes to byte p/4 at shift 6-(x&3)*2. */
void render_transform_chunk(const uint8_t *src, int cw, int ch,
                            uint8_t *out, int full_w, int full_h,
                            int visible_w, int visible_h, int visible_x, int visible_y,
                            int transform, uint32_t byte_off, uint32_t byte_len)
{
    int rotation = transform & 3;
    int mirror_x = (transform >> 2) & 1;
    int mirror_y = (transform >> 3) & 1;
    uint32_t pixels = (uint32_t)full_w * (uint32_t)full_h;

    for (uint32_t i = 0; i < byte_len; i++) {
        uint32_t bi = byte_off + i;
        uint8_t b = 0x55;  // default: four white pixels (code 1)
        for (int k = 0; k < 4; k++) {
            uint32_t p = bi * 4 + (uint32_t)k;
            if (p >= pixels) break;
            int dy = (int)(p / (uint32_t)full_w);
            int dx = (int)(p % (uint32_t)full_w);
            uint8_t v = 1;  // white padding
            int tx = dx - visible_x, ty = dy - visible_y;
            if (tx >= 0 && tx < visible_w && ty >= 0 && ty < visible_h) {
                if (mirror_x) tx = visible_w - 1 - tx;
                if (mirror_y) ty = visible_h - 1 - ty;
                int sx = 0, sy = 0;
                switch (rotation) {
                    case 1: sx = ty;        sy = ch - 1 - tx; break;
                    case 2: sx = cw - 1 - tx; sy = ch - 1 - ty; break;
                    case 3: sx = cw - 1 - ty; sy = tx; break;
                    default: sx = tx;        sy = ty; break;
                }
                if (sx >= 0 && sx < cw && sy >= 0 && sy < ch)
                    v = get_pixel(src, cw, sx, sy);
            }
            int shift = 6 - ((dx & 3) * 2);
            b = (uint8_t)((b & (uint8_t)~(0x03 << shift)) | ((v & 0x03) << shift));
        }
        out[i] = b;
    }
}
