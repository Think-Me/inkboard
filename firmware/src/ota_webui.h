#ifndef INKSIGHT_OTA_WEBUI_H
#define INKSIGHT_OTA_WEBUI_H

#include <Arduino.h>

#if defined(OTA_WEBUI)
// STA-mode firmware upload page on port 8080. Only useful while the device is
// awake and on WiFi — in gateway mode (USB powered) it is always reachable.
// In battery display mode it is reachable only in the brief windows the device
// is awake, or via the captive portal on port 80.
void startOtaWebUI();
void handleOtaWebUI();
void stopOtaWebUI();
#endif

#endif  // INKSIGHT_OTA_WEBUI_H
