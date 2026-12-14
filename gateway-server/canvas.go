package main

import (
	"bytes"
	"encoding/base64"
	"errors"
	"fmt"
	"image"
	"image/color"
	"image/png"
	"strings"

	"golang.org/x/image/font"
	"golang.org/x/image/math/fixed"
	"github.com/skip2/go-qrcode"
)

/* 画布渲染：把控件列表渲染成 2bpp 四色位图。
 * 调色板：0=黑 1=白 2=黄 3=红
 *
 * 关键点：画布是"设计稿"，控件颜色都是精确 4 色，绝不能用 Floyd-Steinberg
 * 亮度抖动（那会把黑色文字的抗锯齿灰度边缘量化成红/黄杂点）。
 * 文字先渲染成 1-bit 硬边缘，再精确量化，保证纯黑就是纯黑。 */

type CanvasItem struct {
	Type      string  `json:"type"`               // text/todo/rect/line/divider/table/list/qrcode/image/stroke
	Text      string  `json:"text,omitempty"`     // 文字内容（支持 \n 多行）
	X         int     `json:"x"`
	Y         int     `json:"y"`
	W         int     `json:"w,omitempty"`    // 宽 / 文字对齐参考宽
	H         int     `json:"h,omitempty"`    // 高
	Size      float64 `json:"size,omitempty"` // 文字字号(像素)
	Color     int     `json:"color"`          // 0=黑 1=白 2=黄 3=红
	Font      string  `json:"font,omitempty"` // 字体 ID
	Align     string  `json:"align,omitempty"` // 对齐 left/center/right
	Bold      bool    `json:"bold,omitempty"`
	Done      bool    `json:"done,omitempty"` // 待办勾选状态
	Locked    bool    `json:"locked,omitempty"`
	// 复合控件
	Cells     [][]string `json:"cells,omitempty"`  // 表格单元格
	Items     []string   `json:"items,omitempty"`  // 列表项
	Checks    []bool     `json:"checks,omitempty"` // 列表勾选状态
	Points    [][2]int   `json:"points,omitempty"` // 画笔笔迹（相对控件坐标）
	Thickness int        `json:"thickness,omitempty"`
	Data      string     `json:"data,omitempty"`   // 图片 base64（含 data: 头）/ 二维码内容
	Dither    string     `json:"dither,omitempty"` // 图片抖动算法: hybrid/bayer/quantize/none
	Fit       string     `json:"fit,omitempty"`    // 图片填充: contain/cover/stretch
	Runs      []TextRun  `json:"runs,omitempty"`   // 富文本片段（局部样式）
	Device    string     `json:"device,omitempty"` // 设备控件子类型: clock/calendar/battery
	Preview   string     `json:"preview,omitempty"`// 预览值（时间/电量/天气"temp|code"/图槽"1,3,2"）
	SlotSecs  int        `json:"slot_secs,omitempty"` // 图槽轮播间隔（秒）
	ShowLunar bool       `json:"show_lunar,omitempty"`     // 日历：农历日期
	BandedWk  bool       `json:"banded_weekdays,omitempty"` // 日历：星期栏底色
	GridLines bool       `json:"grid_lines,omitempty"`     // 日历：日期分隔线
	TwelveHr  bool       `json:"twelve_hour,omitempty"`    // 时钟：12 小时制
	GroupID   string     `json:"group_id,omitempty"`
}

// TextRun 富文本片段：局部样式覆盖控件默认值
type TextRun struct {
	Text  string `json:"text"`
	Font  string `json:"font,omitempty"`
	Size  float64 `json:"size,omitempty"`
	Color *int   `json:"color,omitempty"`
	Bold  bool   `json:"bold,omitempty"`
}

type Canvas struct {
	Background int          `json:"background"` // 背景色 0-3
	Width      int          `json:"width"`
	Height     int          `json:"height"`
	Items      []CanvasItem `json:"items"`
}

var palette4 = [4]color.RGBA{
	{0, 0, 0, 255},       // 0 黑
	{255, 255, 255, 255}, // 1 白
	{255, 255, 0, 255},   // 2 黄
	{255, 0, 0, 255},     // 3 红
}

// 渲染到 RGBA（中间结果，用于下发量化 或 PNG 预览）
func renderToRGBA(c Canvas) (*image.RGBA, error) {
	w, h := c.Width, c.Height
	if w <= 0 { w = imgW }
	if h <= 0 { h = imgH }
	if w > 4096 || h > 4096 { return nil, errors.New("canvas too large") }

	img := image.NewRGBA(image.Rect(0, 0, w, h))
	bg := palette4[c.Background&3]
	for y := 0; y < h; y++ {
		for x := 0; x < w; x++ {
			img.Set(x, y, bg)
		}
	}
	for _, item := range c.Items {
		switch item.Type {
		case "text":
			if err := drawText(img, item); err != nil { return nil, err }
		case "todo":
			if err := drawTodoContainer(img, item); err != nil { return nil, err }
		case "rect", "line", "divider":
			drawRect(img, item)
		case "table":
			drawTable(img, item)
		case "list":
			drawList(img, item)
		case "qrcode":
			drawQRCode(img, item)
		case "image":
			if err := drawImageItem(img, item); err != nil { return nil, err }
		case "device":
			drawDeviceItem(img, item)
		case "weather":
			drawWeatherWidget(img, item)
		case "imageslot":
			drawImageSlot(img, item)
		case "stroke":
			drawStroke(img, item)
		}
	}
	return img, nil
}

