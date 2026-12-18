package ble

import goble "github.com/go-ble/ble"

// Discovered 扫描到的候选设备
type Discovered struct {
	Name    string
	Addr    string     // 字符串形式（用于 id/去重/上报）
	AddrObj goble.Addr // 原始地址对象（保留 random/public 类型，供 Dial 使用）
}

// Device 是协议层依赖的 BLE 抽象（每块屏一个独立实例）。
type Device interface {
	Write(p []byte) error         // 无响应写命令特征
	Notifications() <-chan []byte // notify 数据流
	IsConnected() bool
	Name() string
	Address() string
	RSSI() int // 连接信号强度 dBm（0=未知）
	Close()
}

// Connector 持有唯一共享适配器，负责扫描与连接多块屏。
type Connector interface {
	Scan(prefix string) ([]Discovered, error)                  // 扫描前缀匹配的候选（按 Addr 去重）
	Connect(d Discovered, onDisconnect func()) (Device, error) // 连接指定设备
	Close()
}
