// Local 800x480 SPI panel, independent of both BLE slots. See panel75.ts.
// AES-GCM packets are verified before writing. The old image survives a
// disconnect, a failed write or an invalid packet anywhere in the stream.
#include "panel75.h"
#include "diagnostics.h"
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
    if (!len) { gwTrace("7.5 init failed: device token missing"); return; }
    if (!mac(token, len, "inkboard/75/id", digest)) { gwTrace("7.5 init failed: identity"); return; }
    hex(digest, 12, deviceId);
    esp_fill_random(nonce, sizeof(nonce));
    hex(nonce, 12, boot);
    char label[128];
    snprintf(label, sizeof(label), "inkboard/75/v1|%s|%s", MQTT_GW_ID, boot);
    if (!mac(token, len, label, key)) { gwTrace("7.5 init failed: session"); return; }
    mbedtls_gcm_init(&gcm);
    int rc = mbedtls_gcm_setkey(&gcm, MBEDTLS_CIPHER_ID_AES, key, 256);
    if (rc != 0) { gwTrace("7.5 init failed: GCM rc=%d", rc); return; }
    request = refreshAtBoot ? 1 : 0;
    enabled = true;
    gwTrace("7.5 receiver ready, boot refresh=%d", (int)refreshAtBoot);
}

void panel75Request() { ++request; notify = true; gwTrace("7.5 button refresh requested"); }

bool panel75Presence(char *out, size_t cap) {
    if (!enabled) return false;
    int n = snprintf(out, cap, "%s.%s.%u.%u.%u.%d", deviceId, boot, (unsigned)++sequence,
        (unsigned)request.load(), (unsigned)(readBatteryVoltage() * 1000), (int)WiFi.RSSI());
    if (n <= 0 || (size_t)n + 66 > cap || !sign(out, out + n + 1)) {
        gwTrace("7.5 presence failed: signature");
        return false;
    }
    out[n] = '.';
    gwPresenceBuilt(sequence);
    return true;
}

void panel75Poll() {
    if (notify.exchange(false)) mqtt_publish_status();
    if (nextChunk && millis() - lastPacket > 20000) {
        gwTrace("7.5 timeout waiting for packet %d/200", nextChunk);
        discard();
    }
}

bool panel75Receive(const char *id, int index, const uint8_t *packet, size_t len,
                    uint8_t *scratch, char proof[65]) {
    gwPanelPacket(index);
    auto reject = [index](const char *reason) {
        gwTrace("7.5 reject i=%d: %s", index, reason);
        return false;
    };
    if (!enabled) return reject("receiver disabled");
    if (ready.load()) return reject("display busy");
    if (strlen(id) != 24 || index < 0 || index > chunks ||
        len != (size_t)(index ? bytes : 5) + 16) return reject("invalid packet length or index");
    if (index && (index != nextChunk || strcmp(id, frameId))) {
        gwTrace("7.5 unexpected frame or packet i=%d, expected=%d", index, nextChunk);
        return false;
    }
    uint8_t iv[16] = {};
    const char digits[] = "0123456789abcdef";
    for (int i = 0; i < 24; ++i) {
        const char *p = strchr(digits, id[i]);
        if (!p) return reject("invalid frame id");
        iv[i/2] = (iv[i/2] << 4) | (p - digits);
    }
    iv[15] = (uint8_t)index;
    int rc = mbedtls_gcm_auth_decrypt(&gcm, len-16, iv, sizeof(iv), nullptr, 0,
            packet+len-16, 16, packet, scratch);
    if (rc != 0) {
        gwTrace("7.5 GCM verification failed i=%d rc=%d", index, rc);
        return false;
    }
    if (index == 0) {
        uint32_t seq = 0;
        for (int i = 0; i < 4; i++) seq = (seq << 8) | scratch[i];
        if (seq <= accepted || seq > sequence || scratch[4] > 3) return reject("stale sequence or bad rotation");
        discard();
        part = LittleFS.open(tmpPath, "w");
        if (!part) return reject("LittleFS open failed");
        accepted = seq;
        rotation = scratch[4];
        memcpy(frameId, id, sizeof(frameId));
        gwTrace("7.5 receive start heap=%u max=%u", (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMaxAllocHeap());
    } else if (!part || part.write(scratch, bytes) != bytes) {
        discard();
        return reject("LittleFS write failed");
    }
    if (index && index % 50 == 0) gwTrace("7.5 received %d/200", index);
    nextChunk = index + 1;
    lastPacket = millis();
    if (index == chunks) {
        part.close();
        File check = LittleFS.open(tmpPath, "r");
        bool complete = check && check.size() == COLOR_BUF_LEN;
        check.close();
        if (!complete || !LittleFS.rename(tmpPath, EPD_COLOR_FILE)) {
            discard();
            return reject(complete ? "LittleFS rename failed" : "incomplete file");
        }
        nextChunk = 0;
        ready.store(true);
        gwTrace("7.5 frame verified and saved (96000 bytes)");
    }
    char ack[48];
    snprintf(ack, sizeof(ack), "ack|%s|%d", id, index);
    if (!sign(ack, proof)) return reject("ack signing failed");
    return true;
}

void panel75Display() {
    if (!ready.load()) return;
    setScreenRotation(rotation);
    g_colorStreamed = g_frameFresh = g_frameUnchanged = false;
    useColorBuf = true;
    gwTrace("7.5 SPI refresh starting");
    smartDisplay(nullptr);
    displayMarkShowsCachedFrame(true);
    ready.store(false);
    notify = true;
    gwTrace("7.5 display cycle returned");
}