// 精确调色板量化：每个像素按 RGB 距离取最近的 4 色之一，不抖动。
func quantize2bppExact(img *image.RGBA) []byte {
	w := img.Bounds().Dx()
	h := img.Bounds().Dy()
	pal := [4][3]int{{0,0,0},{255,255,255},{255,255,0},{255,0,0}}
	out := make([]byte, (w*h+3)/4)
	for y := 0; y < h; y++ {
		for x := 0; x < w; x++ {
			i := y*w + x
			r, g, b := int(img.Pix[i*4]), int(img.Pix[i*4+1]), int(img.Pix[i*4+2])
			best, bd := 0, 1<<30
			for c := 0; c < 4; c++ {
				dr, dg, db := r-pal[c][0], g-pal[c][1], b-pal[c][2]
				d := dr*dr + dg*dg + db*db
				if d < bd { bd, best = d, c }
			}
			out[i/4] |= byte(best) << (6 - (x&3)*2)
		}
	}
	return out
}

func renderCanvas(c Canvas) ([]byte, error) {
	img, err := renderToRGBA(c)
	if err != nil { return nil, err }
	return quantize2bppExact(img), nil
}

// PNG 预览（编辑器 WYSIWYG）
func renderCanvasPNG(c Canvas) ([]byte, error) {
	img, err := renderToRGBA(c)
	if err != nil { return nil, err }
	var buf bytes.Buffer
	if err := png.Encode(&buf, img); err != nil { return nil, err }
	return buf.Bytes(), nil
}

// ItemBox 控件的实际包围盒（供编辑器选中框/命中测试，保证与渲染一致）
type ItemBox struct {
	X int `json:"x"`
	Y int `json:"y"`
	W int `json:"w"`
	H int `json:"h"`
}

func measureItems(c Canvas) ([]ItemBox, error) {
	w, h := c.Width, c.Height
	if w <= 0 { w = imgW }
	if h <= 0 { h = imgH }
	boxes := make([]ItemBox, len(c.Items))
	for i, item := range c.Items {
		switch item.Type {
		case "text", "todo":
			size := item.Size
			if size < 4 { size = 12 }
			if size > 300 { size = 300 }
			size = snapFontPx(item.Font, size)
			face, err := faceForFont(item.Font, size)
			if err != nil { return nil, err }
			lines := strings.Split(item.Text, "\n")
			maxW := 0
			boxSize := int(size * 0.6)
			if boxSize < 6 { boxSize = 6 }
			indent := 0
			if item.Type == "todo" { indent = boxSize + int(size*0.25) + 2 }
			if item.Type == "todo" && len(item.Cells) > 0 {
				lines = lines[:0]
				for _, r := range item.Cells { if len(r) > 0 { lines = append(lines, r[0]) } else { lines = append(lines, "") } }
			}
			if len(item.Runs) > 0 {
				cells := expandRich(item, palette4[item.Color&3], size)
				cur := 0
				for _, c := range cells {
					if c.ch == '\n' { if cur > maxW { maxW = cur }; cur = 0; continue }
					cur += richLineWidth([]RichCell{c}, int(size))
				}
				if cur > maxW { maxW = cur }
			} else {
				for _, line := range lines {
					if lw := lineWidth(face, line, int(size)) + indent; lw > maxW { maxW = lw }
				}
			}
			lh := size * 1.1
			if item.Type == "todo" { lh = size * 1.6 }
			boxes[i] = ItemBox{X: item.X, Y: item.Y, W: maxW + 4,
				H: len(lines)*int(lh) + 4}
			face.Close()
		case "line", "divider":
			bw := item.W
			if bw <= 0 { bw = 40 }
			boxes[i] = ItemBox{X: item.X, Y: item.Y, W: bw, H: 2}
		case "table":
			rows := len(item.Cells)
			cols := 0
			for _, r := range item.Cells { if len(r) > cols { cols = len(r) } }
			bw, bh := item.W, item.H
			if bw <= 0 { bw = cols * 40 }
			if bh <= 0 { bh = rows * 18 }
			boxes[i] = ItemBox{X: item.X, Y: item.Y, W: bw, H: bh}
		case "list":
			bw, bh := item.W, len(item.Items)*16
			if bw <= 0 { bw = 100 }
			if bh < 16 { bh = 16 }
			boxes[i] = ItemBox{X: item.X, Y: item.Y, W: bw, H: bh}
		case "qrcode":
			sz := item.W
			if sz <= 0 { sz = 48 }
			boxes[i] = ItemBox{X: item.X, Y: item.Y, W: sz, H: sz}
		case "weather":
			bw, bh := item.W, item.H
			if bw <= 0 { bw = 120 }; if bh <= 0 { bh = 52 }
			boxes[i] = ItemBox{X: item.X, Y: item.Y, W: bw, H: bh}
		case "imageslot":
			bw, bh := item.W, item.H
			if bw <= 0 { bw = 70 }; if bh <= 0 { bh = 44 }
			boxes[i] = ItemBox{X: item.X, Y: item.Y, W: bw, H: bh}
		case "stroke":
			minX, minY, maxX, maxY := 1<<30, 1<<30, 0, 0
			for _, p := range item.Points {
				if p[0] < minX { minX = p[0] }
				if p[1] < minY { minY = p[1] }
				if p[0] > maxX { maxX = p[0] }
				if p[1] > maxY { maxY = p[1] }
			}
			if len(item.Points) == 0 { minX, minY, maxX, maxY = 0, 0, 20, 20 }
			boxes[i] = ItemBox{X: item.X + minX, Y: item.Y + minY,
				W: maxX - minX + 4, H: maxY - minY + 4}
		default:
			bw, bh := item.W, item.H
			if bw < 0 { bw = 0 }
			if bh < 0 { bh = 0 }
			boxes[i] = ItemBox{X: item.X, Y: item.Y, W: bw, H: bh}
		}
	}
	return boxes, nil
}

