package main

import (
	"log"
	"os"
	"os/signal"
	"sync"
	"syscall"
	"time"

	"inktag-gateway/ble"
	"inktag-gateway/config"
	"inktag-gateway/mqtt"
	"inktag-gateway/protocol"
)

// Screen 一块已连接的墨水屏（每屏独立 device + protocol）
type Screen struct {
	id    string // = mac（或 name 兜底）
	name  string
	mac   string
	dev   ble.Device
	proto *protocol.Protocol
	w, h  int
	rssi  int // 连接信号强度 dBm
}

var (
	cfg       *config.Config
	connector ble.Connector
	screens   = map[string]*Screen{}
	screenMu  sync.RWMutex
	pending   = map[string]bool{} // 正在连接中的 id，防重复 Dial
	defaultID string              // 首个成功屏，空 dev 时兜底
	ready     chan struct{}
	readyOnce sync.Once
	discCh    chan struct{} // 断线信号（缓冲合并）
)

func main() {
	log.SetFlags(log.LstdFlags | log.Lshortfile)
	cfg = config.Load()
	ready = make(chan struct{})
	discCh = make(chan struct{}, 1)
	log.Printf("[main] broker=%s gw=%s prefix=%q hb=%ds maxScreens=%d rescan=%ds",
		cfg.MQTTBroker, cfg.GWID, cfg.BLENamePrefix, cfg.HeartbeatSec, cfg.MaxScreens, cfg.RescanSec)

	// 事件驱动的连接管理（扫描→连接多屏→断线/定时重扫）
	go connectionLoop()

	// MQTT 客户端
	handler := &commandHandler{}
	client := mqtt.New(cfg.MQTTBroker, cfg.MQTTUsername, cfg.MQTTPassword,
		cfg.MQTTClientID, cfg.GWID, handler)
	handler.client = client
	if err := client.Connect(); err != nil {
		log.Fatalf("[main] MQTT connect: %v", err)
	}

	select {
	case <-ready:
		log.Printf("[main] BLE ready, serving commands")
	case <-time.After(20 * time.Second):
		log.Printf("[main] BLE not ready yet, starting command loop anyway")
	}

	sigCh := make(chan os.Signal, 1)
	signal.Notify(sigCh, syscall.SIGINT, syscall.SIGTERM)
	go func() {
		<-sigCh
		log.Printf("[main] shutdown")
		client.Close()
		screenMu.RLock()
		for _, s := range screens {
			s.dev.Close()
		}
		screenMu.RUnlock()
		os.Exit(0)
	}()

	client.Run(cfg.HeartbeatSec)
}

// connectionLoop 事件驱动：周期重扫 + 断线触发重扫
func connectionLoop() {
	// 初始化共享适配器
	for {
		c, err := ble.New()
		if err != nil {
			log.Printf("[ble] init: %v, retry in 3s", err)
			time.Sleep(3 * time.Second)
			continue
		}
		connector = c
		break
	}

	ticker := time.NewTicker(time.Duration(cfg.RescanSec) * time.Second)
	defer ticker.Stop()
	rescan() // 首次立即扫描
	for {
		select {
		case <-discCh:
			time.Sleep(500 * time.Millisecond)
			rescan()
		case <-ticker.C:
			rescan()
		}
	}
}

// rescan 扫描候选并把未连接的屏接入
func rescan() {
	cands, err := connector.Scan(cfg.BLENamePrefix)
	if err != nil {
		log.Printf("[ble] scan: %v", err)
		return
	}
	for _, d := range cands {
		id := d.Addr
		screenMu.Lock()
		_, exists := screens[id]
		isPending := pending[id]
		count := len(screens) + len(pending)
		if !exists && !isPending && count < cfg.MaxScreens {
			pending[id] = true
		} else {
			screenMu.Unlock()
			continue
		}
		screenMu.Unlock()

		// 连接 + 协议握手（在 pending 占位下执行，防重复）
		dev, err := connector.Connect(d, func() { onDisconnect(id) })
		if err != nil {
			log.Printf("[ble] connect %s: %v", d.Name, err)
			screenMu.Lock()
			delete(pending, id)
			screenMu.Unlock()
			continue
		}
		p := protocol.New(dev)
		p.SetMAC(dev.Address())
		if err := p.Start(); err != nil {
			log.Printf("[ble] protocol start %s: %v", d.Name, err)
			dev.Close()
			screenMu.Lock()
			delete(pending, id)
			screenMu.Unlock()
			continue
		}
		w, h := p.CanvasWH()
		s := &Screen{id: id, name: dev.Name(), mac: dev.Address(), dev: dev, proto: p, w: w, h: h}

		screenMu.Lock()
		delete(pending, id)
		screens[id] = s
		if defaultID == "" {
			defaultID = id
		}
		screenMu.Unlock()
		readyOnce.Do(func() { close(ready) })
		log.Printf("[ble] registered screen %s (%s) %dx%d", s.name, s.mac, w, h)
	}
}

