// BLE Central for the ink-gateway, ported from m61/ink-gateway/ble_central.c
// to NimBLE-Arduino on ESP32-C3. The ink-tag V2 protocol (ink_protocol.cpp)
// is untouched: this file only provides the 4 BLE hooks it needs.
#include <Arduino.h>
#include <NimBLEDevice.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/semphr.h>
#include "gateway_hal.h"
#include "ink_protocol.h"

// ink-tag GATT UUIDs (same as the BL618 gateway / ink-tag firmware).
static NimBLEUUID SVC_UUID("62750001-d828-918d-fb46-b6c11c675aec");
static NimBLEUUID CMD_UUID("62750002-d828-918d-fb46-b6c11c675aec");
static NimBLEUUID VER_UUID("62750003-d828-918d-fb46-b6c11c675aec");

static NimBLEClient* clients[INK_SLOT_MAX] = { nullptr, nullptr };
static NimBLERemoteCharacteristic* cmdChars[INK_SLOT_MAX] = { nullptr, nullptr };
static bool connecting[INK_SLOT_MAX] = { false, false };
static String scannedMac[INK_SLOT_MAX] = { "", "" };
static bool bleInited = false;
static unsigned long lastScanStart = 0;

// Connect requests are queued by the scan callback (which runs in the NimBLE
// host context, where starting a GATT connect can deadlock) and processed by a
// dedicated task.
struct ConnectReq { int slot; NimBLEAddress addr; String name; };
#define CONN_Q_SIZE (INK_SLOT_MAX + 2)  // ring buffer: room for both tags at once
static ConnectReq g_connQ[CONN_Q_SIZE];
static volatile int g_connHead = 0, g_connTail = 0;
static SemaphoreHandle_t g_connSem = NULL;

// Duty-cycled scanning: scan SCAN_MS every SCAN_PERIOD_MS when not all slots busy.
static const uint32_t SCAN_MS = 1000;
static const uint32_t SCAN_PERIOD_MS = 6000;

static void connectTask(void* arg);

static int slot_of_char(NimBLERemoteCharacteristic* c) {
    for (int i = 0; i < INK_SLOT_MAX; i++) if (cmdChars[i] == c) return i;
    return -1;
}

static void notifyCB(NimBLERemoteCharacteristic* pChar, uint8_t* pData, size_t length, bool /*isNotify*/) {
    int slot = slot_of_char(pChar);
    if (slot >= 0 && length > 0) ink_on_notify((uint8_t)slot, pData, (uint16_t)length);
}

// Scan callbacks: filter by advertised name prefix, assign a free slot, connect.
class ScanCB : public NimBLEAdvertisedDeviceCallbacks {
    void onResult(NimBLEAdvertisedDevice* dev) override {
        if (!dev->haveName()) return;
        String name = dev->getName().c_str();
        if (!(name.startsWith("IKT_") || name.startsWith("InkTag_"))) return;

        String mac = dev->getAddress().toString().c_str();
        // De-dup against already assigned slots.
        for (int i = 0; i < INK_SLOT_MAX; i++) {
            if (scannedMac[i].length() && scannedMac[i].equalsIgnoreCase(mac)) return;
        }
        int slot = -1;
        for (int i = 0; i < INK_SLOT_MAX; i++) {
            if (!clients[i] && !connecting[i]) { slot = i; break; }
        }
        if (slot < 0) { NimBLEDevice::getScan()->stop(); return; }

        connecting[slot] = true;
        scannedMac[slot] = mac;
        strncpy(g_slots[slot].name, name.c_str(), sizeof(g_slots[slot].name) - 1);
        strncpy(g_slots[slot].mac, mac.c_str(), sizeof(g_slots[slot].mac) - 1);
        g_slots[slot].rssi = dev->getRSSI();
        LOG_I("inktag found slot=%d: %s %s, queuing connect\r\n", slot, mac.c_str(), name.c_str());
        NimBLEDevice::getScan()->stop();  // must stop before connecting

        int next = (g_connHead + 1) % CONN_Q_SIZE;
        if (next == g_connTail) {
            connecting[slot] = false;
            scannedMac[slot] = "";  // allow rediscovery instead of blocking this MAC forever
            return;
        }
        g_connQ[g_connHead].slot = slot;
        g_connQ[g_connHead].addr = dev->getAddress();
        g_connQ[g_connHead].name = name;
        g_connHead = next;
        if (g_connSem) xSemaphoreGive(g_connSem);
    }
};

