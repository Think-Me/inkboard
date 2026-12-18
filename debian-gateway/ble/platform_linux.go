//go:build linux

package ble

import (
	goble "github.com/go-ble/ble"
	"github.com/go-ble/ble/linux"
	"github.com/go-ble/ble/linux/hci/cmd"
)

// newPlatformDevice 在 Linux 上用 go-ble 原生 HCI 后端。
// 注意：原生 HCI 会独占 hci0，需先停掉 bluetoothd（见 README）。
func newPlatformDevice() (goble.Device, error) {
	// 被动扫描 + 较大扫描间隔：降低廉价 USB dongle（如 RTL8761BU）负载，
	// 避免 active scan 高频扫描请求触发 dongle 固件超时/USB 复位。
	passiveScan := func(opt goble.DeviceOption) error {
		return opt.SetScanParams(cmd.LESetScanParameters{
			LEScanType:           0x00,   // passive
			LEScanInterval:       0x0010, // 10ms
			LEScanWindow:         0x0010, // 10ms（占空比 100%，但被动不发包）
			OwnAddressType:       0x00,
			ScanningFilterPolicy: 0x00,
		})
	}
	return linux.NewDeviceWithName("InkTagGW", passiveScan)
}
