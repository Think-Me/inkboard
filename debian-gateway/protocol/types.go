package protocol

// ink-tag V2 命令 opcode（对齐 ink_protocol.h）
const (
	CmdHello             = 0x01
	CmdGetCapabilities   = 0x02
	CmdGetDeviceInfo     = 0x03
	CmdGetStatus         = 0x04
	CmdGetTime           = 0x05
	CmdSetTime           = 0x06
	CmdGetScreenProfile  = 0x07
	CmdSetScreenProfile  = 0x08
	CmdSetDisplayMode    = 0x09
	CmdDisplayAction     = 0x0A
	CmdCancel            = 0x0B
	CmdGetSettings       = 0x0C
	CmdSetSettings       = 0x0D
	CmdTransferBegin     = 0x10
	CmdTransferWrite     = 0x11
	CmdTransferCommit    = 0x12
	CmdTransferAbort     = 0x13
	CmdGetTransferStatus = 0x14
)

const (
	DisplayCalendar = 0x01
	DisplayClear    = 0x03
	Format2BPP      = 3 // TRANSFER_INDEXED_2BPP
)

const respBufMax = 512

type Response struct {
	Status  uint8
	Payload []byte
}

type Screen struct {
	W, H         int
	VX, VY       int
	VW, VH       int
	Color        uint8
	Transform    uint8
}

// writer 是协议层依赖的最小 BLE 接口
type writer interface {
	Write(p []byte) error
	Notifications() <-chan []byte
}
