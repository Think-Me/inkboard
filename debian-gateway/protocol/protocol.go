package protocol

import (
	"encoding/base64"
	"encoding/binary"
	"errors"
	"fmt"
	"log"
	"sync"
	"time"

	"inktag-gateway/render"
)

// Protocol 实现 ink-tag V2 协议。所有方法由单 worker 串行调用，保证同一时刻
// 只有一个在途事务（与固件全局 tx/信号量语义一致）。
type Protocol struct {
	dev writer

	mu       sync.Mutex
	tx       uint8
	pending  map[uint8]chan Response
	screen   Screen
	name     string
	mac      string
	frameSize    uint16
	writePayload uint16

	// 图片接收缓冲
	canvas  []byte
	rxLen   int
	content string

	// 设备遥测（_GET_STATUS 电压 + 电量）
	batteryMv  uint16
	batteryPct int
}

func New(dev writer) *Protocol {
	p := &Protocol{
		dev: dev, pending: map[uint8]chan Response{},
		writePayload: 20, content: "none", batteryPct: -1,
	}
	go p.notifyLoop()
	return p
}

// notifyLoop 常驻读取 BLE notify，按 tx 唤醒停等
func (p *Protocol) notifyLoop() {
	for data := range p.dev.Notifications() {
		p.onNotify(data)
	}
}

func (p *Protocol) onNotify(data []byte) {
	if len(data) < 3 {
		return
	}
	opcode, tx, status := data[0], data[1], data[2]
	if opcode >= 0xE0 {
		if len(data) >= 5 {
			log.Printf("[ink] EVT op=0x%02x status=0x%02x origin=0x%02x tx=%d", opcode, status, data[3], data[4])
		}
		return
	}
	p.mu.Lock()
	ch := p.pending[tx]
	delete(p.pending, tx)
	p.mu.Unlock()
	if ch != nil {
		pl := len(data) - 3
		if pl > respBufMax {
			pl = respBufMax
		}
		r := Response{Status: status, Payload: append([]byte(nil), data[3:3+pl]...)}
		select {
		case ch <- r:
		default:
		}
	}
}

// nextTx 分配事务号（跳过 0）
func (p *Protocol) nextTx() uint8 {
	p.tx++
	if p.tx == 0 {
		p.tx = 1
	}
	return p.tx
}

// Command 发命令并停等响应
func (p *Protocol) Command(opcode uint8, payload []byte, timeout time.Duration) (Response, error) {
	if len(payload) > respBufMax {
		return Response{}, errors.New("payload too large")
	}
	tx := p.nextTx()
	frame := make([]byte, 3+len(payload))
	frame[0] = opcode
	frame[1] = tx
	frame[2] = 0x10 // FRAME_TAG
	copy(frame[3:], payload)

	ch := make(chan Response, 1)
	p.mu.Lock()
	p.pending[tx] = ch
	p.mu.Unlock()

	if err := p.dev.Write(frame); err != nil {
		p.mu.Lock()
		delete(p.pending, tx)
		p.mu.Unlock()
		return Response{}, fmt.Errorf("write op=0x%02x: %w", opcode, err)
	}

	select {
	case r := <-ch:
		if r.Status != 0 {
			return r, fmt.Errorf("op=0x%02x status=%d", opcode, r.Status)
		}
		return r, nil
	case <-time.After(timeout):
		p.mu.Lock()
		delete(p.pending, tx)
		p.mu.Unlock()
		return Response{}, fmt.Errorf("op=0x%02x timeout", opcode)
	}
}

// commandTx 用指定 tx 发命令（传输状态机 BEGIN/WRITE/COMMIT 共用 tx）
func (p *Protocol) commandTx(opcode uint8, payload []byte, tx uint8, timeout time.Duration) (Response, error) {
	if len(payload) > respBufMax+300 {
		return Response{}, errors.New("payload too large")
	}
	frame := make([]byte, 3+len(payload))
	frame[0] = opcode
	frame[1] = tx
	frame[2] = 0x10
	copy(frame[3:], payload)

	ch := make(chan Response, 1)
	p.mu.Lock()
	p.pending[tx] = ch
	p.mu.Unlock()

	if err := p.dev.Write(frame); err != nil {
		p.mu.Lock()
		delete(p.pending, tx)
		p.mu.Unlock()
		return Response{}, err
	}
	select {
	case r := <-ch:
		if r.Status != 0 {
			return r, fmt.Errorf("op=0x%02x status=%d", opcode, r.Status)
		}
		return r, nil
	case <-time.After(timeout):
		p.mu.Lock()
		delete(p.pending, tx)
		p.mu.Unlock()
		return Response{}, fmt.Errorf("op=0x%02x timeout", opcode)
	}
}

