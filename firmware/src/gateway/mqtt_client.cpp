// Minimal MQTT 3.1.1 client over Arduino WiFiClient for the ink-gateway.
// Only what the gateway needs: CONNECT (user/pass), SUBSCRIBE, PUBLISH QoS0,
// PINGREQ. The command/JSON logic is ported from m61/ink-gateway/mqtt_client.c.
#include <Arduino.h>
#include <WiFi.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

#include "mqtt_client.h"
#include "panel75.h"
#include "diagnostics.h"
#include <mbedtls/base64.h>
#include "ble_central.h"
#include "ink_protocol.h"
#include "render.h"
#include "gateway_hal.h"

static WiFiClient mqttTcp;
static bool mqttConnected = false;
static volatile uint32_t g_heartbeat_sec = 5;
// Buffers are allocated when the gateway starts (not static BSS) so the
// display firmware keeps its heap when gateway mode is off.
#define MQTT_B64_MAX  1024
#define MQTT_RAW_MAX  800
#define MQTT_CMD_MAX  2048
#define MQTT_BODY_MAX 2048
static char*    g_img_b64 = NULL;
static uint8_t* g_img_raw = NULL;
static char*    s_cmd_buf = NULL;
static uint8_t* s_body    = NULL;

extern int hb_cfg_load(uint32_t* sec);
extern int hb_cfg_save(uint32_t sec);
extern int wifi_is_ready(void);

// ---------------- MQTT packet helpers ----------------
static void mqtt_send(const uint8_t* data, size_t len) {
    const size_t sent = mqttTcp.write(data, len);
    if (sent != len) {
        gwTrace("MQTT short write %u/%u, reconnecting", (unsigned)sent, (unsigned)len);
        mqttTcp.stop();
        mqttConnected = false;
        gwMqttConnected(false);
    }
    // WiFiClient::flush() discards incoming data, including a queued command.
}
static uint16_t mqtt_encode_len(uint8_t* buf, size_t len) {
    uint16_t n = 0;
    do {
        uint8_t digit = len % 128;
        len /= 128;
        if (len) digit |= 0x80;
        buf[n++] = digit;
    } while (len);
    return n;
}
static void pub_raw(const char* topic, const char* payload) {
    if (!mqttConnected || !mqttTcp.connected()) return;
    size_t tl = strlen(topic), pl = strlen(payload);
    uint8_t hdr[5];
    hdr[0] = 0x30; // PUBLISH QoS0
    uint16_t rlen = mqtt_encode_len(hdr + 1, 2 + tl + pl);
    uint8_t rem[2 + 512]; // topic len (2) + topic; payload written separately
    if (2 + tl > sizeof(rem)) return;
    rem[0] = (tl >> 8) & 0xFF; rem[1] = tl & 0xFF;
    memcpy(rem + 2, topic, tl);
    mqtt_send(hdr, 1 + rlen);
    if (mqttConnected) mqtt_send(rem, 2 + tl);
    if (mqttConnected) mqtt_send((const uint8_t*)payload, pl);
}
static void mqtt_connect_packet() {
    String cid = String("inkgw-") + MQTT_GW_ID;
    size_t clen = cid.length(), ulen = strlen(MQTT_USER), plen = strlen(MQTT_PASS);
    uint8_t variable[128];
    size_t vlen = 0;
    if (16 + clen + ulen + plen > sizeof(variable)) {
        Serial.println("[MQTT] connect packet too large");
        return;
    }
    variable[vlen++] = 0x00; variable[vlen++] = 0x04; // protocol name length = 4
    variable[vlen++] = 'M'; variable[vlen++] = 'Q'; variable[vlen++] = 'T'; variable[vlen++] = 'T';
    variable[vlen++] = 0x04; // MQTT protocol level 3.1.1
    variable[vlen++] = 0xC2; // CONNECT flags: user(0x80) + pass(0x40) + clean session(0x02)
    variable[vlen++] = 0x00; variable[vlen++] = 0x3C; // keepalive 60s
    variable[vlen++] = (clen >> 8) & 0xFF; variable[vlen++] = clen & 0xFF;
    memcpy(variable + vlen, cid.c_str(), clen); vlen += clen;
    variable[vlen++] = (ulen >> 8) & 0xFF; variable[vlen++] = ulen & 0xFF;
    memcpy(variable + vlen, MQTT_USER, ulen); vlen += ulen;
    variable[vlen++] = (plen >> 8) & 0xFF; variable[vlen++] = plen & 0xFF;
    memcpy(variable + vlen, MQTT_PASS, plen); vlen += plen;
    uint8_t hdr[5];
    hdr[0] = 0x10;
    uint16_t rlen = mqtt_encode_len(hdr + 1, vlen);
    mqtt_send(hdr, 1 + rlen);
    mqtt_send(variable, vlen);
}
static void mqtt_subscribe_packet() {
    const char* topic = MQTT_TOPIC_CMD;
    size_t tl = strlen(topic);
    uint8_t pkt[64];
    size_t n = 0;
    pkt[n++] = 0x82; // SUBSCRIBE QoS0
    pkt[n++] = 2 + 2 + tl + 1; // remaining len (pid + topiclen + topic + qos)
    pkt[n++] = 0x00; pkt[n++] = 0x01; // packet id
    pkt[n++] = (tl >> 8) & 0xFF; pkt[n++] = tl & 0xFF;
    memcpy(pkt + n, topic, tl); n += tl;
    pkt[n++] = 0x00; // QoS0
    mqtt_send(pkt, n);
}
static void mqtt_ping() { uint8_t p[2] = {0xC0, 0x00}; mqtt_send(p, 2); }

