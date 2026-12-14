package main

import (
	"embed"
	"encoding/json"
	"net/http"
	"sort"
	"sync"

	"golang.org/x/image/font"
	"golang.org/x/image/font/opentype"
)

// 把字体打包进二进制，部署只需一个文件。
//
//go:embed fonts/*.ttf
var fontFS embed.FS

// FontInfo 字体信息（返回给前端字典）
type FontInfo struct {
	ID    string `json:"id"`    // 唯一标识，用作 API 参数
	Name  string `json:"name"`  // 显示名
	Group string `json:"group"` // 分组
}

// 内置字体表（与 fonts/ 目录对应）
var builtinFonts = []FontInfo{
	{ID: "zpix", Name: "Z工坊像素黑体 CN", Group: "墨水屏点阵"},
	{ID: "muzai", Name: "目哉像素", Group: "墨水屏点阵"},
	{ID: "wenquanyi", Name: "文泉驿点阵宋体", Group: "墨水屏点阵"},
	{ID: "fusion", Name: "缝合像素 · 简体中文", Group: "墨水屏点阵"},
}

var fontFileForID = map[string]string{
	"zpix":       "fonts/Z工坊像素黑体CN.ttf",
	"muzai":      "fonts/目哉像素.ttf",
	"wenquanyi":  "fonts/文泉驿点阵宋体.ttf",
	"fusion":     "fonts/缝合像素-简体中文.ttf",
}

var (
	fontCacheMu sync.Mutex
	fontCache   = map[string]*opentype.Font{}
)

func loadBuiltinFont(id string) (*opentype.Font, error) {
	fontCacheMu.Lock()
	defer fontCacheMu.Unlock()
	if f, ok := fontCache[id]; ok {
		return f, nil
	}
	path, ok := fontFileForID[id]
	if !ok {
		path = fontFileForID["fusion"] // 默认
	}
	data, err := fontFS.ReadFile(path)
	if err != nil {
		return nil, err
	}
	f, err := opentype.Parse(data)
	if err != nil {
		return nil, err
	}
	fontCache[id] = f
	return f, nil
}

// 像素字体原生尺寸（px）。像素字体只有在原生尺寸的整数倍下笔画才不糊/不断裂。
var fontNativePx = map[string]int{
	"zpix":      12,
	"muzai":     12,
	"fusion":    12,
	"wenquanyi": 16,
}

// 常用原生字号（官方 ink-tag 的 8/10/12 都视为原生），这些尺寸直接渲染不吸附
var nativeSizes = map[int]bool{8: true, 10: true, 12: true}

// 把请求的字号吸附到原生尺寸的整数倍。
// 8/10/12 是官方原生字号，直接通过；其余吸附到字体原生尺寸的整数倍。
func snapFontPx(id string, sizePx float64) float64 {
	n := fontNativePx[id]
	if n <= 0 { return sizePx } // 非像素字体不吸附
	if nativeSizes[int(sizePx)] { return sizePx }
	m := int(sizePx/float64(n) + 0.5)
	if m < 1 { m = 1 }
	return float64(m * n)
}

// faceForFont 按字体 ID + 像素字号生成 font.Face
func faceForFont(fontID string, sizePx float64) (font.Face, error) {
	f, err := loadBuiltinFont(fontID)
	if err != nil {
		return nil, err
	}
	if sizePx < 4 { sizePx = 12 }
	if sizePx > 300 { sizePx = 300 }
	sizePx = snapFontPx(fontID, sizePx) // 像素字体吸附到整数倍
	// HintingNone：像素字体的轮廓本身就是像素对齐的，hinting 反而会微调轮廓、
	// 破坏网格。DPI 72 让 pt==px 更直观，配合 1-bit 阈值化得到干净笔画。
	return opentype.NewFace(f, &opentype.FaceOptions{
		Size:    sizePx,
		DPI:     72,
		Hinting: font.HintingNone,
	})
}

// apiFonts GET /api/fonts —— 返回内置字体列表
func apiFonts(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodGet {
		http.Error(w, "method not allowed", http.StatusMethodNotAllowed)
		return
	}
	list := append([]FontInfo{}, builtinFonts...)
	sort.SliceStable(list, func(i, j int) bool { return list[i].ID < list[j].ID })
	w.Header().Set("Content-Type", "application/json")
	json.NewEncoder(w).Encode(map[string]interface{}{"fonts": list})
}