func onDisconnect(id string) {
	screenMu.Lock()
	if s, ok := screens[id]; ok {
		s.dev.Close()
		delete(screens, id)
		if defaultID == id {
			defaultID = ""
			for k := range screens {
				defaultID = k
				break
			}
		}
	}
	delete(pending, id)
	screenMu.Unlock()
	log.Printf("[ble] screen %s removed, will rescan", id)
	select {
	case discCh <- struct{}{}:
	default:
	}
}

// pickScreen 按目标 dev 选屏；dev 空时用默认屏（兼容旧命令）
func pickScreen(dev string) *Screen {
	screenMu.RLock()
	defer screenMu.RUnlock()
	if dev == "" {
		if s, ok := screens[defaultID]; ok {
			return s
		}
		// 默认屏失效时兜底任意一块
		for _, s := range screens {
			return s
		}
		return nil
	}
	if s, ok := screens[dev]; ok {
		return s
	} // 按 mac
	for _, s := range screens { // 按 name
		if s.name == dev {
			return s
		}
	}
	return nil
}

// commandHandler 实现 mqtt.Handler
type commandHandler struct {
	client   *mqtt.Client
	mu       sync.Mutex // 串行化命令与遥测采集，避免与在途 BLE 事务竞争
	lastTele time.Time
}

const telemetryInterval = 30 * time.Second

func (h *commandHandler) OnCommand(cmd mqtt.Command) bool {
	// 与心跳遥测采集互斥：所有 BLE 命令都在同一把锁内串行执行，
	// 避免 worker 命令与 heartbeat 的 RefreshStatus 争用同一 tx。
	h.mu.Lock()
	defer h.mu.Unlock()

	s := pickScreen(cmd.Dev)
	if s == nil {
		log.Printf("[cmd] target screen not found: %q", cmd.Dev)
		return false
	}
	p := s.proto
	switch cmd.Cmd {
	case "refresh", "set_mode":
		if err := p.SetDisplayMode(protocol.DisplayCalendar); err != nil {
			log.Printf("[cmd] refresh failed: %v", err)
			return false
		}
		p.SetContent("calendar")
	case "clear":
		if err := p.SetDisplayMode(protocol.DisplayClear); err != nil {
			log.Printf("[cmd] clear failed: %v", err)
			return false
		}
		p.SetContent("clear")
	case "img_b":
		p.ImageBegin(cmd.Content) // content 存在该屏 Protocol 中
	case "img_c":
		data, err := protocol.DecodeBase64(cmd.Data)
		if err != nil {
			log.Printf("[cmd] img_c decode failed: %v", err)
			return false
		}
		if err := p.ImageAppend(data); err != nil {
			log.Printf("[cmd] img_c append failed: %v", err)
			return false
		}
	case "img_e":
		if err := p.ImageEnd(); err != nil {
			log.Printf("[cmd] img_e failed: %v", err)
			return false
		}
	case "set_hb":
		cfg.SetHeartbeat(cmd.Sec)
		log.Printf("[cmd] heartbeat=%d saved", cfg.HeartbeatSec)
	case "list":
		// 无需操作，worker 会回 status
	default:
		log.Printf("[cmd] unknown: %s", cmd.Cmd)
		return false
	}
	return true
}

// refreshTelemetry 采集各屏电量/信号（30s 节流）。必须在 h.mu 内调用，
// 保证与 OnCommand 串行，不与在途 BLE 停等事务竞争。
func (h *commandHandler) refreshTelemetry() {
	if time.Since(h.lastTele) < telemetryInterval {
		return
	}
	h.lastTele = time.Now()
	screenMu.RLock()
	defer screenMu.RUnlock()
	for _, s := range screens {
		if s.proto != nil {
			if err := s.proto.RefreshStatus(); err != nil {
				log.Printf("[tele] %s battery: %v", s.id, err)
			}
		}
		if s.dev != nil {
			s.rssi = s.dev.RSSI()
		}
	}
}

// Devices 上报全部已连接屏（含尺寸/内容/电量/信号）
func (h *commandHandler) Devices() []mqtt.Device {
	h.mu.Lock()
	h.refreshTelemetry()
	h.mu.Unlock()

	screenMu.RLock()
	defer screenMu.RUnlock()
	out := make([]mqtt.Device, 0, len(screens))
	for _, s := range screens {
		name := s.name
		content, mv, pct := "none", uint16(0), -1
		if p := s.proto; p != nil {
			if p.Name() != "" {
				name = p.Name()
			}
			content = p.Content()
			mv, pct = p.BatteryMv(), p.BatteryPct()
		}
		out = append(out, mqtt.Device{
			Name: name, Mac: s.mac, W: s.w, H: s.h,
			Content: content, BatteryMv: mv, BatteryPct: pct, RSSI: s.rssi,
		})
	}
	return out
}
