#ifndef INKSIGHT_OTA_H
#define INKSIGHT_OTA_H

#include <Arduino.h>

// Global OTA parameters set by network.cpp when parsing state JSON
extern String g_pending_ota_url;
extern String g_pending_ota_version;

// Check and execute OTA if a pending update is set.
// This launches an independent FreeRTOS task (12KB stack) to avoid
// stack overflow in loopTask when the ESP32-C3 performs HTTPS/TLS
// OTA downloads.
// Returns true if an OTA task was started, false if no OTA was pending.
// Note: on success the device reboots; on failure the task clears the
// pending globals internally. The caller should NOT clear them.
bool checkAndPerformOTA();

// Returns true if an OTA task is currently running.
bool isOtaTaskRunning();

#if defined(OTA_WEBUI)
// Streaming OTA write API — shared by the HTTP(PURL) download path and the
// WebUI upload handler. Call begin -> chunk* -> finish (or abort on error).
// `total` may be 0 (unknown size). Returns false on error.
bool otaWriteBegin(size_t total);
bool otaWriteChunk(const uint8_t* data, size_t len);
bool otaWriteFinish();
void otaWriteAbort();
// WebUI upload progress/mode flags (portal.cpp sets/reads these).
extern volatile bool g_otaMode;
extern volatile bool g_otaUploading;
#endif

#endif  // INKSIGHT_OTA_H