// RichCell 富文本字符单元
type RichCell struct { ch rune; font string; size float64; color color.RGBA }

// 用字体自身的 advance（取整到像素，保证像素网格对齐）。
// 各像素字体的字符宽度差异很大（目哉 CJK 仅 8px、缝合大写 A 是 8px、
// 点号 2~6px 不等），不能用固定 size/2 或 size，否则字母重叠或字被拉散。
func lineWidth(face font.Face, s string, fallback int) int {
	w := 0
	for _, r := range s {
		adv, ok := face.GlyphAdvance(r)
		if !ok { adv = fixed.I(fallback) }
		w += adv.Round()
	}
	return w
}

// 文字：先渲染到 alpha mask，阈值化成 1-bit 硬边缘，再写精确前景色。
// 这样没有抗锯齿灰度，量化时不会串成红/黄，像素字体笔画也干净。
func drawText(img *image.RGBA, item CanvasItem) error {
	size := item.Size
	if size < 4 { size = 16 }
	if size > 300 { size = 300 }
	face, err := faceForFont(item.Font, size)
	if err != nil { return err }
	defer face.Close()

	fg := palette4[item.Color&3]
	lineH := int(size * 1.1)
	if lineH < 1 { lineH = 1 }
	bounds := img.Bounds()

	// 待办勾选框自绘（8×8 小方框），不用全角 "□" 字符——后者在
	// 墨水屏原生尺寸下过大，视觉突兀。
	boxSize := int(size * 0.6)
	if boxSize < 6 { boxSize = 6 }
	boxGap := int(size * 0.25) + 2
	col := palette4[item.Color&3]
	if item.Type == "todo" {
		bx, by := item.X, item.Y+2
		fillRect(img, bx, by, boxSize, 1, col)
		fillRect(img, bx, by+boxSize-1, boxSize, 1, col)
		fillRect(img, bx, by, 1, boxSize, col)
		fillRect(img, bx+boxSize-1, by, 1, boxSize, col)
		if item.Done {
			for t := 0; t < boxSize-4; t++ {
				fillRect(img, bx+2+t, by+2+t*2/3, 1, 1, col)
				fillRect(img, bx+boxSize-3-t, by+2+t/2, 1, 1, col)
			}
		}
	}

	// 富文本：把 runs 展开成 (字符 + 样式) 序列；没有 runs 时用控件默认样式
	cells := expandRich(item, fg, size)
	// 按 \n 分行，同时保留单元格边界
	lineCells := [][]RichCell{{}}
	for _, c := range cells {
		if c.ch == '\n' { lineCells = append(lineCells, []RichCell{}); continue }
		lineCells[len(lineCells)-1] = append(lineCells[len(lineCells)-1], c)
	}

	for li, cs := range lineCells {
		lineY := item.Y + li*lineH
		// 计算行宽（按各字符自己的字体 advance）
		w := richLineWidth(cs, int(size))
		x := item.X
		if item.Type == "todo" { x += boxSize + boxGap; w += boxSize + boxGap }
		if item.W > 0 {
			switch item.Align {
			case "center": x = item.X + (item.W-w)/2
			case "right":  x = item.X + item.W - w
			}
		}
		// 逐字符渲染到临时 mask，各自颜色/字体/字号
		penX := x
		for _, c := range cs {
			csz := c.size; if csz < 4 { csz = size }
			cf, err := faceForFont(c.font, csz)
			if err != nil { cf = face }
			asc := cf.Metrics().Ascent.Ceil()
			mask := image.NewAlpha(bounds)
			d := &font.Drawer{Dst: mask, Src: image.NewUniform(color.Alpha{255}),
				Face: cf, Dot: fixed.P(penX, lineY+asc)}
			d.DrawString(string(c.ch))
			for y := 0; y < bounds.Dy(); y++ {
				for px := 0; px < bounds.Dx(); px++ {
					if mask.AlphaAt(px, y).A >= 128 { img.Set(px, y, c.color) }
				}
			}
			adv, ok := cf.GlyphAdvance(c.ch); if !ok { adv = fixed.I(int(csz)) }
			penX += adv.Round()
			if cf != face { cf.Close() }
		}
	}
	return nil
}