// Start HELLO 握手 + 读设备信息 + 屏参（连接后调用一次）
func (p *Protocol) Start() error {
	log.Printf("[ink] Start: sending HELLO")
	r, err := p.Command(CmdHello, nil, 5*time.Second)
	if err != nil {
		return fmt.Errorf("HELLO: %w", err)
	}
	log.Printf("[ink] Start: HELLO ok, payload=%x", r.Payload)
	if len(r.Payload) >= 6 {
		p.frameSize = le16(r.Payload[2], r.Payload[3])
		p.writePayload = le16(r.Payload[4], r.Payload[5])
		if p.writePayload < 20 {
			p.writePayload = 20
		}
	}
	log.Printf("[ink] HELLO frame_size=%d write_payload=%d", p.frameSize, p.writePayload)

	if r, err = p.Command(CmdGetDeviceInfo, nil, 5*time.Second); err == nil {
		p.parseDeviceInfo(r.Payload)
		log.Printf("[ink] Start: device name=%q", p.name)
	} else {
		log.Printf("[ink] Start: GET_DEVICE_INFO failed: %v (non-fatal)", err)
	}
	if r, err = p.Command(CmdGetScreenProfile, nil, 5*time.Second); err != nil {
		return fmt.Errorf("GET_SCREEN_PROFILE: %w", err)
	}
	p.parseScreenProfile(r.Payload)
	log.Printf("[ink] screen %dx%d visible %dx%d @(%d,%d) color=%d transform=%d",
		p.screen.W, p.screen.H, p.screen.VW, p.screen.VH,
		p.screen.VX, p.screen.VY, p.screen.Color, p.screen.Transform)
	// 读取电量（非致命：失败不影响刷屏）
	if err := p.RefreshStatus(); err != nil {
		log.Printf("[ink] GET_STATUS failed: %v", err)
	} else {
		log.Printf("[ink] battery=%dmV %d%%", p.batteryMv, p.batteryPct)
	}
	return nil
}

func (p *Protocol) parseDeviceInfo(b []byte) {
	if len(b) < 23 || b[0] != 1 {
		return
	}
	boardLen, nameLen := int(b[1]), int(b[2])
	if boardLen > 31 { boardLen = 31 }
	if nameLen > 31 { nameLen = 31 }
	if 23+boardLen+nameLen <= len(b) {
		p.name = string(b[23+boardLen : 23+boardLen+nameLen])
	}
	_ = le32(b[11], b[12], b[13], b[14]) // app version (log only)
	log.Printf("[ink] device name=%q", p.name)
}

func (p *Protocol) parseScreenProfile(b []byte) {
	if len(b) < 17 {
		return
	}
	p.screen.W = int(le16(b[5], b[6]))
	p.screen.H = int(le16(b[7], b[8]))
	p.screen.VX = int(le16(b[9], b[10]))
	p.screen.VY = int(le16(b[11], b[12]))
	p.screen.VW = int(le16(b[13], b[14]))
	p.screen.VH = int(le16(b[15], b[16]))
	p.screen.Color = b[3]
	p.screen.Transform = b[4] & 0x0F
}

func (p *Protocol) SetMAC(mac string)  { p.mac = mac }
func (p *Protocol) Name() string       { return p.name }
func (p *Protocol) MAC() string        { return p.mac }
func (p *Protocol) Screen() Screen     { return p.screen }
func (p *Protocol) Content() string    { return p.content }
func (p *Protocol) SetContent(s string) { p.content = s }
func (p *Protocol) BatteryMv() uint16  { return p.batteryMv }
func (p *Protocol) BatteryPct() int    { return p.batteryPct }

// RefreshStatus 读取墨水屏电压（GET_STATUS 0x04），缓存到 Protocol。
// 响应 payload: [0]=版本, [2]=flags(bit0x04=电压有效), [8:10]=电压mV(LE)
func (p *Protocol) RefreshStatus() error {
	r, err := p.Command(CmdGetStatus, nil, 5*time.Second)
	if err != nil {
		return err
	}
	if len(r.Payload) < 10 || r.Payload[0] != 1 {
		return errors.New("bad GET_STATUS payload")
	}
	if r.Payload[2]&0x04 == 0 {
		return errors.New("voltage flag not set")
	}
	mv := binary.LittleEndian.Uint16(r.Payload[8:10])
	if mv < 1500 || mv > 6000 {
		return fmt.Errorf("voltage out of range: %d", mv)
	}
	p.batteryMv = mv
	p.batteryPct = VoltageToPercent(mv)
	return nil
}

// CanvasWH 返回逻辑画布宽高（HELLO 后可用，供上报屏幕尺寸）
func (p *Protocol) CanvasWH() (int, int) {
	return render.CanvasSize(p.screen.VW, p.screen.VH, p.screen.Transform)
}

