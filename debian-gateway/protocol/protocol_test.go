package protocol

import (
	"bytes"
	"encoding/binary"
	"testing"
	"time"
)

// mockDev 模拟 BLE：记录写帧，按 opcode 自动回响应
type mockDev struct {
	writes   [][]byte
	notifyCh chan []byte
	onWrite  func(frame []byte)
}

func newMockDev() *mockDev { return &mockDev{notifyCh: make(chan []byte, 64)} }
func (m *mockDev) Write(p []byte) error {
	m.writes = append(m.writes, append([]byte(nil), p...))
	if m.onWrite != nil {
		m.onWrite(p)
	}
	return nil
}
func (m *mockDev) Notifications() <-chan []byte { return m.notifyCh }

func ack(op, tx byte, payload []byte) []byte {
	f := append([]byte{op, tx, 0}, payload...)
	return f
}

func TestCRC32(t *testing.T) {
	if got := crc32IEEE([]byte("123456789")); got != 0xCBF43926 {
		t.Fatalf("crc32 = %08x want CBF43926", got)
	}
}

// 测试 HELLO + 屏参解析 + 一次完整图片传输
func TestStartAndTransfer(t *testing.T) {
	dev := newMockDev()
	p := New(dev)

	// 屏参响应：w=250 h=122 vw=250 vh=122 transform=0 color=2
	screenPayload := make([]byte, 17)
	screenPayload[3] = 2
	binary.LittleEndian.PutUint16(screenPayload[5:7], 250)
	binary.LittleEndian.PutUint16(screenPayload[7:9], 122)
	binary.LittleEndian.PutUint16(screenPayload[13:15], 250)
	binary.LittleEndian.PutUint16(screenPayload[15:17], 122)

	// HELLO 响应：frame_size=244 write_payload=237 (payload[2:6])
	helloPayload := []byte{0, 0, 244, 0, 237, 0}

	dev.onWrite = func(frame []byte) {
		op, tx := frame[0], frame[1]
		switch op {
		case CmdHello:
			dev.notifyCh <- ack(op, tx, helloPayload)
		case CmdGetDeviceInfo:
			dev.notifyCh <- ack(op, tx, make([]byte, 23))
		case CmdGetScreenProfile:
			dev.notifyCh <- ack(op, tx, screenPayload)
		case CmdTransferBegin:
			// 回 device_chunk=64
			dev.notifyCh <- ack(op, tx, []byte{0, 0, 64, 0})
		case CmdTransferWrite:
			dev.notifyCh <- ack(op, tx, nil)
		case CmdTransferCommit:
			dev.notifyCh <- ack(op, tx, nil)
		case CmdSetTime, CmdSetDisplayMode:
			dev.notifyCh <- ack(op, tx, nil)
		}
	}

	if err := p.Start(); err != nil {
		t.Fatalf("Start: %v", err)
	}
	if p.screen.W != 250 || p.screen.H != 122 || p.writePayload != 237 {
		t.Fatalf("screen=%+v writePayload=%d", p.screen, p.writePayload)
	}

	// 构造一张满画布（250*122/4 = 7625 字节）
	p.ImageBegin("canvas")
	if p.canvas == nil || len(p.canvas) != (250*122+3)/4 {
		t.Fatalf("canvas size = %d", len(p.canvas))
	}
	if err := p.ImageAppend(bytes.Repeat([]byte{0x55}, len(p.canvas))); err != nil {
		t.Fatalf("append: %v", err)
	}
	if err := p.ImageEnd(); err != nil {
		t.Fatalf("ImageEnd: %v", err)
	}

	// 校验：有 BEGIN / WRITE / COMMIT，且共用同一 tx
	var beginTx, commitTx byte
	var writeCount int
	for _, f := range dev.writes {
		switch f[0] {
		case CmdTransferBegin:
			beginTx = f[1]
			if len(f) != 23 { t.Fatalf("begin frame len=%d want 23", len(f)) }
		case CmdTransferWrite:
			writeCount++
			if f[1] != beginTx { t.Fatalf("write tx=%d != begin tx=%d", f[1], beginTx) }
		case CmdTransferCommit:
			commitTx = f[1]
		}
	}
	if beginTx == 0 || commitTx != beginTx || writeCount == 0 {
		t.Fatalf("begin=%d commit=%d writes=%d", beginTx, commitTx, writeCount)
	}
}

func TestCommandTimeout(t *testing.T) {
	dev := newMockDev()
	p := New(dev)
	// onWrite 不回响应
	_, err := p.Command(CmdHello, nil, 50*time.Millisecond)
	if err == nil {
		t.Fatal("expected timeout")
	}
}

func TestVoltageToPercent(t *testing.T) {
	cases := []struct{ mv uint16; want int }{
		{1000, -1}, {1500, 0}, {3000, 0}, {3850, 62}, {4200, 100}, {6000, 100},
	}
	for _, c := range cases {
		if got := VoltageToPercent(c.mv); got != c.want {
			t.Fatalf("VoltageToPercent(%d)=%d want %d", c.mv, got, c.want)
		}
	}
}

func TestRefreshStatus(t *testing.T) {
	dev := newMockDev()
	p := New(dev)

	dev.onWrite = func(frame []byte) {
		op, tx := frame[0], frame[1]
		switch op {
		case CmdGetStatus:
			// payload: [0]=1, [2]=0x04(电压有效), [8:10]=3850 LE
			pl := make([]byte, 10)
			pl[0] = 1
			pl[2] = 0x04
			pl[8], pl[9] = 3850&0xFF, (3850>>8)&0xFF
			dev.notifyCh <- ack(op, tx, pl)
		}
	}
	if err := p.RefreshStatus(); err != nil { t.Fatalf("RefreshStatus: %v", err) }
	if p.BatteryMv() != 3850 || p.BatteryPct() != 62 {
		t.Fatalf("battery=%dmv %d%%", p.BatteryMv(), p.BatteryPct())
	}
}

func TestRefreshStatusNoVoltageFlag(t *testing.T) {
	dev := newMockDev()
	p := New(dev)
	dev.onWrite = func(frame []byte) {
		pl := make([]byte, 10)
		pl[0] = 1
		pl[2] = 0 // 无电压有效标志
		dev.notifyCh <- ack(frame[0], frame[1], pl)
	}
	if err := p.RefreshStatus(); err == nil { t.Fatal("expected error when voltage flag unset") }
}