// 把 items 的文本展开成带样式的字符序列
func expandRich(item CanvasItem, defaultCol color.RGBA, defaultSize float64) []RichCell {
	out := []RichCell{}
	if len(item.Runs) == 0 {
		for _, r := range item.Text { out = append(out, RichCell{r, item.Font, defaultSize, defaultCol}) }
		return out
	}
	for _, run := range item.Runs {
		fid := run.Font; if fid == "" { fid = item.Font }
		sz := run.Size; if sz < 4 { sz = defaultSize }
		col := defaultCol
		if run.Color != nil && *run.Color >= 0 && *run.Color < 4 { col = palette4[*run.Color&3] }
		for _, r := range run.Text { out = append(out, RichCell{r, fid, sz, col}) }
	}
	return out
}

func richLineWidth(cs []RichCell, fallback int) int {
	w := 0
	for _, c := range cs {
		sz := c.size; if sz < 4 { sz = float64(fallback) }
		f, err := faceForFont(c.font, sz)
		if err != nil { w += fallback; continue }
		adv, ok := f.GlyphAdvance(c.ch); if !ok { adv = fixed.I(int(sz)) }
		w += adv.Round(); f.Close()
	}
	return w
}

func drawRect(img *image.RGBA, item CanvasItem) {
	c := palette4[item.Color&3]
	b := img.Bounds()
	switch item.Type {
	case "line", "divider":
		w := item.W
		if w <= 0 { w = 40 }
		for x := item.X; x < item.X+w; x++ {
			y := item.Y
			if x >= b.Min.X && x < b.Max.X && y >= b.Min.Y && y < b.Max.Y {
				img.Set(x, y, c)
			}
		}
	default:
		w, h := item.W, item.H
		if w < 0 || h < 0 { return }
		for y := item.Y; y < item.Y+h; y++ {
			for x := item.X; x < item.X+w; x++ {
				if x >= b.Min.X && x < b.Max.X && y >= b.Min.Y && y < b.Max.Y {
					img.Set(x, y, c)
				}
			}
		}
	}
}

/* 待办事项（服务端独立 API 用） */
type TodoItem struct {
	Text string `json:"text"`
	Done bool   `json:"done"`
}

func renderTodo(items []TodoItem) ([]byte, error) {
	c := Canvas{Background: 1, Width: imgW, Height: imgH, Items: []CanvasItem{}}
	y := 4
	for _, it := range items {
		if y > imgH-20 { break }
		c.Items = append(c.Items, CanvasItem{
			Type: "text", Text: it.Text,
			X: 16, Y: y, Size: 16, Color: 0, Font: "fusion",
			Done: it.Done,
		})
		c.Items = append(c.Items, CanvasItem{
			Type: "rect", X: 4, Y: y + 4, W: 8, H: 8,
			Color: map[bool]int{true: 2, false: 0}[it.Done],
		})
		y += 18
	}
	return renderCanvas(c)
}

/* ---------------- 复合控件 ---------------- */

func fillRect(img *image.RGBA, x, y, w, h int, c color.RGBA) {
	b := img.Bounds()
	for yy := y; yy < y+h; yy++ {
		for xx := x; xx < x+w; xx++ {
			if xx >= b.Min.X && xx < b.Max.X && yy >= b.Min.Y && yy < b.Max.Y {
				img.Set(xx, yy, c)
			}
		}
	}
}

// 表格：等分单元格 + 1px 网格线 + 单元格文字
func drawTable(img *image.RGBA, it CanvasItem) {
	rows := len(it.Cells)
	if rows == 0 { return }
	cols := 0
	for _, r := range it.Cells { if len(r) > cols { cols = len(r) } }
	if cols == 0 { return }
	w, h := it.W, it.H
	if w <= 0 { w = 120 }
	if h <= 0 { h = rows * 18 }
	cw, ch := w/cols, h/rows
	line := palette4[it.Color&3]
	// 网格线
	for c := 0; c <= cols; c++ { fillRect(img, it.X+c*cw, it.Y, 1, rows*ch, line) }
	for r := 0; r <= rows; r++ { fillRect(img, it.X, it.Y+r*ch, cols*cw, 1, line) }
	// 单元格文字
	for r := 0; r < rows; r++ {
		for c := 0; c < cols; c++ {
			if c >= len(it.Cells[r]) { continue }
			t := it.Cells[r][c]
			if t == "" { continue }
			face, err := faceForFont(it.Font, 12)
			if err != nil { continue }
			d := &font.Drawer{
				Dst: img, Src: image.NewUniform(line), Face: face,
			}
			penX := it.X + c*cw + 2
			baseY := it.Y + r*ch + (ch-12)/2 + face.Metrics().Ascent.Ceil()
			for _, ch := range t {
				if penX > it.X+(c+1)*cw-2 { break }
				d.Dot = fixed.P(penX, baseY)
				d.DrawString(string(ch))
				adv, ok := face.GlyphAdvance(ch)
				if !ok { adv = fixed.I(12) }
				penX += adv.Round()
			}
			face.Close()
		}
	}
}

