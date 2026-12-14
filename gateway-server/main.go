package main

import (
	"bufio"
	"embed"
	"encoding/base64"
	"encoding/json"
	"fmt"
	"log"
	"net/http"
	"os"
	"path/filepath"
	"strings"
	"sync"
	"time"

	mqtt "github.com/eclipse/paho.mqtt.golang"
)

//go:embed index.html
var webFS embed.FS

type Device struct {
	Name string `json:"name"`
	Mac  string `json:"mac"`
}

type Gateway struct {
	ID           string     `json:"id"`
	Online       bool       `json:"online"`
	Content      string     `json:"content"` // 当前显示内容类型（weather/todo/canvas/image）
	Devices      []Device   `json:"devices"`
	LastSeen     int64      `json:"last_seen"`
	TodoItems    []TodoItem `json:"todo_items,omitempty"`
	HeartbeatSec int        `json:"heartbeat_sec"` // 服务端配置的心跳间隔（秒），0 表示未设置
}

var (
	gateways   = map[string]*Gateway{}
	gwMu       sync.RWMutex
	mqttClient mqtt.Client
)

/* MQTT 消息处理：topic 形如 gw/{id}/status、gw/{id}/resp */
var onMessage mqtt.MessageHandler = func(c mqtt.Client, m mqtt.Message) {
	parts := strings.Split(m.Topic(), "/")
	if len(parts) < 3 {
		return
	}
	gwID := parts[1]
	kind := parts[2]

	switch kind {
	case "status":
		var status struct {
			Gw      string   `json:"gw"`
			Online  bool     `json:"online"`
			Content string   `json:"content"`
			Devices []Device `json:"devices"`
		}
		if err := json.Unmarshal(m.Payload(), &status); err != nil {
			log.Printf("[status] parse fail %s: %v (raw=%s)", gwID, err, string(m.Payload()))
			return
		}
		gwMu.Lock()
		g, ok := gateways[gwID]
		if !ok {
			g = &Gateway{ID: gwID}
			gateways[gwID] = g
			log.Printf("[online] %s devices=%d", gwID, len(status.Devices))
		}
		g.Online = true
		g.Content = status.Content
		g.Devices = status.Devices
		g.LastSeen = time.Now().Unix()
		gwMu.Unlock()
	case "resp":
		log.Printf("[resp] %s: %s", gwID, string(m.Payload()))
	}
}

func apiGateways(w http.ResponseWriter, r *http.Request) {
	gwMu.RLock()
	list := make([]*Gateway, 0, len(gateways))
	for _, g := range gateways {
		list = append(list, g)
	}
	gwMu.RUnlock()
	w.Header().Set("Content-Type", "application/json")
	json.NewEncoder(w).Encode(list)
}

