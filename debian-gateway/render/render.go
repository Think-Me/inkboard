package render

// 2bpp 像素位操作，逐字节对齐固件 render.c。
// 位序：每字节 4 像素，x=0 在最高 2 位（MSB-first），与 Go 服务端 image.go 一致。

func GetPixel(buf []byte, w, x, y int) uint8 {
	idx := (y*w + x) / 4
	shift := 6 - (x&3)*2
	return uint8((buf[idx] >> shift) & 0x03)
}

func SetPixel(buf []byte, w, x, y int, val uint8) {
	idx := (y*w + x) / 4
	shift := uint(6 - (x&3)*2)
	mask := ^(uint8(0x03) << shift)
	buf[idx] = (buf[idx] & mask) | ((val & 0x03) << shift)
}

// CanvasSize 根据可见区域和 transform 算逻辑画布宽高（旋转 90/270 时交换）
func CanvasSize(visibleW, visibleH int, transform uint8) (cw, ch int) {
	rotation := transform & 3
	if rotation == 1 || rotation == 3 {
		return visibleH, visibleW
	}
	return visibleW, visibleH
}

// Fill 用单色填满 2bpp 缓冲（白=1）
func Fill(buf []byte, w, h int, color uint8) {
	f := color & 0x03
	f = f | (f << 2) | (f << 4) | (f << 6)
	n := (w*h + 3) / 4
	for i := 0; i < n && i < len(buf); i++ {
		buf[i] = f
	}
}

// Transform 把逻辑画布 src(cw×ch) 旋转/镜像到物理全幅 dst(fullW×fullH) 的可见区域。
// 对应固件 render.c:30-61。padding 区填白(1)。
func Transform(src []byte, cw, ch int, dst []byte, fullW, fullH, visibleW, visibleH, visibleX, visibleY int, transform uint8) {
	rotation := transform & 3
	mirrorX := (transform >> 2) & 1
	mirrorY := (transform >> 3) & 1

	Fill(dst, fullW, fullH, 1) // 白底（含 padding）

	for y := 0; y < ch; y++ {
		for x := 0; x < cw; x++ {
			tx, ty := x, y
			switch rotation {
			case 1:
				tx, ty = ch-1-y, x
			case 2:
				tx, ty = cw-1-x, ch-1-y
			case 3:
				tx, ty = y, cw-1-x
			}
			if mirrorX != 0 {
				tx = visibleW - 1 - tx
			}
			if mirrorY != 0 {
				ty = visibleH - 1 - ty
			}
			SetPixel(dst, fullW, visibleX+tx, visibleY+ty, GetPixel(src, cw, x, y))
		}
	}
}
