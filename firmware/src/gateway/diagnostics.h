#pragma once
#include <stdint.h>
#include <stddef.h>

// Only pass fixed event descriptions and numeric fields. This is served on
// the LAN. Do not forward arbitrary Serial output, tokens or MQTT payloads.
void gwTrace(const char *format, ...) __attribute__((format(printf,1,2)));
constexpr size_t GW_LINE = 100;
constexpr uint32_t GW_LINES = 24;
uint32_t gwLogEnd();
bool gwLogRead(uint32_t cursor, char (&out)[GW_LINE]);
void gwMqttConnected(bool connected);
void gwPresenceBuilt(uint32_t sequence);
void gwPanelPacket(int index);
void gwLogSummary(char *out, size_t cap);