// ImageBegin 开始接收一帧
func (p *Protocol) ImageBegin(content string) {
	cw, ch := render.CanvasSize(p.screen.VW, p.screen.VH, p.screen.Transform)
	p.canvas = make([]byte, (cw*ch+3)/4)
	p.rxLen = 0
	if content == "" { content = "image" }
	p.content = content
}

// ImageAppend 追加分片
func (p *Protocol) ImageAppend(data []byte) error {
	if p.canvas == nil {
		return errors.New("no image begun")
	}
	if p.rxLen+len(data) > len(p.canvas) {
		return errors.New("image overflow")
	}
	copy(p.canvas[p.rxLen:], data)
	p.rxLen += len(data)
	return nil
}

// ImageEnd 校验并传输
func (p *Protocol) ImageEnd() error {
	if p.canvas == nil {
		return errors.New("no image begun")
	}
	if p.rxLen != len(p.canvas) {
		return fmt.Errorf("image size mismatch %d != %d", p.rxLen, len(p.canvas))
	}
	cw, ch := render.CanvasSize(p.screen.VW, p.screen.VH, p.screen.Transform)
	full := make([]byte, (p.screen.W*p.screen.H+3)/4)
	render.Transform(p.canvas, cw, ch, full, p.screen.W, p.screen.H,
		p.screen.VW, p.screen.VH, p.screen.VX, p.screen.VY, p.screen.Transform)
	return p.transferDirectFrame(full)
}

// SetDisplayMode 切原生模式（先校时再切）
func (p *Protocol) SetDisplayMode(mode uint8) error {
	if _, err := p.Command(CmdSetTime, deviceTimePayload(), 10*time.Second); err != nil {
		log.Printf("[ink] SET_TIME failed: %v", err)
	}
	_, err := p.Command(CmdSetDisplayMode, []byte{mode}, 10*time.Second)
	return err
}

// transferDirectFrame BEGIN/WRITE/COMMIT，整次传输共用一个 tx
func (p *Protocol) transferDirectFrame(img []byte) error {
	tx := p.nextTx()
	total := uint32(len(img))
	crc := crc32IEEE(img)

	desc := make([]byte, 20)
	desc[0] = 0x01 // DIRECT_FRAME
	desc[1] = Format2BPP
	desc[2] = 1 // num planes
	desc[3] = 0
	put32(desc[4:8], total)
	put32(desc[8:12], crc)
	put32(desc[12:16], total) // plane_len[0] == total

	r, err := p.commandTx(CmdTransferBegin, desc, tx, 30*time.Second)
	if err != nil {
		return fmt.Errorf("TRANSFER_BEGIN: %w", err)
	}
	chunk := p.writePayload
	if len(r.Payload) >= 4 {
		if dc := le16(r.Payload[2], r.Payload[3]); dc != 0 && dc < chunk {
			chunk = dc
		}
	}
	if chunk < 20 {
		chunk = 20
	}
	log.Printf("[ink] transfer total=%d chunk=%d", total, chunk)

	dataLen := int(chunk) - 4
	for off := uint32(0); off < total; {
		remaining := int(total - off)
		n := remaining
		if n > dataLen { n = dataLen }
		payload := make([]byte, 4+n)
		put32(payload[0:4], off)
		copy(payload[4:], img[off:uint32(off)+uint32(n)])
		if _, err := p.commandTx(CmdTransferWrite, payload, tx, 15*time.Second); err != nil {
			p.commandTx(CmdTransferAbort, nil, tx, 5*time.Second)
			return fmt.Errorf("TRANSFER_WRITE @%d: %w", off, err)
		}
		off += uint32(n)
	}
	if _, err := p.commandTx(CmdTransferCommit, nil, tx, 60*time.Second); err != nil {
		return fmt.Errorf("TRANSFER_COMMIT: %w", err)
	}
	log.Printf("[ink] image displayed OK")
	return nil
}

// DecodeBase64 供 MQTT img_c 使用
func DecodeBase64(s string) ([]byte, error) {
	return base64.StdEncoding.DecodeString(s)
}

// ---- 小工具 ----
func le16(a, b byte) uint16 { return uint16(a) | uint16(b)<<8 }
func le32(a, b, c, d byte) uint32 {
	return uint32(a) | uint32(b)<<8 | uint32(c)<<16 | uint32(d)<<24
}
func put32(dst []byte, v uint32) {
	dst[0] = byte(v); dst[1] = byte(v >> 8); dst[2] = byte(v >> 16); dst[3] = byte(v >> 24)
}

func deviceTimePayload() []byte {
	p := make([]byte, 7)
	sec := uint32(time.Now().Unix())
	put32(p[0:4], sec)
	put16(p[4:6], 480) // UTC+8
	p[6] = 1           // 周一
	return p
}
func put16(dst []byte, v uint16) { dst[0] = byte(v); dst[1] = byte(v >> 8) }
