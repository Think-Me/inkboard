package main

import (
	"encoding/json"
	"fmt"
	"io"
	"net/http"
	"time"
)

/* 服务端天气：拉 Open-Meteo 数据 + 用画布引擎渲染成 2bpp */

var (
	weatherLat  = "30.6918"  // 默认宜昌，可在 .env 用 WEATHER_LAT 覆盖
	weatherLon  = "111.2860"
	weatherCity = ""
)

type weatherData struct {
	CurrentWeather struct {
		Temperature float64 `json:"temperature"`
		WeatherCode int     `json:"weathercode"`
	} `json:"current_weather"`
}

func fetchWeather() (float64, int, error) {
	url := fmt.Sprintf(
		"https://api.open-meteo.com/v1/forecast?latitude=%s&longitude=%s&current_weather=true",
		weatherLat, weatherLon,
	)
	client := &http.Client{Timeout: 10 * time.Second}
	resp, err := client.Get(url)
	if err != nil {
		return 0, 0, err
	}
	defer resp.Body.Close()
	body, err := io.ReadAll(resp.Body)
	if err != nil {
		return 0, 0, err
	}
	var d weatherData
	if err := json.Unmarshal(body, &d); err != nil {
		return 0, 0, err
	}
	return d.CurrentWeather.Temperature, d.CurrentWeather.WeatherCode, nil
}

func weatherDesc(code int) string {
	switch {
	case code == 0:
		return "Clear"
	case code <= 3:
		return "Cloudy"
	case code <= 48:
		return "Fog"
	case code <= 67:
		return "Rain"
	case code <= 77:
		return "Snow"
	case code <= 82:
		return "Shower"
	default:
		return "Storm"
	}
}

func renderWeather(temp float64, code int) ([]byte, error) {
	c := Canvas{
		Background: 1,
		Width:      imgW,
		Height:     imgH,
		Items:      []CanvasItem{},
	}
	if weatherCity != "" {
		c.Items = append(c.Items, CanvasItem{Type: "text", Text: weatherCity, X: 10, Y: 6, Size: 22, Color: 0})
	}
	c.Items = append(c.Items, CanvasItem{
		Type: "text", Text: fmt.Sprintf("%.1fC", temp),
		X: 10, Y: 36, Size: 40, Color: 0,
	})
	c.Items = append(c.Items, CanvasItem{
		Type: "text", Text: weatherDesc(code),
		X: 10, Y: 88, Size: 20, Color: 3,
	})
	return renderCanvas(c)
}

// 前端联网预览：GET /api/weather/preview?lat=&lon= 返回天气快照（仅预览，不入任务）
func apiWeatherPreview(w http.ResponseWriter, r *http.Request) {
	lat := r.URL.Query().Get("lat")
	lon := r.URL.Query().Get("lon")
	if lat == "" { lat = weatherLat }
	if lon == "" { lon = weatherLon }
	url := fmt.Sprintf(
		"https://api.open-meteo.com/v1/forecast?latitude=%s&longitude=%s&current_weather=true",
		lat, lon)
	client := &http.Client{Timeout: 10 * time.Second}
	resp, err := client.Get(url)
	if err != nil {
		http.Error(w, "请求超时，请稍后重试", http.StatusBadGateway); return
	}
	defer resp.Body.Close()
	body, err := io.ReadAll(resp.Body)
	if err != nil { http.Error(w, "无法读取天气服务响应", http.StatusBadGateway); return }
	if resp.StatusCode != 200 {
		http.Error(w, fmt.Sprintf("天气服务 HTTP %d", resp.StatusCode), http.StatusBadGateway); return
	}
	var d weatherData
	if err := json.Unmarshal(body, &d); err != nil { http.Error(w, "天气数据格式无效", http.StatusBadGateway); return }
	w.Header().Set("Content-Type", "application/json")
	json.NewEncoder(w).Encode(map[string]interface{}{
		"temp": d.CurrentWeather.Temperature,
		"code": d.CurrentWeather.WeatherCode,
		"desc": weatherDesc(d.CurrentWeather.WeatherCode),
		"lat": lat, "lon": lon,
	})
}
