#ifndef __RENDER_H__
#define __RENDER_H__

#include <stdint.h>

/* ink-tag 传输格式 */
#define RENDER_FORMAT_INDEXED_2BPP  3   /* 2bit/像素，4 色，单平面 */

/* 填充整个缓冲区为 color（0=黑 1=白 2=黄 3=红） */
void render_fill(uint8_t *buf, int w, int h, uint8_t color);

/* 逻辑画布尺寸（按 transform 的旋转决定是否交换宽高） */
void render_canvas_size(int visible_w, int visible_h, int transform, int *cw, int *ch);

/* 把逻辑画布 (cw x ch) 按 transform 变换 + 白边填充到设备满幅缓冲区 (full_w x full_h)。
 * 服务端生成"画布" 2bpp 数据，网关用此函数变换到设备满幅后传输。 */
void render_transform(const uint8_t *src, int cw, int ch,
                      uint8_t *dst, int full_w, int full_h,
                      int visible_w, int visible_h, int visible_x, int visible_y,
                      int transform);

/* Same output as render_transform(), but only fills the destination byte range
 * [byte_off, byte_off + byte_len) — lets the gateway stream a transformed frame
 * straight to BLE without allocating a full-screen destination buffer. */
void render_transform_chunk(const uint8_t *src, int cw, int ch,
                            uint8_t *out, int full_w, int full_h,
                            int visible_w, int visible_h, int visible_x, int visible_y,
                            int transform, uint32_t byte_off, uint32_t byte_len);

#endif /* __RENDER_H__ */