/* /api/gateways/{id}  GET=详情 或 /api/gateways/{id}/cmd  POST=下发命令 */
func apiGatewaySub(w http.ResponseWriter, r *http.Request) {
	parts := strings.Split(strings.Trim(r.URL.Path, "/"), "/")
	if len(parts) < 3 || parts[0] != "api" || parts[1] != "gateways" {
		http.Error(w, "bad path", http.StatusBadRequest)
		return
	}
	gwID := parts[2]

	/* 网关详情 */
	if len(parts) == 3 {
		if r.Method != http.MethodGet {
			http.Error(w, "method not allowed", http.StatusMethodNotAllowed)
			return
		}
		gwMu.RLock()
		g, ok := gateways[gwID]
		gwMu.RUnlock()
		if !ok {
			http.Error(w, "not found", http.StatusNotFound)
			return
		}
		w.Header().Set("Content-Type", "application/json")
		json.NewEncoder(w).Encode(g)
		return
	}

	/* 下发命令 */
	if len(parts) == 4 && parts[3] == "cmd" {
		if r.Method != http.MethodPost {
			http.Error(w, "method not allowed", http.StatusMethodNotAllowed)
			return
		}
		var cmd map[string]interface{}
		if err := json.NewDecoder(r.Body).Decode(&cmd); err != nil {
			http.Error(w, "bad json", http.StatusBadRequest)
			return
		}
		data, _ := json.Marshal(cmd)
		topic := "gw/" + gwID + "/cmd"
		if tok := mqttClient.Publish(topic, 0, false, data); tok.Wait() && tok.Error() != nil {
			http.Error(w, "publish fail", http.StatusInternalServerError)
			return
		}
		// 记录心跳间隔设置（set_hb）
		if c, _ := cmd["cmd"].(string); c == "set_hb" {
			if sec, ok := cmd["sec"].(float64); ok {
				gwMu.Lock()
				if g, ok := gateways[gwID]; ok {
					g.HeartbeatSec = int(sec)
				}
				gwMu.Unlock()
			}
		}
		w.Header().Set("Content-Type", "application/json")
		json.NewEncoder(w).Encode(map[string]string{"status": "ok"})
		return
	}

	/* 图片上传：POST /api/gateways/{id}/image，multipart 字段名 image */
	if len(parts) == 4 && parts[3] == "image" {
		if r.Method != http.MethodPost {
			http.Error(w, "method not allowed", http.StatusMethodNotAllowed)
			return
		}
		file, _, err := r.FormFile("image")
		if err != nil {
			http.Error(w, "need image file", http.StatusBadRequest)
			return
		}
		defer file.Close()
		data, err := processImage(file)
		if err != nil {
			http.Error(w, "process image: "+err.Error(), http.StatusBadRequest)
			return
		}
		if err := publishImage(gwID, data, "image"); err != nil {
			http.Error(w, "publish fail", http.StatusInternalServerError)
			return
		}
		w.Header().Set("Content-Type", "application/json")
		json.NewEncoder(w).Encode(map[string]string{"status": "ok", "bytes": fmt.Sprint(len(data))})
		return
	}

	/* 待办事项：GET/POST /api/gateways/{id}/todo  body {"items":[{"text":"...","done":false}]} */
	if len(parts) == 4 && parts[3] == "todo" {
		if r.Method == http.MethodGet {
			gwMu.RLock()
			g, ok := gateways[gwID]
			gwMu.RUnlock()
			items := []TodoItem{}
			if ok {
				items = g.TodoItems
			}
			w.Header().Set("Content-Type", "application/json")
			json.NewEncoder(w).Encode(map[string]interface{}{"items": items})
			return
		}
		if r.Method == http.MethodPost {
			var body struct {
				Items []TodoItem `json:"items"`
			}
			if err := json.NewDecoder(r.Body).Decode(&body); err != nil {
				http.Error(w, "bad json", http.StatusBadRequest)
				return
			}
			gwMu.Lock()
			g, ok := gateways[gwID]
			if !ok {
				g = &Gateway{ID: gwID}
				gateways[gwID] = g
			}
			g.TodoItems = body.Items
			gwMu.Unlock()

			data, err := renderTodo(body.Items)
			if err != nil {
				http.Error(w, "render: "+err.Error(), http.StatusInternalServerError)
				return
			}
			if err := publishImage(gwID, data, "todo"); err != nil {
				http.Error(w, "publish fail", http.StatusInternalServerError)
				return
			}
			w.Header().Set("Content-Type", "application/json")
			json.NewEncoder(w).Encode(map[string]string{"status": "ok", "bytes": fmt.Sprint(len(data))})
			return
		}
		http.Error(w, "method not allowed", http.StatusMethodNotAllowed)
		return
	}

	/* 画布渲染：POST /api/gateways/{id}/canvas  body = 画布 JSON(控件列表) */
	if len(parts) == 4 && parts[3] == "canvas" {
		if r.Method != http.MethodPost {
			http.Error(w, "method not allowed", http.StatusMethodNotAllowed)
			return
		}
		var c Canvas
		if err := json.NewDecoder(r.Body).Decode(&c); err != nil {
			http.Error(w, "bad json: "+err.Error(), http.StatusBadRequest)
			return
		}
		data, err := renderCanvas(c)
		if err != nil {
			http.Error(w, "render: "+err.Error(), http.StatusInternalServerError)
			return
		}
		if err := publishImage(gwID, data, "canvas"); err != nil {
			http.Error(w, "publish fail", http.StatusInternalServerError)
			return
		}
		w.Header().Set("Content-Type", "application/json")
		json.NewEncoder(w).Encode(map[string]string{"status": "ok", "bytes": fmt.Sprint(len(data))})
		return
	}

	/* 天气：POST /api/gateways/{id}/weather 拉天气并渲染下发 */
	if len(parts) == 4 && parts[3] == "weather" {
		if r.Method != http.MethodPost {
			http.Error(w, "method not allowed", http.StatusMethodNotAllowed)
			return
		}
		temp, code, err := fetchWeather()
		if err != nil {
			http.Error(w, "fetch weather: "+err.Error(), http.StatusInternalServerError)
			return
		}
		data, err := renderWeather(temp, code)
		if err != nil {
			http.Error(w, "render: "+err.Error(), http.StatusInternalServerError)
			return
		}
		if err := publishImage(gwID, data, "weather"); err != nil {
			http.Error(w, "publish fail", http.StatusInternalServerError)
			return
		}
		w.Header().Set("Content-Type", "application/json")
		json.NewEncoder(w).Encode(map[string]string{"status": "ok", "temp": fmt.Sprint(temp), "bytes": fmt.Sprint(len(data))})
		return
	}

	http.Error(w, "bad path", http.StatusBadRequest)
}