// ---------------- JSON / base64 (ported verbatim) ----------------
static int json_str(const char* json, const char* key, char* out, int out_max) {
    char full[40]; const char *p, *s, *e;
    snprintf(full, sizeof(full), "\"%s\":", key);
    p = strstr(json, full); if (!p) return -1;
    p += strlen(full); if (*p != '"') return -1;
    s = p + 1; e = strchr(s, '"'); if (!e) return -1;
    int nn = (int)(e - s); if (nn > out_max - 1) nn = out_max - 1;
    memcpy(out, s, nn); out[nn] = '\0'; return 0;
}
static int json_int(const char* json, const char* key, int* out) {
    char full[40]; const char *p;
    snprintf(full, sizeof(full), "\"%s\":", key);
    p = strstr(json, full); if (!p) return -1;
    p += strlen(full);
    while (*p == ' ' || *p == '\t') p++;
    bool quoted = (*p == '"');
    if (quoted) p++;
    char* e = NULL;
    long v = strtol(p, &e, 10);
    if (e == p) return -1;
    *out = (int)v;
    return 0;
}
static int b64_decode(const char* in, uint8_t* out, int out_max) {
    static const char tbl[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    int len = (int)strlen(in), val = 0, bits = 0, j = 0;
    for (int i = 0; i < len; i++) {
        char c = in[i]; if (c == '=') break;
        const char* p = strchr(tbl, c); if (!p) continue;
        val = (val << 6) | (int)(p - tbl); bits += 6;
        if (bits >= 8) { bits -= 8; if (j >= out_max) return -1; out[j++] = (uint8_t)((val >> bits) & 0xFF); }
    }
    return j;
}

static void handle_command(const char* msg, int len) {
    if (!s_cmd_buf) return;
    char* buf = s_cmd_buf;
    char cmd[32] = "", dev[64] = "";
    uint8_t slot;
    if (len > MQTT_CMD_MAX - 1) len = MQTT_CMD_MAX - 1;
    memcpy(buf, msg, len); buf[len] = '\0';
    if (json_str(buf, "cmd", cmd, sizeof(cmd)) != 0) { gwTrace("MQTT invalid command"); return; }
    json_str(buf, "dev", dev, sizeof(dev));
    // A local panel packet must never fall through to the BLE slot-0 default.
    if (strcmp(cmd, "lcd") == 0) {
        char id[26], proof[65] = {};
        int index = -1;
        if (json_str(buf, "id", id, sizeof(id)) || strlen(id) != 24 ||
            strspn(id, "0123456789abcdef") != 24 || json_int(buf, "i", &index)) {
            gwTrace("lcd: invalid header");
            return;
        }
        size_t n = 0;
        bool decoded = json_str(buf, "data", g_img_b64, MQTT_B64_MAX) == 0 &&
            mbedtls_base64_decode(g_img_raw, MQTT_RAW_MAX, &n, (const uint8_t *)g_img_b64, strlen(g_img_b64)) == 0;
        if (!decoded) gwTrace("lcd: Base64 decode failed i=%d", index);
        bool ok = decoded && panel75Receive(id, index, g_img_raw, n, (uint8_t *)g_img_b64, proof);
        char reply[192];
        snprintf(reply, sizeof(reply), "{\"cmd\":\"lcd\",\"id\":\"%s\",\"i\":%d,\"ok\":%s,\"proof\":\"%s\"}",
                 id, index, ok ? "true" : "false", ok ? proof : "");
        pub_raw(MQTT_TOPIC_RESP, reply);
        return;
    }
    int s = ble_slot_by_dev(dev[0] ? dev : NULL);
    slot = (uint8_t)(s < 0 ? 0 : s);

    if (strcmp(cmd, "refresh") == 0 || strcmp(cmd, "set_mode") == 0) {
        LOG_I("cmd: %s slot=%d\r\n", cmd, slot);
        ink_refresh_now(slot);
        strncpy(g_slots[slot].content, "calendar", sizeof(g_slots[slot].content) - 1);
        mqtt_publish_resp(cmd, 1);
    } else if (strcmp(cmd, "clear") == 0) {
        ink_clear(slot);
        strncpy(g_slots[slot].content, "clear", sizeof(g_slots[slot].content) - 1);
        mqtt_publish_resp("clear", 1);
    } else if (strcmp(cmd, "list") == 0) {
        mqtt_publish_status();
        mqtt_publish_resp("list", 1);
    } else if (strcmp(cmd, "img_b") == 0) {
        ink_image_begin(slot);
        if (json_str(buf, "content", g_slots[slot].content, sizeof(g_slots[slot].content)) != 0)
            strncpy(g_slots[slot].content, "image", sizeof(g_slots[slot].content) - 1);
        mqtt_publish_resp("img_b", 1);
    } else if (strcmp(cmd, "img_c") == 0) {
        int ok = 0;
        if (g_img_b64 && g_img_raw && json_str(buf, "data", g_img_b64, MQTT_B64_MAX) == 0) {
            int n = b64_decode(g_img_b64, g_img_raw, MQTT_RAW_MAX);
            if (n > 0) {
                int rc = ink_image_append(slot, g_img_raw, (uint16_t)n);
                if (rc == 0) ok = 1;
                else LOG_E("img_c append fail slot=%d rc=%d n=%d\r\n", slot, rc, n);
            }
        } else {
            LOG_E("img_c bad payload\r\n");
        }
        mqtt_publish_resp("img_c", ok);  // ack each chunk (server waits)
    } else if (strcmp(cmd, "img_e") == 0) {
        ink_image_end(slot);
        mqtt_publish_resp("img_e", 1);
    } else if (strcmp(cmd, "set_hb") == 0) {
        int sec = 0;
        if (json_int(buf, "sec", &sec) == 0) {
            if (sec < 2) sec = 2; if (sec > 55) sec = 55;
            g_heartbeat_sec = (uint32_t)sec; hb_cfg_save((uint32_t)sec);
            LOG_I("cmd: set_hb %d (saved)\r\n", sec);
            mqtt_publish_resp("set_hb", 1);
        } else mqtt_publish_resp("set_hb", 0);
    } else {
        LOG_I("cmd: unknown %s\r\n", cmd);
        mqtt_publish_resp("unknown", 0);
    }
}

void mqtt_publish_status(void) {
    char json[1024]; int pos = 0, first = 1;
    pos += snprintf(json + pos, sizeof(json) - pos, "{\"gw\":\"%s\",\"online\":true,\"hb\":%u,\"devices\":[", MQTT_GW_ID, (unsigned)g_heartbeat_sec);
    for (int i = 0; i < INK_SLOT_MAX; i++) {
        ink_slot_t* c = &g_slots[i];
        if (!c->ready || !c->name[0]) continue;
        int cw = 0, ch = 0;
        if (c->screen_vw > 0 && c->screen_vh > 0) render_canvas_size(c->screen_vw, c->screen_vh, c->screen_transform, &cw, &ch);
        pos += snprintf(json + pos, sizeof(json) - pos,
            "%s{\"name\":\"%s\",\"mac\":\"%s\",\"w\":%d,\"h\":%d,\"content\":\"%s\"",
            first ? "" : ",", c->name, c->mac, cw, ch, c->content[0] ? c->content : "none");
        if (c->battery_mv > 0) pos += snprintf(json + pos, sizeof(json) - pos, ",\"battery_mv\":%u,\"battery_pct\":%d", (unsigned)c->battery_mv, (int)c->battery_pct);
        if (c->rssi != 0) pos += snprintf(json + pos, sizeof(json) - pos, ",\"rssi\":%d", (int)c->rssi);
        pos += snprintf(json + pos, sizeof(json) - pos, "}"); first = 0;
    }
    char presence[181];
    if (panel75Presence(presence, sizeof(presence))) {
        pos += snprintf(json + pos, sizeof(json) - pos, "],\"p75\":\"%s\"}", presence);
    } else {
        pos += snprintf(json + pos, sizeof(json) - pos, "]}");
    }
    if (pos >= (int)sizeof(json)) { gwTrace("MQTT status too large"); return; }
    pub_raw(MQTT_TOPIC_STATUS, json);
}
void mqtt_publish_resp(const char* cmd, int ok) {
    char json[256];
    snprintf(json, sizeof(json), "{\"gw\":\"%s\",\"cmd\":\"%s\",\"ok\":%s}", MQTT_GW_ID, cmd, ok ? "true" : "false");
    pub_raw(MQTT_TOPIC_RESP, json);
}

// ---------------- Incoming packet parsing ----------------
static uint32_t read_len(uint8_t* buf, int* idx) {
    uint32_t mult = 1, value = 0; uint8_t digit;
    do { digit = buf[(*idx)++]; value += (digit & 0x7F) * mult; mult *= 128; } while (digit & 0x80);
    return value;
}
static void on_publish(uint8_t* payload, size_t len) {
    if (len < 2) return;
    size_t tl = (payload[0] << 8) | payload[1];
    if (2 + tl + 1 > len) return;
    const char* topic = (const char*)payload + 2;
    if (tl == strlen(MQTT_TOPIC_CMD) && memcmp(topic, MQTT_TOPIC_CMD, tl) == 0) {
        const char* body = (const char*)payload + 2 + tl;
        size_t pl = len - 2 - tl;
        if (pl >= 2 && body[0] == '{') { // only JSON commands
            handle_command(body, (int)pl);
        }
    }
}
// Blocking-read one byte (with timeout). The old parser checked available() before
// every byte and returned mid-packet when a TCP segment was split; re-entering then
// started parsing in the middle of the payload and dropped/garbled MQTT messages.
static int mqtt_read_byte(uint32_t timeout_ms) {
    unsigned long t0 = millis();
    while (mqttTcp.connected()) {
        if (mqttTcp.available()) return mqttTcp.read();
        if (millis() - t0 >= timeout_ms) return -1;
        delay(1);
    }
    return -1;
}

static void mqtt_abort_stream(const char *why) {
    gwTrace("MQTT %s - closing socket to resync", why);
    mqttTcp.stop();
    mqttConnected = false;
}

static void pump_incoming() {
    if (!s_body) return;
    while (mqttTcp.connected()) {
        if (mqttTcp.available() < 1) return;  // wait for the next packet start
        int first = mqtt_read_byte(5000);
        if (first < 0) { mqtt_abort_stream("header timeout"); return; }
        uint8_t type = (uint8_t)first & 0xF0;

        uint32_t rem = 0, mult = 1;
        bool ok = false;
        for (int i = 0; i < 4; i++) {
            int db = mqtt_read_byte(5000);
            if (db < 0) { mqtt_abort_stream("length timeout"); return; }
            rem += (uint32_t)(db & 0x7F) * mult;
            mult *= 128;
            if (!(db & 0x80)) { ok = true; break; }
        }
        if (!ok) { mqtt_abort_stream("bad length"); return; }
        if (rem > MQTT_BODY_MAX) {  // unexpected; drain safely
            gwTrace("MQTT oversized packet %u bytes", (unsigned)rem);
            for (uint32_t i = 0; i < rem; i++) {
                if (mqtt_read_byte(5000) < 0) { mqtt_abort_stream("drain timeout"); return; }
            }
            continue;
        }
        uint32_t got = 0;
        while (got < rem) {
            int b = mqtt_read_byte(5000);
            if (b < 0) {
                LOG_E("mqtt body timeout got %u/%u\r\n", (unsigned)got, (unsigned)rem);
                mqtt_abort_stream("body incomplete");
                return;
            }
            s_body[got++] = (uint8_t)b;
        }
        if (type == 0x30) on_publish(s_body, got);
        if (type == 0x90) {
            if (got == 3 && s_body[2] <= 2) {
                gwTrace("MQTT command subscription confirmed");
            } else {
                // Keep the connection alive for telemetry even if the broker denies commands.
                gwTrace("MQTT command subscription failed, check broker ACL");
            }
        }
    }
}

static void mqtt_task(void* arg) {
    (void)arg;
    uint32_t hb;
    if (hb_cfg_load(&hb) == 0 && hb >= 2 && hb <= 55) g_heartbeat_sec = hb;
    unsigned long lastHb = 0, lastPing = 0;
    while (1) {
        panel75Poll();
        if (!wifi_is_ready()) {
            gwMqttConnected(false);
            mqttConnected = false;
            delay(1000);
            continue;
        }
        if (!mqttConnected || !mqttTcp.connected()) {
            gwMqttConnected(false);
            if (mqttConnected) {
                LOG_E("MQTT connection lost, reconnecting\r\n");
                mqttConnected = false;
                delay(500);
            }
            mqttTcp.stop();
            if (mqttTcp.connect(MQTT_HOST, MQTT_PORT)) {
                mqtt_connect_packet();
                // Wait for and validate CONNACK (0x20 0x02 flags rc) before claiming success.
                unsigned long t0 = millis();
                while (mqttTcp.connected() && mqttTcp.available() < 4 && (millis() - t0) < 3000) delay(10);
                bool connackOk = false;
                uint8_t rcode = 0xFF;
                if (mqttTcp.connected() && mqttTcp.available() >= 4) {
                    uint8_t ca[4];
                    for (int i = 0; i < 4; i++) ca[i] = (uint8_t)mqttTcp.read();
                    if (ca[0] == 0x20 && ca[1] == 0x02) {
                        connackOk = (ca[3] == 0);
                        rcode = ca[3];
                    }
                }
                if (!connackOk) {
                    gwTrace("MQTT CONNACK failed (rc=%u, connected=%d)\r\n",
                          (unsigned)rcode, mqttTcp.connected() ? 1 : 0);
                    mqttTcp.stop();
                    mqttConnected = false;
                    delay(3000);
                    continue;
                }
                mqttTcp.setNoDelay(true);
                mqttConnected = true;
                gwMqttConnected(true);
                // SUBACK/PINGRESP/PUBLISH are parsed by pump_incoming().
                mqtt_subscribe_packet();
                if (!mqttConnected) continue;
                mqtt_publish_status();
                if (!mqttConnected) continue;
                lastHb = lastPing = millis();
                LOG_I("MQTT connected to %s:%d as %s (heap %u)\r\n", MQTT_HOST, MQTT_PORT, MQTT_GW_ID, (unsigned)ESP.getFreeHeap());
            } else {
                mqttConnected = false;
                gwTrace("MQTT connect failed, retry\r\n");
                delay(3000); continue;
            }
        }
        pump_incoming();
        if (!mqttConnected) continue;
        unsigned long now = millis();
        if (now - lastPing > 30000) { mqtt_ping(); lastPing = now; }
        if (now - lastHb > g_heartbeat_sec * 1000UL) { mqtt_publish_status(); lastHb = now; }
        delay(10);
    }
}

void mqtt_client_start(void) {
    if (!g_img_b64) g_img_b64 = (char *)malloc(MQTT_B64_MAX);
    if (!g_img_raw) g_img_raw = (uint8_t *)malloc(MQTT_RAW_MAX);
    if (!s_cmd_buf) s_cmd_buf = (char *)malloc(MQTT_CMD_MAX);
    if (!s_body)    s_body    = (uint8_t *)malloc(MQTT_BODY_MAX);
    if (!g_img_b64 || !g_img_raw || !s_cmd_buf || !s_body) {
        gwTrace("mqtt buffer alloc failed, free heap %u\r\n", (unsigned)ESP.getFreeHeap());
        return;
    }
    BaseType_t rc = xTaskCreate(mqtt_task, "mqtt", 6144, NULL, 5, NULL);
    if (rc != pdPASS) {
        gwTrace("mqtt task create failed, free heap %u\r\n", (unsigned)ESP.getFreeHeap());
        return;
    }
    LOG_I("mqtt task started (heap %u)\r\n", (unsigned)ESP.getFreeHeap());
}
