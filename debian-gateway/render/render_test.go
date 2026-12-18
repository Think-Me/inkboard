package render

import "testing"

func TestGetSetPixel(t *testing.T) {
	buf := make([]byte, 4) // 16 像素宽 1 行
	vals := []uint8{0, 1, 2, 3, 3, 2, 1, 0}
	for x, v := range vals {
		SetPixel(buf, 16, x, 0, v)
	}
	for x, want := range vals {
		if got := GetPixel(buf, 16, x, 0); got != want {
			t.Fatalf("pixel %d: got %d want %d", x, got, want)
		}
	}
}

func TestCanvasSize(t *testing.T) {
	if cw, ch := CanvasSize(250, 122, 0); cw != 250 || ch != 122 {
		t.Fatalf("rot0: %dx%d", cw, ch)
	}
	if cw, ch := CanvasSize(250, 122, 1); cw != 122 || ch != 250 {
		t.Fatalf("rot90: %dx%d", cw, ch)
	}
	if cw, ch := CanvasSize(250, 122, 3); cw != 122 || ch != 250 {
		t.Fatalf("rot270: %dx%d", cw, ch)
	}
}

func TestFillWhite(t *testing.T) {
	buf := make([]byte, 4)
	Fill(buf, 8, 2, 1) // 白(像素值1) → 打包字节 0x55
	for i, b := range buf {
		if b != 0x55 {
			t.Fatalf("byte %d = %02x want 55", i, b)
		}
	}
}

// 已知图形经 transform 后像素位置正确。
// 注意 2bpp 是"整幅线性打包"（idx=(y*w+x)/4，行不按字节对齐），
// 画布宽度须足够大（用4的倍数）避免测试尺寸下的位碰撞。
func TestTransformRotation(t *testing.T) {
	const W, H = 8, 4 // cw×ch
	src := make([]byte, (W*H+3)/4)
	SetPixel(src, W, 0, 0, 3) // 左上红点
	SetPixel(src, W, 7, 3, 3) // 右下红点

	// rot0：直接拷贝到 full 同尺寸可见区
	dst := make([]byte, (W*H+3)/4)
	Transform(src, W, H, dst, W, H, W, H, 0, 0, 0)
	if got := GetPixel(dst, W, 0, 0); got != 3 {
		t.Fatalf("rot0 pixel(0,0)=%d want 3", got)
	}
	if got := GetPixel(dst, W, 7, 3); got != 3 {
		t.Fatalf("rot0 pixel(7,3)=%d want 3", got)
	}

	// rot180：(x,y) -> (cw-1-x, ch-1-y)，左上红点应到右下的 (7,3)
	dst2 := make([]byte, (W*H+3)/4)
	Transform(src, W, H, dst2, W, H, W, H, 0, 0, 2)
	if got := GetPixel(dst2, W, 7, 3); got != 3 {
		t.Fatalf("rot180 pixel(7,3)=%d want 3", got)
	}
}
