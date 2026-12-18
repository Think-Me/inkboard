package protocol

// 1S 锂离子电池电压(mV) → 百分比，线性插值。
// 返回 -1 表示电压超出有效范围（未知）。
// 与 ESP 固件 ink_battery_percent() 使用同一张表，务必保持同步。
var batteryCurve = []struct {
	mv   uint16
	pct  int
}{
	{3000, 0}, {3300, 2}, {3400, 5}, {3500, 12}, {3600, 22},
	{3700, 32}, {3750, 42}, {3800, 52}, {3850, 62}, {3950, 72},
	{4000, 80}, {4100, 90}, {4200, 100},
}

func VoltageToPercent(mv uint16) int {
	if mv < 1500 || mv > 6000 {
		return -1
	}
	if mv <= 3000 {
		return 0
	}
	if mv >= 4200 {
		return 100
	}
	for i := 0; i+1 < len(batteryCurve); i++ {
		a, b := batteryCurve[i], batteryCurve[i+1]
		if mv >= a.mv && mv <= b.mv {
			num := int(mv-a.mv) * (b.pct - a.pct)
			den := int(b.mv - a.mv)
			if den == 0 {
				return a.pct
			}
			pct := a.pct + (num + den/2)/den // 四舍五入
			if pct < 0 { pct = 0 }
			if pct > 100 { pct = 100 }
			return pct
		}
	}
	return -1
}