/* 分片把 2bpp 图片数据发给网关。contentType 标注内容类型（weather/todo/canvas/image） */
func publishImage(gwID string, data []byte, contentType string) error {
	pub := func(cmd map[string]interface{}) {
		b, _ := json.Marshal(cmd)
		topic := "gw/" + gwID + "/cmd"
		if mqttClient == nil {
			return
		}
		if tok := mqttClient.Publish(topic, 0, false, b); tok.Wait() && tok.Error() != nil {
			log.Printf("[image] publish fail: %v", tok.Error())
		}
	}
	pub(map[string]interface{}{"cmd": "img_b", "total": len(data), "content": contentType})
	const chunk = 480
	for i := 0; i < len(data); i += chunk {
		end := i + chunk
		if end > len(data) {
			end = len(data)
		}
		b64 := base64.StdEncoding.EncodeToString(data[i:end])
		pub(map[string]interface{}{"cmd": "img_c", "data": b64})
		time.Sleep(20 * time.Millisecond)   /* 分片间小延时，避免 broker 拥塞 */
	}
	pub(map[string]interface{}{"cmd": "img_e"})
	return nil
}

/* 读取二进制同目录下的 .env 文件，返回 key=value 映射 */
func loadEnvFile() map[string]string {
	m := map[string]string{}
	exe, err := os.Executable()
	if err != nil {
		return m
	}
	f, err := os.Open(filepath.Join(filepath.Dir(exe), ".env"))
	if err != nil {
		return m
	}
	defer f.Close()

	sc := bufio.NewScanner(f)
	for sc.Scan() {
		line := strings.TrimSpace(sc.Text())
		if line == "" || strings.HasPrefix(line, "#") {
			continue
		}
		idx := strings.Index(line, "=")
		if idx <= 0 {
			continue
		}
		key := strings.TrimSpace(line[:idx])
		val := strings.TrimSpace(line[idx+1:])
		// 去掉可选的引号
		if len(val) >= 2 && (val[0] == '"' && val[len(val)-1] == '"' || val[0] == '\'' && val[len(val)-1] == '\'') {
			val = val[1 : len(val)-1]
		}
		m[key] = val
	}
	return m
}

/* 心跳超时判离线：超过 60 秒没收到 status 就标记离线 */
const onlineTimeoutSec = 60

func offlineWatcher() {
	ticker := time.NewTicker(10 * time.Second)
	for range ticker.C {
		now := time.Now().Unix()
		gwMu.Lock()
		for _, g := range gateways {
			if g.Online && now-g.LastSeen > onlineTimeoutSec {
				g.Online = false
				log.Printf("[offline] %s (last seen %ds ago)", g.ID, now-g.LastSeen)
			}
		}
		gwMu.Unlock()
	}
}