// 列表：每行一个勾选框 + 文字
func drawList(img *image.RGBA, it CanvasItem) {
	face, err := faceForFont(it.Font, 12)
	if err != nil { return }
	defer face.Close()
	col := palette4[it.Color&3]
	lineH := 16
	for i, t := range it.Items {
		y := it.Y + i*lineH
		done := i < len(it.Checks) && it.Checks[i]
		// 勾选框（8x8）
		fillRect(img, it.X, y+3, 8, 1, col)
		fillRect(img, it.X, y+10, 8, 1, col)
		fillRect(img, it.X, y+3, 1, 8, col)
		fillRect(img, it.X+7, y+3, 1, 8, col)
		if done {
			fillRect(img, it.X+2, y+6, 2, 1, col)
			fillRect(img, it.X+4, y+7, 2, 1, col)
		}
		d := &font.Drawer{Dst: img, Src: image.NewUniform(col), Face: face}
		penX := it.X + 12
		baseY := y + face.Metrics().Ascent.Ceil()
		for _, ch := range t {
			if it.W > 0 && penX > it.X+it.W-2 { break }
			d.Dot = fixed.P(penX, baseY)
			d.DrawString(string(ch))
			adv, ok := face.GlyphAdvance(ch)
			if !ok { adv = fixed.I(12) }
			penX += adv.Round()
		}
	}
}

// 二维码：真实 QR 编码，缩放到控件尺寸（像素对齐）
func drawQRCode(img *image.RGBA, it CanvasItem) {
	txt := it.Data
	if txt == "" { txt = it.Text }
	if txt == "" { txt = "InkTag" }
	qr, err := qrcode.New(txt, qrcode.Medium)
	if err != nil { return }
	bm := qr.Bitmap() // [][]bool
	n := len(bm)
	if n == 0 { return }
	size := it.W
	if size <= 0 { size = 48 }
	cell := size / (n + 2)
	if cell < 1 { cell = 1 }
	black := palette4[0]
	white := palette4[1]
	// 白色静区
	fillRect(img, it.X, it.Y, (n+2)*cell, (n+2)*cell, white)
	for r := 0; r < n; r++ {
		for c := 0; c < n; c++ {
			if bm[r][c] {
				fillRect(img, it.X+(c+1)*cell, it.Y+(r+1)*cell, cell, cell, black)
			}
		}
	}
}

// 画笔笔迹：逐点连线（1-bit 硬边）
func drawStroke(img *image.RGBA, it CanvasItem) {
	col := palette4[it.Color&3]
	th := it.Thickness
	if th < 1 { th = 2 }
	pts := it.Points
	if len(pts) == 0 { return }
	dot := func(px, py int) {
		fillRect(img, it.X+px-th/2, it.Y+py-th/2, th, th, col)
	}
	dot(pts[0][0], pts[0][1])
	for i := 1; i < len(pts); i++ {
		x0, y0 := pts[i-1][0], pts[i-1][1]
		x1, y1 := pts[i][0], pts[i][1]
		steps := absInt(x1-x0)
		if absInt(y1-y0) > steps { steps = absInt(y1-y0) }
		if steps == 0 { steps = 1 }
		for s := 0; s <= steps; s++ {
			x := x0 + (x1-x0)*s/steps
			y := y0 + (y1-y0)*s/steps
			dot(x, y)
		}
	}
}

func absInt(x int) int { if x < 0 { return -x }; return x }

/* ---------------- 图片控件 ---------------- */

// 从 data URL 或纯 base64 解码图片
func decodeImageData(data string) (image.Image, error) {
	s := data
	if i := strings.Index(s, ","); i >= 0 && strings.HasPrefix(s, "data:") { s = s[i+1:] }
	raw, err := base64.StdEncoding.DecodeString(s)
	if err != nil { return nil, err }
	im, _, err := image.Decode(bytes.NewReader(raw))
	return im, err
}

