package main

import "testing"

// pickScreen 用全局 screens/defaultID；测试里直接构造状态
func withScreens(t *testing.T, def string, ss map[string]*Screen, fn func()) {
	t.Helper()
	screenMu.Lock()
	oldScreens, oldDefault := screens, defaultID
	screens, defaultID = ss, def
	screenMu.Unlock()
	defer func() {
		screenMu.Lock()
		screens, defaultID = oldScreens, oldDefault
		screenMu.Unlock()
	}()
	fn()
}

func TestPickScreenByDev(t *testing.T) {
	s1 := &Screen{id: "AA", name: "IKT_2.13", mac: "AA"}
	s2 := &Screen{id: "BB", name: "ZKC42B", mac: "BB"}
	withScreens(t, "AA", map[string]*Screen{"AA": s1, "BB": s2}, func() {
		if got := pickScreen("AA"); got != s1 { t.Fatal("by mac AA failed") }
		if got := pickScreen("BB"); got != s2 { t.Fatal("by mac BB failed") }
		if got := pickScreen("IKT_2.13"); got != s1 { t.Fatal("by name failed") }
		if got := pickScreen(""); got != s1 { t.Fatal("empty dev should use default") }
		if got := pickScreen("NOPE"); got != nil { t.Fatal("unknown dev should be nil") }
	})
}

func TestPickScreenEmptyFallback(t *testing.T) {
	s1 := &Screen{id: "CC", name: "X", mac: "CC"}
	withScreens(t, "", map[string]*Screen{"CC": s1}, func() {
		if got := pickScreen(""); got != s1 { t.Fatal("empty default should fallback to any screen") }
	})
}

func TestDeviceReportIncludesSize(t *testing.T) {
	s1 := &Screen{id: "AA", name: "IKT_2.13", mac: "AA", w: 250, h: 122}
	withScreens(t, "AA", map[string]*Screen{"AA": s1}, func() {
		devs := (&commandHandler{}).Devices()
		if len(devs) != 1 || devs[0].W != 250 || devs[0].H != 122 {
			t.Fatalf("devices=%+v", devs)
		}
	})
}