func main() {
	cfg := loadEnvFile()
	// .env 优先，环境变量兜底
	get := func(key, def string) string {
		if v := cfg[key]; v != "" {
			return v
		}
		if v := os.Getenv(key); v != "" {
			return v
		}
		return def
	}

	broker := get("MQTT_BROKER", "tcp://127.0.0.1:1883")
	username := get("MQTT_USERNAME", "")
	password := get("MQTT_PASSWORD", "")
	clientID := get("MQTT_CLIENT_ID", "inktag-server")
	httpPort := get("HTTP_PORT", "8080")
	weatherLat = get("WEATHER_LAT", "30.6918")
	weatherLon = get("WEATHER_LON", "111.2860")
	weatherCity = get("WEATHER_CITY", "")

	opts := mqtt.NewClientOptions().AddBroker(broker).SetClientID(clientID)
	opts.SetUsername(username)
	opts.SetPassword(password)
	opts.SetAutoReconnect(true)
	opts.SetDefaultPublishHandler(onMessage)
	opts.SetConnectRetry(true)
	opts.SetConnectRetryInterval(3 * time.Second)
	mqttClient = mqtt.NewClient(opts)
	if tok := mqttClient.Connect(); tok.Wait() && tok.Error() != nil {
		log.Fatalf("MQTT connect fail: %v", tok.Error())
	}
	if tok := mqttClient.Subscribe("gw/+/status", 0, nil); tok.Wait() && tok.Error() != nil {
		log.Fatalf("subscribe status fail: %v", tok.Error())
	}
	if tok := mqttClient.Subscribe("gw/+/resp", 0, nil); tok.Wait() && tok.Error() != nil {
		log.Fatalf("subscribe resp fail: %v", tok.Error())
	}
	go offlineWatcher()
	log.Printf("MQTT connected %s, HTTP listening :%s", broker, httpPort)

	http.HandleFunc("/api/gateways", apiGateways)
	http.HandleFunc("/api/gateways/", apiGatewaySub)
	http.HandleFunc("/api/fonts", apiFonts)
	http.HandleFunc("/api/canvas/preview", apiCanvasPreview)
	http.HandleFunc("/api/canvas/measure", apiCanvasMeasure)
	http.HandleFunc("/api/weather/preview", apiWeatherPreview)
	http.HandleFunc("/", func(w http.ResponseWriter, r *http.Request) {
		b, err := webFS.ReadFile("index.html")
		if err != nil {
			http.Error(w, "not found", http.StatusNotFound)
			return
		}
		w.Header().Set("Content-Type", "text/html; charset=utf-8")
		w.Write(b)
	})

	log.Fatal(http.ListenAndServe(":"+httpPort, nil))
}

/* 控件包围盒测量：POST 画布 JSON，返回每个控件的真实 bbox（编辑器选中框/命中） */
func apiCanvasMeasure(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		http.Error(w, "method not allowed", http.StatusMethodNotAllowed)
		return
	}
	var c Canvas
	if err := json.NewDecoder(r.Body).Decode(&c); err != nil {
		http.Error(w, "bad json: "+err.Error(), http.StatusBadRequest)
		return
	}
	boxes, err := measureItems(c)
	if err != nil {
		http.Error(w, "measure: "+err.Error(), http.StatusInternalServerError)
		return
	}
	w.Header().Set("Content-Type", "application/json")
	json.NewEncoder(w).Encode(map[string]interface{}{"boxes": boxes})
}

/* 画布 PNG 预览：POST 画布 JSON，返回真实渲染的 PNG（编辑器所见即所得） */
func apiCanvasPreview(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		http.Error(w, "method not allowed", http.StatusMethodNotAllowed)
		return
	}
	var c Canvas
	if err := json.NewDecoder(r.Body).Decode(&c); err != nil {
		http.Error(w, "bad json: "+err.Error(), http.StatusBadRequest)
		return
	}
	pngBytes, err := renderCanvasPNG(c)
	if err != nil {
		http.Error(w, "render: "+err.Error(), http.StatusInternalServerError)
		return
	}
	w.Header().Set("Content-Type", "image/png")
	w.Header().Set("Cache-Control", "no-store")
	w.Write(pngBytes)
}
