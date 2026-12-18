// Local 800x480 SPI panel, independent of both BLE slots. See panel75.ts.
// AES-GCM packets are verified before writing. The old image survives a
// disconnect, a failed write or an invalid packet anywhere in the stream.
#include "panel75.h"
#include "mqtt_client.h"
#include "../config.h"
#include "../storage.h"
#include "../network.h"
#include "../display.h"
#include "../offline_calendar.h"
#include <Arduino.h>
#include <LittleFS.h>
#include <WiFi.h>
#include <atomic>
#include <esp_system.h>
#include <mbedtls/gcm.h>
#include <mbedtls/md.h>

namespace {
constexpr char tmpPath[] = "/panel75.part";
constexpr int bytes = 480, chunks = 200;
static_assert(COLOR_BUF_LEN == bytes * chunks, "panel75 needs 800x480 2bpp");
uint8_t key[32];
char deviceId[25], boot[25], frameId[25];
uint32_t sequence, accepted, lastPacket;
std::atomic<uint32_t> request{0};
std::atomic<bool> ready{false}, notify{false};
bool enabled;
uint8_t rotation;
int nextChunk;
File part;
mbedtls_gcm_context gcm;

void hex(const uint8_t *data, size_t n, char *out) {
    const char digits[] = "0123456789abcdef";
    for (size_t i = 0; i < n; i++) {
        *out++ = digits[data[i] >> 4];
        *out++ = digits[data[i] & 15];
    }
    *out = 0;
}
bool mac(const uint8_t *secret, size_t len, const char *text, uint8_t *out) {
    return mbedtls_md_hmac(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), secret, len,
                           (const uint8_t *)text, strlen(text), out) == 0;
}
bool sign(const char *text, char *out) {
    uint8_t digest[32];
    if (!mac(key, sizeof(key), text, digest)) return false;
    hex(digest, sizeof(digest), out);
    return true;
}
void discard() {
    if (part) part.close();
    nextChunk = 0;
    if (LittleFS.exists(tmpPath)) LittleFS.remove(tmpPath);
}
}

void panel75Init(bool refreshAtBoot) {
    discard();
    const uint8_t *token = (const uint8_t *)cfgDeviceToken.c_str();
    const size_t len = cfgDeviceToken.length();
    uint8_t digest[32], nonce[12];
    if (!len || !mac(token, len, "inkboard/75/id", digest)) return;
    hex(digest, 12, deviceId);
    esp_fill_random(nonce, sizeof(nonce));
    hex(nonce, 12, boot);
    char label[128];
    snprintf(label, sizeof(label), "inkboard/75/v1|%s|%s", MQTT_GW_ID, boot);
    if (!mac(token, len, label, key)) return;
    mbedtls_gcm_init(&gcm);
    if (mbedtls_gcm_setkey(&gcm, MBEDTLS_CIPHER_ID_AES, key, 256) != 0) return;
    request = refreshAtBoot ? 1 : 0;
    enabled = true;
    Serial.println("[GW] 7.5 MQTT receiver ready");
}

void panel75Request() { ++request; notify = true; }

bool panel75Presence(char *out, size_t cap) {
    if (!enabled) return false;
    int n = snprintf(out, cap, "%s.%s.%u.%u.%u.%d", deviceId, boot, (unsigned)++sequence,
        (unsigned)request.load(), (unsigned)(readBatteryVoltage() * 1000), (int)WiFi.RSSI());
    if (n <= 0 || (size_t)n + 66 > cap || !sign(out, out + n + 1)) return false;
    out[n] = '.';
    return true;
}

void panel75Poll() {
    if (notify.exchange(false)) mqtt_publish_status();
    if (nextChunk && millis() - lastPacket > 20000) {
        Serial.println("[GW] 7.5 incomplete frame expired");
        discard();
    }
}

bool panel75Receive(const char *id, int index, const uint8_t *packet, size_t len,
                    uint8_t *scratch, char proof[65]) {
    if (!enabled || ready.load() || strlen(id) != 24 || index < 0 || index > chunks ||
        len != (size_t)(index ? bytes : 5) + 16) return false;
    if (index && (index != nextChunk || strcmp(id, frameId))) return false;
    uint8_t iv[16] = {};
    const char digits[] = "0123456789abcdef";
    for (int i = 0; i < 24; ++i) {
        const char *p = strchr(digits, id[i]);
        if (!p) return false;
        iv[i/2] = (iv[i/2] << 4) | (p - digits);
    }
    iv[15] = (uint8_t)index;
    if (mbedtls_gcm_auth_decrypt(&gcm, len-16, iv, sizeof(iv), nullptr, 0,
            packet+len-16, 16, packet, scratch) != 0) return false;
    if (index == 0) {
        uint32_t seq = 0;
        for (int i = 0; i < 4; i++) seq = (seq << 8) | scratch[i];
        if (seq <= accepted || seq > sequence || scratch[4] > 3) return false;
        discard();
        part = LittleFS.open(tmpPath, "w");
        if (!part) return false;
        accepted = seq;
        rotation = scratch[4];
        memcpy(frameId, id, sizeof(frameId));
        Serial.printf("[GW] 7.5 receive start heap=%u max=%u\n", ESP.getFreeHeap(), ESP.getMaxAllocHeap());
    } else if (!part || part.write(scratch, bytes) != bytes) {
        discard();
        return false;
    }
    nextChunk = index + 1;
    lastPacket = millis();
    if (index == chunks) {
        part.close();
        File check = LittleFS.open(tmpPath, "r");
        bool complete = check && check.size() == COLOR_BUF_LEN;
        check.close();
        if (!complete || !LittleFS.rename(tmpPath, EPD_COLOR_FILE)) {
            discard();
            return false;
        }
        nextChunk = 0;
        ready.store(true);
        Serial.println("[GW] 7.5 frame verified and saved (96000 bytes)");
    }
    char ack[48];
    snprintf(ack, sizeof(ack), "ack|%s|%d", id, index);
    return sign(ack, proof);
}

void panel75Display() {
    if (!ready.load()) return;
    setScreenRotation(rotation);
    g_colorStreamed = g_frameFresh = g_frameUnchanged = false;
    useColorBuf = true;
    smartDisplay(nullptr);
    displayMarkShowsCachedFrame(true);
    ready.store(false);
    notify = true;
    Serial.println("[GW] 7.5 display cycle done");
}
