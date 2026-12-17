// Host test: cc -std=c11 -O2 gateway/render.c gateway/tests/render_test.c -o /tmp/test-render
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include "../render.h"

static uint8_t source[400 * 300 / 4], output[400 * 300 / 4];

static int pixel(const uint8_t *frame, int i)
{
    return (frame[i / 4] >> (6 - 2 * (i % 4))) & 3;
}

int main(void)
{
    int w, h;
    for (unsigned i = 0; i < sizeof(source); ++i) source[i] = (uint8_t)(i * 37 + 27);

    // ZKC21B. 250 logical pixels per row, 122 visible columns on a
    // 128-column driver. Two adjacent rows share the middle byte.
    render_canvas_size(122, 250, 9, &w, &h);
    assert(w == 250 && h == 122);
    render_transform(source, w, h, output, 128, 250, 122, 250, 0, 0, 9);
    for (int y = 0; y < 250; y++)
        for (int x = 0; x < 128; x++)
            assert(pixel(output, y * 128 + x) ==
                   (x < 122 ? pixel(source, (121 - x) * w + (249 - y)) : 1));

    // ZKC42B. Rotation 180 degrees with horizontal mirror.
    render_canvas_size(400, 300, 6, &w, &h);
    assert(w == 400 && h == 300);
    render_transform(source, w, h, output, w, h, w, h, 0, 0, 6);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
            assert(pixel(output, y * w + x) == pixel(source, (h - 1 - y) * w + x));
    puts("ZKC21B / ZKC42B pixel transforms OK");
    return 0;
}