// 4 色抖动到 RGBA 画布（图片控件用）
func ditherImageToRGBA(src image.Image, w, h int, algo string, bg color.RGBA) *image.RGBA {
	dst := image.NewRGBA(image.Rect(0, 0, w, h))
	// 背景
	for y := 0; y < h; y++ { for x := 0; x < w; x++ { dst.Set(x, y, bg) } }
	// 4 色板 RGB
	pal := [4][3]float64{{0,0,0},{255,255,255},{255,255,0},{255,0,0}}
	nearest := func(r,g,b float64) int {
		best:=0; bd:=float64(1<<30)
		for i,p:=range pal{dr,dg,db:=r-p[0],g-p[1],b-p[2];d:=dr*dr+dg*dg+db*db;if d<bd{bd=d;best=i}}
		return best
	}
	// Bayer 4x4 矩阵（归一化）
	bayer := [4][4]float64{{0,8,2,10},{12,4,14,6},{3,11,1,9},{15,7,13,5}}
	// 源像素取样（contain/cover/stretch 由调用方已缩放，这里直接按 nearest 缩放）
	sb := src.Bounds(); sw,sh := sb.Dx(),sb.Dy()
	if sw==0||sh==0 { return dst }
	gray := make([]float64, w*h)
	for y:=0;y<h;y++{ for x:=0;x<w;x++{
		sx:=sb.Min.X+x*sw/w; sy:=sb.Min.Y+y*sh/h
		r,g,b,_:=src.At(sx,sy).RGBA()
		rr,gg,bb:=float64(r>>8),float64(g>>8),float64(b>>8)
		gray[y*w+x]=0.299*rr+0.587*gg+0.114*bb
	}}
	if algo=="bayer" || algo=="hybrid" {
		for y:=0;y<h;y++{ for x:=0;x<w;x++{
			idx:=y*w+x; v:=gray[idx]
			th:=(bayer[y&3][x&3]+0.5)/16*255
			if algo=="hybrid" {
				// 混合：明度用 Bayer，彩色用最近色量化
				r,g,b,_:=src.At(sb.Min.X+x*sw/w,sb.Min.Y+y*sh/h).RGBA()
				sat:=float64(max3(int(r>>8),int(g>>8),int(b>>8))-min3(int(r>>8),int(g>>8),int(b>>8)))
				if sat>40 { dst.Set(x,y,palette4[nearest(float64(r>>8),float64(g>>8),float64(b>>8))]); continue }
			}
			lv:=0; if v>th {lv=3}
			// 4 级映射
			switch {case v<64:lv=0;case v<128:lv=3;case v<192:lv=2;default:lv=1}
			dst.Set(x,y,palette4[lv])
		}}
	} else if algo=="quantize" {
		for y:=0;y<h;y++{ for x:=0;x<w;x++{
			r,g,b,_:=src.At(sb.Min.X+x*sw/w,sb.Min.Y+y*sh/h).RGBA()
			dst.Set(x,y,palette4[nearest(float64(r>>8),float64(g>>8),float64(b>>8))])
		}}
	} else { // none 原图：按最近色，但保留灰度层次感（用 4 灰阶）
		for y:=0;y<h;y++{ for x:=0;x<w;x++{
			r,g,b,_:=src.At(sb.Min.X+x*sw/w,sb.Min.Y+y*sh/h).RGBA()
			v:=0.299*float64(r>>8)+0.587*float64(g>>8)+0.114*float64(b>>8)
			lv:=0;switch{case v<64:lv=0;case v<128:lv=3;case v<192:lv=2;default:lv=1}
			dst.Set(x,y,palette4[lv])
		}}
	}
	return dst
}
func max3(a,b,c int)int{m:=a;if b>m{m=b};if c>m{m=c};return m}
func min3(a,b,c int)int{m:=a;if b<m{m=b};if c<m{m=c};return m}

func drawImageItem(img *image.RGBA, it CanvasItem) error {
	if it.Data=="" { return nil }
	src,err:=decodeImageData(it.Data);if err!=nil{return nil} // 坏图忽略，不阻断渲染
	w,h:=it.W,it.H;if w<=0||h<=0{return nil}
	bg:=palette4[0];if it.Color>=0&&it.Color<4{bg=palette4[it.Color&3]}
	part:=ditherImageToRGBA(src,w,h,it.Dither,bg)
	b:=img.Bounds()
	for y:=0;y<h;y++{for x:=0;x<w;x++{
		px,py:=it.X+x,it.Y+y
		if px>=b.Min.X&&px<b.Max.X&&py>=b.Min.Y&&py<b.Max.Y{img.Set(px,py,part.At(x,y))}
	}}
	return nil
}

