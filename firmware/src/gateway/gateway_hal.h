// Hardware abstraction glue for the ported ink-gateway protocol logic.
// Maps the BL618/Zephyr-era dependencies (logging, NTP, BLE hooks, WiFi) onto
// Arduino-ESP32 so ink_protocol.cpp / render.cpp stay close to the original.
#ifndef INK_GATEWAY_HAL_H
#define INK_GATEWAY_HAL_H

#include <Arduino.h>
#include <stdint.h>

// Logging macros (original used log.h LOG_I/LOG_E with DBG_TAG).
#define LOG_I(fmt, ...) Serial.printf("[GW I] " fmt, ##__VA_ARGS__)
#define LOG_E(fmt, ...) Serial.printf("[GW E] " fmt, ##__VA_ARGS__)
#define LOG_W(fmt, ...) Serial.printf("[GW W] " fmt, ##__VA_ARGS__)
#define LOG_D(fmt, ...) Serial.printf("[GW D] " fmt, ##__VA_ARGS__)

// Maximum 2bpp frame buffer for a connected tag (400x300 = 30000 bytes).
// Tags are 250x122 (7625B) or 400x300 (30000B) — never the 7.5" panel's 96KB.
#ifndef INK_IMG_MAX_BYTES
#define INK_IMG_MAX_BYTES 30000
#endif

#ifdef __cplusplus
extern "C" {
#endif

// Provided by ble_central.cpp
int  ble_write_command(uint8_t slot, const uint8_t* data, uint16_t len);
int  ble_is_ready(uint8_t slot);
int  ble_slot_by_dev(const char* dev);
int  ble_read_rssi(uint8_t slot);

// Provided by gateway.cpp (NTP glue over Arduino time / existing syncNTP).
int  ntp_now(uint64_t* unix_sec);
int  ntp_sync_and_init(void);
int  wifi_is_ready(void);

#ifdef __cplusplus
}
#endif

#endif  // INK_GATEWAY_HAL_H
