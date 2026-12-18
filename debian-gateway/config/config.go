package config

import (
	"bufio"
	"os"
	"path/filepath"
	"strconv"
	"strings"
)

type Config struct {
	MQTTBroker     string
	MQTTUsername   string
	MQTTPassword   string
	MQTTClientID   string
	GWID           string
	HeartbeatSec   int
	BLENamePrefix  string
	MaxScreens     int
	RescanSec      int
	LogLevel       string
	path           string // .env 路径，用于 set_hb 持久化
}

// Load 读取二进制同目录 .env（key=value），环境变量兜底，缺项用默认值。
func Load() *Config {
	c := &Config{
		MQTTBroker:    "tcp://127.0.0.1:1883",
		MQTTClientID:  "inktag-gw001",
		GWID:          "gw001",
		HeartbeatSec:  5,
		BLENamePrefix: "IKT_",
		MaxScreens:    4,
		RescanSec:     30,
		LogLevel:      "info",
	}
	exe, err := os.Executable()
	if err == nil {
		c.path = filepath.Join(filepath.Dir(exe), ".env")
		f, err := os.Open(c.path)
		if err == nil {
			defer f.Close()
			sc := bufio.NewScanner(f)
			for sc.Scan() {
				line := strings.TrimSpace(sc.Text())
				if line == "" || strings.HasPrefix(line, "#") {
					continue
				}
				i := strings.Index(line, "=")
				if i <= 0 {
					continue
				}
				k := strings.TrimSpace(line[:i])
				v := strings.Trim(strings.TrimSpace(line[i+1:]), `"'`)
				c.apply(k, v)
			}
		}
	}
	// 环境变量兜底
	for _, kv := range [][2]string{
		{"MQTT_BROKER", c.MQTTBroker}, {"MQTT_USERNAME", c.MQTTUsername},
		{"MQTT_PASSWORD", c.MQTTPassword}, {"MQTT_CLIENT_ID", c.MQTTClientID},
		{"GW_ID", c.GWID}, {"BLE_NAME_PREFIX", c.BLENamePrefix},
	} {
		if v := os.Getenv(kv[0]); v != "" {
			c.apply(kv[0], v)
		}
	}
	return c
}

func (c *Config) apply(k, v string) {
	switch k {
	case "MQTT_BROKER":
		c.MQTTBroker = v
	case "MQTT_USERNAME":
		c.MQTTUsername = v
	case "MQTT_PASSWORD":
		c.MQTTPassword = v
	case "MQTT_CLIENT_ID":
		c.MQTTClientID = v
	case "GW_ID":
		c.GWID = v
	case "HEARTBEAT_SEC":
		if n, err := strconv.Atoi(v); err == nil {
			c.HeartbeatSec = clampHB(n)
		}
	case "BLE_NAME_PREFIX":
		c.BLENamePrefix = v
	case "MAX_SCREENS":
		if n, err := strconv.Atoi(v); err == nil && n > 0 { c.MaxScreens = n }
	case "RESCAN_SEC":
		if n, err := strconv.Atoi(v); err == nil && n > 0 { c.RescanSec = n }
	case "LOG_LEVEL":
		c.LogLevel = v
	}
}

func clampHB(n int) int {
	if n < 2 {
		return 2
	}
	if n > 55 {
		return 55
	}
	return n
}

// SetHeartbeat 更新并持久化心跳到 .env（替代固件 Flash 存储）
func (c *Config) SetHeartbeat(sec int) {
	c.HeartbeatSec = clampHB(sec)
	if c.path == "" {
		return
	}
	data, err := os.ReadFile(c.path)
	if err != nil {
		return
	}
	lines := strings.Split(string(data), "\n")
	found := false
	for i, ln := range lines {
		if strings.HasPrefix(strings.TrimSpace(ln), "HEARTBEAT_SEC=") {
			lines[i] = "HEARTBEAT_SEC=" + strconv.Itoa(c.HeartbeatSec)
			found = true
			break
		}
	}
	if !found {
		lines = append(lines, "HEARTBEAT_SEC="+strconv.Itoa(c.HeartbeatSec))
	}
	os.WriteFile(c.path, []byte(strings.Join(lines, "\n")), 0644)
}