/* ---------------- 设备原生控件（静态预览） ---------------- */
func drawDeviceItem(img *image.RGBA, it CanvasItem) {
	col:=palette4[it.Color&3]
	face,err:=faceForFont(it.Font,12);if err!=nil{return};defer face.Close()
	switch it.Device {
	case "clock":
		t:=it.Preview;if t==""{t="10:08"}
		if it.TwelveHr {
			// 24 -> 12 小时制 + 上午/下午
			var h int; fmt.Sscanf(t, "%d", &h)
			ap:="AM";if h>=12{ap="PM";if h>12{h-=12}};if h==0{h=12}
			t=fmt.Sprintf("%02d:%s",h,strings.Split(t,":")[1])+" "+ap
		}
		// 等比居中
		sz:=int(it.Size);if sz<12{sz=16}
		w:=lineWidth(face,t,sz)
		ox:=it.X;if it.W>w{ox=it.X+(it.W-w)/2}
		drawTextAt(img,face,t,ox,it.Y,col,sz)
	case "calendar":
		parts:=strings.Split(it.Preview,"|")
		date:="12月14日";week:="周一";lunar:="冬月初二"
		if len(parts)>=2{date=parts[0];week=parts[1]}
		if len(parts)>=3&&parts[2]!=""{lunar=parts[2]}
		w:=it.W;if w<=0{w=80};h:=it.H;if h<=0{h=24}
		if it.BandedWk { // 星期栏底色（反色块）
			fillRect(img,it.X,it.Y,w,10,palette4[0])
			// 白字在底色块上
			wf,_:=faceForFont(it.Font,10)
			if wf!=nil{drawTextAt(img,wf,week,it.X+2,it.Y, palette4[1],10);wf.Close()}
		} else {
			drawTextAt(img,face,week,it.X+2,it.Y,col,10)
		}
		// 日期（星期栏下方）
		drawTextAt(img,face,date,it.X+2,it.Y+11,col,10)
		if it.ShowLunar { drawTextAt(img,face,lunar,it.X+2,it.Y+h-10,col,8) }
		if it.GridLines { // 日期分隔线
			fillRect(img,it.X,it.Y+10,w,1,col)
			fillRect(img,it.X,it.Y+h-1,w,1,col)
		}
	case "battery":
		w:=it.W;if w<=0{w=24};h:=it.H;if h<=0{h=10}
		fillRect(img,it.X,it.Y,w-2,h,col)
		fillRect(img,it.X+w-2,it.Y+3,2,h-6,col)
		lvl:=3;if it.Preview!=""{fmt.Sscanf(it.Preview,"%d",&lvl)}
		if lvl>4{lvl=4};if lvl<0{lvl=0}
		for i:=0;i<lvl;i++{fillRect(img,it.X+2+i*(w-6)/4,it.Y+2,(w-6)/4-1,h-4,col)}
	}
}
func drawTextAt(img *image.RGBA,face font.Face,s string,x,y int,c color.RGBA,size int){
	d:=&font.Drawer{Dst:img,Src:image.NewUniform(c),Face:face,Dot:fixed.P(x,y+face.Metrics().Ascent.Ceil())}
	pen:=x
	for _,ch:=range s{d.Dot=fixed.P(pen,y+face.Metrics().Ascent.Ceil());d.DrawString(string(ch))
		adv,ok:=face.GlyphAdvance(ch);if !ok{adv=fixed.I(size)};pen+=adv.Round()}
}

/* ---------------- 天气数据控件 ---------------- */
func drawWeatherWidget(img *image.RGBA, it CanvasItem) {
	col := palette4[it.Color&3]
	// Preview 格式 "temperature|code|city"，如 "25.5|0|宜昌"
	temp, code, city := "25.5", 0, "杭州"
	if p := strings.Split(it.Preview, "|"); len(p) >= 2 {
		temp = p[0]
		fmt.Sscanf(p[1], "%d", &code)
		if len(p) >= 3 && p[2] != "" { city = p[2] }
	}
	if it.Data != "" { city = it.Data }
	size := it.Size; if size < 12 { size = 16 }
	face, err := faceForFont(it.Font, size); if err != nil { return }; defer face.Close()
	// 地点
	drawTextAt(img, face, city, it.X, it.Y, col, int(size))
	// 大温度
	tempFace, err := faceForFont(it.Font, size*2); if err == nil {
		drawTextAt(img, tempFace, temp+"°", it.X, it.Y+int(float64(size)*1.4), col, int(size*2))
		tempFace.Close()
	}
	// 天气图标 + 描述（画在右侧）
	iconX := it.X + maxInt(it.W-24, 60)
	drawWeatherIcon(img, iconX, it.Y+4, code, col)
	desc := weatherDesc(code)
	drawTextAt(img, face, desc, iconX-8, it.Y+int(float64(size)*2.2), col, int(size))
}

func drawWeatherIcon(img *image.RGBA, x, y, code int, c color.RGBA) {
	switch {
	case code == 0: // 晴：太阳（圆 + 射线）
		for a := 0; a < 8; a++ {
			rad := float64(a) * 3.14159 / 4
			x0, y0 := x+8+int(6*float64(cosApprox(rad))), y+8+int(6*float64(sinApprox(rad)))
			fillRect(img, x0, y0, 1, 1, c)
		}
		fillRect(img, x+6, y+6, 5, 5, c)
	case code <= 3: // 多云：两块云
		fillRect(img, x+2, y+10, 14, 2, c); fillRect(img, x+5, y+7, 8, 3, c)
		fillRect(img, x+9, y+5, 5, 2, c)
	case code <= 48: // 雾：横线
		for i := 0; i < 3; i++ { fillRect(img, x+2, y+5+i*4, 14, 1, c) }
	case code <= 67 || code <= 82: // 雨/阵雨：云 + 雨滴
		fillRect(img, x+2, y+4, 14, 2, c); fillRect(img, x+5, y+2, 8, 2, c)
		for i := 0; i < 4; i++ { fillRect(img, x+3+i*4, y+9, 1, 3, c) }
	case code <= 77: // 雪
		fillRect(img, x+2, y+4, 14, 2, c)
		for i := 0; i < 4; i++ { fillRect(img, x+3+i*4, y+9, 2, 1, c); fillRect(img, x+4+i*4, y+8, 1, 3, c) }
	default: // 雷暴
		fillRect(img, x+2, y+3, 14, 2, c)
		fillRect(img, x+8, y+6, 2, 3, c); fillRect(img, x+5, y+9, 4, 2, c); fillRect(img, x+4, y+11, 2, 2, c)
	}
}
func cosApprox(x float64) float64 {
	// 简化：8 方向查表
	tbl := [8]float64{1, 0.7, 0, -0.7, -1, -0.7, 0, 0.7}
	i := int(x/(3.14159/4)+0.5) % 8; if i<0 { i+=8 }; return tbl[i]
}
func sinApprox(x float64) float64 {
	tbl := [8]float64{0, 0.7, 1, 0.7, 0, -0.7, -1, -0.7}
	i := int(x/(3.14159/4)+0.5) % 8; if i<0 { i+=8 }; return tbl[i]
}
func maxInt(a, b int) int { if a>b{return a}; return b }

