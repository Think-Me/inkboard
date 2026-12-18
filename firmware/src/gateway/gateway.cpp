// Glue that boots the ported BLE+MQTT gateway on ESP32-C3 and provides the
// NTP/WiFi hooks that ink_protocol.cpp expects. Compiled only with INK_GATEWAY.
#include <Arduino.h>
#include <WiFi.h>
#include <time.h>
#include <Preferences.h>

#include "gateway.h"
#include "gateway_hal.h"
#include "ble_central.h"
#include "ink_protocol.h"
#include "mqtt_client.h"

extern void syncNTP();  // network.cpp

static bool gwRunning = false;

void gateway_start() {
    if (gwRunning) return;
    gwRunning = true;
    LOG_I("gateway start\r\n");
    WiFi.setSleep(false);  // BLE + WiFi coexist: no modem sleep, lower latency/reconnects
    Serial.printf("[GW] free heap before start: %u\n", (unsigned)ESP.getFreeHeap());
    ink_protocol_init();
    // Start MQTT (small allocs + task) before NimBLE grabs a large heap chunk.
    mqtt_client_start();
    Serial.printf("[GW] free heap after mqtt: %u\n", (unsigned)ESP.getFreeHeap());
    ble_central_init();
    Serial.printf("[GW] free heap after ble: %u\n", (unsigned)ESP.getFreeHeap());
}

void gateway_pump() {
    if (!gwRunning) return;
    ble_central_pump();
}

// ---- HAL hooks for ink_protocol.cpp ----
extern "C" int wifi_is_ready(void) {
    return WiFi.status() == WL_CONNECTED ? 1 : 0;
}
extern "C" int ntp_now(uint64_t* unix_sec) {
    time_t t = time(nullptr);
    if (t < 1600000000L) return -1;  // not synced
    *unix_sec = (uint64_t)t;
    return 0;
}
extern "C" int ntp_sync_and_init(void) {
    syncNTP();
    time_t t = time(nullptr);
    return (t > 1600000000L) ? 0 : -1;
}

// Heartbeat interval persistence (NVS instead of BL618 MTD partition).
int hb_cfg_load(uint32_t* sec) {
    Preferences p;
    p.begin("inkgw", false);  // create if missing (avoids NVS NOT_FOUND error log)
    uint32_t v = p.getUInt("hb", 0);
    p.end();
    if (v < 2 || v > 55) return -1;
    *sec = v;
    return 0;
}
int hb_cfg_save(uint32_t sec) {
    Preferences p;
    p.begin("inkgw", false);
    p.putUInt("hb", sec);
    p.end();
    return 0;
}
