package ble

import (
	"context"
	"errors"
	"fmt"
	"log"
	"sync"
	"time"

	goble "github.com/go-ble/ble"
)

// 服务/特征值 UUID（对齐固件）
const (
	serviceUUID = "62750001-d828-918d-fb46-b6c11c675aec"
	cmdUUID     = "62750002-d828-918d-fb46-b6c11c675aec"
)

// connector 持有唯一共享适配器（goble.Device），负责扫描与连接多块屏。
type connector struct {
	dev goble.Device
}

// goDevice 是单块屏的连接（每屏一个独立实例）。
type goDevice struct {
	client     goble.Client
	cmdChar    *goble.Characteristic
	notifyCh   chan []byte
	mu         sync.Mutex
	connected  bool
	name, addr string
	closeOnce  sync.Once
}

// New 创建共享连接器。适配器只创建一次。
// newPlatformDevice 由 platform_linux.go 提供（go-ble 原生 HCI 后端）。
func New() (Connector, error) {
	d, err := newPlatformDevice()
	if err != nil {
		return nil, err
	}
	goble.SetDefaultDevice(d)
	return &connector{dev: d}, nil
}

// Scan 扫描前缀匹配的候选设备，按 Addr 去重，限时 15 秒。
func (c *connector) Scan(prefix string) ([]Discovered, error) {
	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()

	seen := map[string]bool{}
	var out []Discovered
	var mu sync.Mutex
	done := make(chan struct{})
	var firstFound time.Time
	go func() {
		defer close(done)
		err := c.dev.Scan(ctx, true, func(a goble.Advertisement) {
			name := a.LocalName()
			if prefix != "" && !hasPrefix(name, prefix) {
				return
			}
			addr := a.Addr().String()
			mu.Lock()
			if !seen[addr] {
				seen[addr] = true
				out = append(out, Discovered{Name: name, Addr: addr, AddrObj: a.Addr()})
				if firstFound.IsZero() {
					firstFound = time.Now()
				}
				log.Printf("[ble] found %s (%s)", name, addr)
			}
			mu.Unlock()
		})
		if err != nil && !errors.Is(err, context.Canceled) {
			log.Printf("[ble] scan: %v", err)
		}
	}()
	// 发现候选后 2 秒收尾（给第二块屏留发现窗口），整体最多 8 秒
	deadline := time.NewTimer(8 * time.Second)
	defer deadline.Stop()
	foundTick := time.NewTicker(500 * time.Millisecond)
	defer foundTick.Stop()
	for {
		select {
		case <-done:
			mu.Lock()
			defer mu.Unlock()
			return out, nil
		case <-deadline.C:
			cancel()
			<-done
			mu.Lock()
			defer mu.Unlock()
			return out, nil
		case <-foundTick.C:
			mu.Lock()
			t := firstFound
			mu.Unlock()
			if !t.IsZero() && time.Since(t) >= 2*time.Second {
				cancel()
				<-done
				mu.Lock()
				defer mu.Unlock()
				return out, nil
			}
		}
	}
	mu.Lock()
	defer mu.Unlock()
	return out, nil
}

// Connect 连接指定候选设备，返回一块屏的独立 Device。
func (c *connector) Connect(d Discovered, onDisconnect func()) (Device, error) {
	addr := d.AddrObj // 保留扫描时的地址类型（random/public），否则 Dial 会失败
	if addr == nil {
		addr = goble.NewAddr(d.Addr)
	}
	ctx, ccancel := context.WithTimeout(context.Background(), 15*time.Second)
	defer ccancel()
	client, err := c.dev.Dial(ctx, addr)
	if err != nil {
		return nil, fmt.Errorf("dial %s: %w", d.Addr, err)
	}

	// 协商 ATT MTU：固件网关用 NimBLE setMTU(247)，HELLO 报 frame_size=244。
	// go-ble 默认 TxMTU=23，超过 20 字节的写会被拒（invalid argument），
	// 导致 TRANSFER_BEGIN / TRANSFER_WRITE 失败、价签永远收不到整帧。
	if mtu, err := client.ExchangeMTU(247); err != nil {
		log.Printf("[ble] ExchangeMTU %s failed: %v (writes >20B will fail)", d.Addr, err)
	} else {
		log.Printf("[ble] MTU %s negotiated=%d", d.Addr, mtu)
	}

	profile, err := client.DiscoverProfile(true)
	if err != nil {
		client.CancelConnection()
		return nil, fmt.Errorf("discover profile: %w", err)
	}
	var cmdChar *goble.Characteristic
	for _, s := range profile.Services {
		if !goble.MustParse(serviceUUID).Equal(s.UUID) {
			continue
		}
		for _, ch := range s.Characteristics {
			if goble.MustParse(cmdUUID).Equal(ch.UUID) {
				cmdChar = ch
				break
			}
		}
	}
	if cmdChar == nil {
		client.CancelConnection()
		return nil, errors.New("command characteristic not found")
	}

	g := &goDevice{
		client: client, cmdChar: cmdChar,
		notifyCh:  make(chan []byte, 32),
		connected: true, name: d.Name, addr: d.Addr,
	}
	if err := client.Subscribe(cmdChar, false, func(req []byte) {
		if len(req) > 0 {
			select {
			case g.notifyCh <- req:
			default:
			}
		}
	}); err != nil {
		client.CancelConnection()
		return nil, fmt.Errorf("subscribe: %w", err)
	}

	go func() {
		<-client.Disconnected()
		g.mu.Lock()
		g.connected = false
		g.mu.Unlock()
		log.Printf("[ble] disconnected %s (%s)", g.name, g.addr)
		if onDisconnect != nil {
			onDisconnect()
		}
	}()

	log.Printf("[ble] connected %s (%s)", d.Name, d.Addr)
	return g, nil
}

func (c *connector) Close() { /* 共享适配器由进程生命周期管理，无需主动关闭 */ }

// Write 无响应写命令特征（对齐固件 write-without-response）
func (g *goDevice) Write(p []byte) error {
	g.mu.Lock()
	client, char, connected := g.client, g.cmdChar, g.connected
	g.mu.Unlock()
	if !connected || client == nil || char == nil {
		return errors.New("not connected")
	}
	return client.WriteCharacteristic(char, p, true)
}

func (g *goDevice) Notifications() <-chan []byte { return g.notifyCh }
func (g *goDevice) IsConnected() bool {
	g.mu.Lock()
	defer g.mu.Unlock()
	return g.connected
}
func (g *goDevice) Name() string    { g.mu.Lock(); defer g.mu.Unlock(); return g.name }
func (g *goDevice) Address() string { g.mu.Lock(); defer g.mu.Unlock(); return g.addr }
func (g *goDevice) RSSI() int {
	g.mu.Lock()
	client, connected := g.client, g.connected
	g.mu.Unlock()
	if !connected || client == nil {
		return 0
	}
	return client.ReadRSSI()
}

func (g *goDevice) Close() {
	g.closeOnce.Do(func() {
		if g.client != nil {
			g.client.ClearSubscriptions()
			g.client.CancelConnection()
		}
	})
}

func hasPrefix(s, prefix string) bool {
	return len(s) >= len(prefix) && s[:len(prefix)] == prefix
}