/* ---------------- 图槽轮播控件（配置预览） ---------------- */
func drawImageSlot(img *image.RGBA, it CanvasItem) {
	col := palette4[it.Color&3]
	w, h := it.W, it.H; if w<=0{w=60}; if h<=0{h=40}
	// 虚线边框（占位）
	for x:=0;x<w;x+=4 { fillRect(img,it.X+x,it.Y,2,1,col); fillRect(img,it.X+x,it.Y+h-1,2,1,col) }
	for y:=0;y<h;y+=4 { fillRect(img,it.X,it.Y+y,1,2,col); fillRect(img,it.X+w-1,it.Y+y,1,2,col) }
	// 槽位编号 + 轮播间隔
	slots := strings.ReplaceAll(it.Preview," ","")
	if slots==""{slots="1,2,3"}
	face,err:=faceForFont(it.Font,12);if err!=nil{return};defer face.Close()
	label := "槽 " + slots
	drawTextAt(img,face,label,it.X+3,it.Y+2,col,12)
	if it.SlotSecs>0 { drawTextAt(img,face,fmt.Sprintf("%ds",it.SlotSecs),it.X+3,it.Y+16,col,12) }
	// 下方提示（仅空间足够时）
	if h >= 52 { drawTextAt(img,face,"图槽轮播",it.X+3,it.Y+h-14,col,12) }
}

/* ---------------- 待办事项容器 ----------------
 * 官方 ink-tag 的待办是一个容器：多行，每行前有勾选框。
 * 勾选框用红色（色板 3），与文字垂直居中对齐；勾选状态逐行独立。 */
func drawTodoContainer(img *image.RGBA, it CanvasItem) error {
	rows := it.Cells
	if len(rows) == 0 {
		// 兼容旧数据：Text 按 \n 切行
		if it.Text != "" { rows = [][]string{strings.Split(it.Text, "\n")} }
		if len(rows) == 0 { return nil }
	}
	// 展平成每行文字（cells[i][0]）
	texts := make([]string, len(rows))
	for i, r := range rows {
		if len(r) > 0 { texts[i] = r[0] }
	}
	size := it.Size
	if size < 4 { size = 12 }
	if size > 300 { size = 300 }
	size = snapFontPx(it.Font, size)
	face, err := faceForFont(it.Font, size)
	if err != nil { return err }
	defer face.Close()

	box := int(size * 0.7)   // 勾选框边长
	if box < 6 { box = 6 }
	gap := int(size * 0.3) + 2
	lineH := int(float64(size) * 1.6)  // 行距（官方较宽松）
	asc := face.Metrics().Ascent.Ceil()
	checkColor := palette4[3]  // 红色勾选框（官方）
	textColor := palette4[it.Color&3]
	if it.Color == 3 { textColor = palette4[0] } // 红字时框改黑，避免混淆

	for i, txt := range texts {
		y := it.Y + i*lineH
		// 勾选框与文字垂直居中：框中心 = 文字行中心
		by := y + (lineH-box)/2
		if by < y { by = y }
		bx := it.X
		// 方框
		fillRect(img, bx, by, box, 1, checkColor)
		fillRect(img, bx, by+box-1, box, 1, checkColor)
		fillRect(img, bx, by, 1, box, checkColor)
		fillRect(img, bx+box-1, by, 1, box, checkColor)
		// 勾选（对角线勾）
		done := i < len(it.Checks) && it.Checks[i]
		if done {
			for t := 0; t < box-3; t++ {
				fillRect(img, bx+2+t, by+2+t/2, 1, 1, checkColor)
			}
			for t := 0; t < box-3; t++ {
				fillRect(img, bx+box-3-t, by+3+t/2, 1, 1, checkColor)
			}
		}
		// 文字：基线对齐到框中心附近
		baseY := by + (box+asc)/2 - 1
		penX := bx + box + gap
		d := &font.Drawer{Dst: img, Src: image.NewUniform(textColor), Face: face}
		for _, ch := range txt {
			d.Dot = fixed.P(penX, baseY)
			d.DrawString(string(ch))
			adv, ok := face.GlyphAdvance(ch); if !ok { adv = fixed.I(int(size)) }
			penX += adv.Round()
		}
	}
	return nil
}