// Runs GATT connect/discover/subscribe off the NimBLE host callback context.
static void connectTask(void* arg) {
    (void)arg;
    while (1) {
        if (xSemaphoreTake(g_connSem, portMAX_DELAY) != pdTRUE) continue;
        while (g_connTail != g_connHead) {
            ConnectReq req = g_connQ[g_connTail];
            g_connTail = (g_connTail + 1) % CONN_Q_SIZE;
            int slot = req.slot;
            NimBLEClient* client = NimBLEDevice::createClient(req.addr);
            clients[slot] = client;
            bool ok = client->connect();
            if (ok) {
                NimBLERemoteService* svc = client->getService(SVC_UUID);
                NimBLERemoteCharacteristic* cmd = svc ? svc->getCharacteristic(CMD_UUID) : nullptr;
                if (cmd) {
                    cmdChars[slot] = cmd;
                    if (cmd->canNotify()) {
                        bool sub = cmd->subscribe(true, notifyCB, true);  // wait for CCCD write ack
                        LOG_I("subscribe slot=%d: %s\r\n", slot, sub ? "ok" : "failed");
                    }
                    // Match the M61 gateway: give the tag time to enable notifications
                    // before the first HELLO command, otherwise HELLO times out.
                    vTaskDelay(pdMS_TO_TICKS(200));
                    connecting[slot] = false;
                    LOG_I("connected slot=%d, starting protocol\r\n", slot);
                    ink_protocol_start((uint8_t)slot);
                    if (g_slots[slot].ready) continue;
                    // Handshake failed (e.g. HELLO timeout): drop the link so the slot
                    // can be rediscovered and retried instead of staying stuck.
                    LOG_E("protocol start failed slot=%d, dropping link\r\n", slot);
                    cmdChars[slot] = nullptr;
                } else {
                    LOG_E("service/cmd not found slot=%d\r\n", slot);
                }
            } else {
                LOG_E("connect failed slot=%d\r\n", slot);
            }
            client->disconnect();
            NimBLEDevice::deleteClient(client);
            clients[slot] = nullptr; connecting[slot] = false; scannedMac[slot] = "";
        }
    }
}

static ScanCB scanCb;

static void startScan() {
    if (!bleInited) return;
    NimBLEScan* scan = NimBLEDevice::getScan();
    scan->setAdvertisedDeviceCallbacks(&scanCb, false);
    scan->setDuplicateFilter(false);
    scan->setActiveScan(true);
    scan->setInterval(100);
    scan->setWindow(50);
    // 3-arg overload is non-blocking (the 2-arg one waits for the scan to finish).
    scan->start(SCAN_MS / 1000, nullptr, false);
    lastScanStart = millis();
}

void ble_central_init() {
    if (bleInited) return;
    NimBLEDevice::init("InkGW");
    NimBLEDevice::setPower(ESP_PWR_LVL_P9);
    NimBLEDevice::setMTU(247);
    g_connSem = xSemaphoreCreateBinary();
    xTaskCreate(connectTask, "gwble", 6144, NULL, 5, NULL);
    bleInited = true;
    LOG_I("BLE central init done\r\n");
    startScan();
}

// Called periodically from the main loop: restart duty-cycled scanning and
// recycle disconnected clients.
void ble_central_pump() {
    if (!bleInited) return;
    for (int i = 0; i < INK_SLOT_MAX; i++) {
        // Never touch a slot while connectTask is still connecting it (that would
        // delete the client out from under connectTask → double free / heap corruption).
        if (clients[i] && !connecting[i] && !clients[i]->isConnected()) {
            LOG_I("slot=%d disconnected, recycling\r\n", i);
            cmdChars[i] = nullptr;
            NimBLEDevice::deleteClient(clients[i]);
            clients[i] = nullptr;
            scannedMac[i] = "";
            ink_slot_reset((uint8_t)i);
        }
    }
    bool allBusy = true;
    for (int i = 0; i < INK_SLOT_MAX; i++) if (!clients[i] && !connecting[i]) allBusy = false;
    if (!allBusy && !NimBLEDevice::getScan()->isScanning() && (millis() - lastScanStart >= SCAN_PERIOD_MS)) {
        startScan();
    }
}

// ---- HAL hooks used by ink_protocol.cpp ----
extern "C" int ble_write_command(uint8_t slot, const uint8_t* data, uint16_t len) {
    if (slot >= INK_SLOT_MAX || !cmdChars[slot]) return -1;
    // false = Write Without Response (matches bt_gatt_write_without_response).
    cmdChars[slot]->writeValue(data, len, false);
    return 0;
}
extern "C" int ble_is_ready(uint8_t slot) {
    return (slot < INK_SLOT_MAX && clients[slot] && clients[slot]->isConnected()) ? 1 : 0;
}
extern "C" int ble_slot_by_dev(const char* dev) {
    if (!dev) return -1;
    for (int i = 0; i < INK_SLOT_MAX; i++) {
        if (clients[i] && (scannedMac[i].equalsIgnoreCase(dev) || String(g_slots[i].name).equalsIgnoreCase(dev))) return i;
    }
    return -1;
}
extern "C" int ble_read_rssi(uint8_t slot) {
    if (slot >= INK_SLOT_MAX || !clients[slot] || !clients[slot]->isConnected()) return 0;
    return clients[slot]->getRssi();
}
