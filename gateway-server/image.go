package main

import (
	"fmt"
	"image"
	_ "image/gif"
	_ "image/jpeg"
	_ "image/png"
	"io"
	"math"
)

// 图片目标尺寸：2.13 寸墨水屏画布（250 宽 x 122 高）。
// 多屏/多尺寸适配后续按设备屏幕配置动态调整。
const (
	imgW = 250
	imgH = 122
)

// 最近邻缩放
func resizeNearest(src image.Image, w, h int) *image.RGBA {
	dst := image.NewRGBA(image.Rect(0, 0, w, h))
	sb := src.Bounds()
	sw, sh := sb.Dx(), sb.Dy()
	if sw == 0 || sh == 0 {
		return dst
	}
	for y := 0; y < h; y++ {
		sy := sb.Min.Y + y*sh/h
		for x := 0; x < w; x++ {
			sx := sb.Min.X + x*sw/w
			dst.Set(x, y, src.At(sx, sy))
		}
	}
	return dst
}

// Floyd-Steinberg 抖动到 2bpp（调色板 0=黑 1=白 2=黄 3=红），
// 返回打包数据：4 像素/字节，第一个像素在高 2 位（与网关 set_pixel 一致）。
func dither2bpp(img *image.RGBA) []byte {
	w := img.Bounds().Dx()
	h := img.Bounds().Dy()

	gray := make([]float64, w*h)
	for i := 0; i < w*h; i++ {
		r := img.Pix[i*4]
		g := img.Pix[i*4+1]
		b := img.Pix[i*4+2]
		gray[i] = 0.299*float64(r) + 0.587*float64(g) + 0.114*float64(b)
	}

	// 4 级量化：亮度 0/85/170/255 -> 黑(0)/红(3)/黄(2)/白(1)
	levels := [4]float64{0, 85, 170, 255}
	colors := [4]uint8{0, 3, 2, 1}

	out := make([]byte, (w*h+3)/4)
	for y := 0; y < h; y++ {
		for x := 0; x < w; x++ {
			idx := y*w + x
			old := gray[idx]

			li := 0
			for i := 1; i < 4; i++ {
				if math.Abs(levels[i]-old) < math.Abs(levels[li]-old) {
					li = i
				}
			}
			val := colors[li]
			out[idx/4] |= val << (6 - (x&3)*2)

			err := old - levels[li]
			if x+1 < w {
				gray[idx+1] += err * 7 / 16
			}
			if y+1 < h {
				if x > 0 {
					gray[idx+w-1] += err * 3 / 16
				}
				gray[idx+w] += err * 5 / 16
				if x+1 < w {
					gray[idx+w+1] += err * 1 / 16
				}
			}
		}
	}
	return out
}

// 处理上传图片：解码 → 缩放 → 抖动 → 2bpp 打包
func processImage(r io.Reader) ([]byte, error) {
	src, _, err := image.Decode(r)
	if err != nil {
		return nil, fmt.Errorf("decode: %w", err)
	}
	rgba := resizeNearest(src, imgW, imgH)
	return dither2bpp(rgba), nil
}
