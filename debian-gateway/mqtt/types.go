package mqtt

type Command struct {
	Cmd     string `json:"cmd"`
	Total   int    `json:"total,omitempty"`
	Content string `json:"content,omitempty"`
	Data    string `json:"data,omitempty"`
	Sec     int    `json:"sec,omitempty"`
	Dev     string `json:"dev,omitempty"` // 目标屏幕（mac/name），空=默认屏
}

type Device struct {
	Name       string `json:"name"`
	Mac        string `json:"mac"`
	W          int    `json:"w,omitempty"`
	H          int    `json:"h,omitempty"`
	Content    string `json:"content,omitempty"`     // 当前内容标识
	BatteryMv  uint16 `json:"battery_mv,omitempty"`  // 电压 mV（0=未知）
	BatteryPct int    `json:"battery_pct,omitempty"` // 百分比 0..100（-1=未知）
	RSSI       int    `json:"rssi,omitempty"`        // dBm（0=未知）
}

type Status struct {
	Gw      string   `json:"gw"`
	Online  bool     `json:"online"`
	Devices []Device `json:"devices"` // 顶层 content 已删除，下沉到每台设备
}

type Resp struct {
	Gw  string `json:"gw"`
	Cmd string `json:"cmd"`
	Ok  bool   `json:"ok"`
}
