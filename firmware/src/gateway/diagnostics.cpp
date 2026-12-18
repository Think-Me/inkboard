#include "diagnostics.h"
#include <Arduino.h>
#include <stdarg.h>

namespace {
portMUX_TYPE guard = portMUX_INITIALIZER_UNLOCKED;
char lines[GW_LINES][GW_LINE];
uint32_t cursor, presence, lastPacket;
int index75 = -1;
bool mqtt;
}

void gwTrace(const char *format, ...) {
    char line[GW_LINE] = {};
    int n = snprintf(line, sizeof(line), "[%lus] ", millis()/1000UL);
    va_list args;
    va_start(args, format);
    vsnprintf(line+n, sizeof(line)-n, format, args);
    va_end(args);
    line[strcspn(line, "\r\n")] = 0;
    // BLE, MQTT and loop() run on different tasks. Never perform I/O or
    // formatting in the critical section, or return a pointer into the ring.
    portENTER_CRITICAL(&guard);
    memcpy(lines[cursor++ % GW_LINES], line, GW_LINE);
    portEXIT_CRITICAL(&guard);
    Serial.println(line);
}

uint32_t gwLogEnd() {
    portENTER_CRITICAL(&guard);
    const auto end = cursor;
    portEXIT_CRITICAL(&guard);
    return end;
}

bool gwLogRead(uint32_t i, char (&out)[GW_LINE]) {
    portENTER_CRITICAL(&guard);
    bool ok = i < cursor && cursor - i <= GW_LINES;
    if (ok) memcpy(out, lines[i % GW_LINES], GW_LINE);
    portEXIT_CRITICAL(&guard);
    return ok;
}

void gwMqttConnected(bool connected) {
    portENTER_CRITICAL(&guard);
    bool changed = mqtt != connected;
    mqtt = connected;
    portEXIT_CRITICAL(&guard);
    if (changed) gwTrace("MQTT %s", connected ? "connected" : "disconnected");
}

void gwPresenceBuilt(uint32_t sequence) {
    portENTER_CRITICAL(&guard);
    presence = sequence;
    portEXIT_CRITICAL(&guard);
}

void gwPanelPacket(int index) {
    const uint32_t now = millis();
    portENTER_CRITICAL(&guard);
    index75 = index;
    lastPacket = now;
    portEXIT_CRITICAL(&guard);
}

void gwLogSummary(char *out, size_t cap) {
    portENTER_CRITICAL(&guard);
    const bool connected = mqtt;
    const uint32_t seq = presence, last = lastPacket;
    const int packet = index75;
    portEXIT_CRITICAL(&guard);
    int n = snprintf(out, cap, "MQTT=%s  p75=%u  ", connected ? "connected" : "offline", (unsigned)seq);
    if (n < 0 || (size_t)n >= cap) return;
    if (packet < 0) snprintf(out+n, cap-n, "lcd=none");
    else snprintf(out+n, cap-n, "lcd=%d/200 (%lus ago)", packet, (millis()-last)/1000UL);
}
