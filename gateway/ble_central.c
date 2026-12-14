#include "FreeRTOS.h"
#include "task.h"
#include "semphr.h"
#include <string.h>
#include <stdio.h>

#include "bluetooth.h"
#include "gap.h"
#include "conn.h"
#include "gatt.h"
#include "hci_driver.h"
#include "btble_lib_api.h"
#include "bl616_glb.h"

#include "ble_central.h"
#include "ink_protocol.h"

#define DBG_TAG "BLE"
#include "log.h"

#define ADV_NAME_MAX 32

/* ink-tag GATT UUID（与 ink-tag 固件一致） */
static struct bt_uuid_128 ink_svc_uuid = BT_UUID_INIT_128(BT_UUID_128_ENCODE(0x62750001, 0xd828, 0x918d, 0xfb46, 0xb6c11c675aec));
static struct bt_uuid_128 ink_cmd_uuid = BT_UUID_INIT_128(BT_UUID_128_ENCODE(0x62750002, 0xd828, 0x918d, 0xfb46, 0xb6c11c675aec));
static struct bt_uuid_128 ink_ver_uuid = BT_UUID_INIT_128(BT_UUID_128_ENCODE(0x62750003, 0xd828, 0x918d, 0xfb46, 0xb6c11c675aec));

static struct bt_conn *ink_conn = NULL;
static uint16_t svc_start = 0, svc_end = 0;
static uint16_t cmd_value_handle = 0;
static uint16_t ver_value_handle = 0;
static volatile int g_ble_ready = 0;
static char g_dev_name[32] = { 0 };
static char g_dev_mac[18] = { 0 };

int ble_is_ready(void)
{
    return g_ble_ready;
}

const char *ble_get_device_name(void)
{
    return g_dev_name;
}

const char *ble_get_device_mac(void)
{
    return g_dev_mac;
}

static struct bt_gatt_discover_params disc_svc;
static struct bt_gatt_discover_params disc_chrc;
static struct bt_gatt_subscribe_params sub_params;
static struct bt_gatt_exchange_params mtu_exch;

/* notify 回调：转发给协议层解析 */
static u8_t ink_notify_cb(struct bt_conn *conn, struct bt_gatt_subscribe_params *params,
                          const void *data, u16_t length)
{
    if (data && length) {
        ink_on_notify((const uint8_t *)data, length);
    }
    return BT_GATT_ITER_CONTINUE;
}

static u8_t disc_chrc_cb(struct bt_conn *conn, const struct bt_gatt_attr *attr,
                         struct bt_gatt_discover_params *params);
static u8_t disc_svc_cb(struct bt_conn *conn, const struct bt_gatt_attr *attr,
                        struct bt_gatt_discover_params *params);

/* GATT 动作转发：bt_gatt_discover 的 discover_ongoing 标志在回调返回后才复位，
 * 因此不能在回调里直接发起下一次发现/读，改用任务转发。 */
typedef enum {
    GATT_ACT_NONE = 0,
    GATT_ACT_DISCOVER_CHRC,
    GATT_ACT_SUBSCRIBE,
} gatt_act_t;

static SemaphoreHandle_t gatt_act_sem = NULL;
static volatile gatt_act_t gatt_act = GATT_ACT_NONE;

static void gatt_act_request(gatt_act_t act)
{
    gatt_act = act;
    if (gatt_act_sem) {
        xSemaphoreGive(gatt_act_sem);
    }
}

static void gatt_action_task(void *arg)
{
    (void)arg;
    while (1) {
        if (xSemaphoreTake(gatt_act_sem, portMAX_DELAY) == pdTRUE) {
            gatt_act_t act = gatt_act;
            gatt_act = GATT_ACT_NONE;
            switch (act) {
                case GATT_ACT_DISCOVER_CHRC:
                    disc_chrc.uuid = NULL;
                    disc_chrc.func = disc_chrc_cb;
                    disc_chrc.start_handle = svc_start;
                    disc_chrc.end_handle = svc_end;
                    disc_chrc.type = BT_GATT_DISCOVER_CHARACTERISTIC;
                    if (bt_gatt_discover(ink_conn, &disc_chrc)) {
                        LOG_E("chrc discover failed\r\n");
                    }
                    break;
                case GATT_ACT_SUBSCRIBE:
                    sub_params.notify = ink_notify_cb;
                    sub_params.value_handle = cmd_value_handle;
                    sub_params.ccc_handle = cmd_value_handle + 1;   /* CCCD 通常紧跟在 value 之后 */
                    sub_params.value = BT_GATT_CCC_NOTIFY;
                    if (bt_gatt_subscribe(ink_conn, &sub_params)) {
                        LOG_E("subscribe failed\r\n");
                        break;
                    }
                    LOG_I("subscribed to COMMAND notify\r\n");
                    vTaskDelay(pdMS_TO_TICKS(200));   /* 等订阅建立 */
                    g_ble_ready = 1;
                    ink_protocol_start();
                    break;
                default:
                    break;
            }
        }
    }
}

/* BLE/WiFi 共享 EM 内存配置 */
int btblecontroller_em_config(void)
{
    extern uint8_t __LD_CONFIG_EM_SEL;
    volatile uint32_t em_size = (uint32_t)&__LD_CONFIG_EM_SEL;

    if (em_size == 0) {
        GLB_Set_EM_Sel(GLB_WRAM160KB_EM0KB);
    } else if (em_size == 32 * 1024) {
        GLB_Set_EM_Sel(GLB_WRAM128KB_EM32KB);
    } else {
        GLB_Set_EM_Sel(GLB_WRAM96KB_EM64KB);
    }
    return 0;
}

/* ---------------- 扫描 ---------------- */

static bool adv_name_cb(struct bt_data *data, void *user_data)
{
    char *name = (char *)user_data;

    if (data->type == BT_DATA_NAME_SHORTENED || data->type == BT_DATA_NAME_COMPLETE) {
        uint8_t len = data->data_len < (ADV_NAME_MAX - 1) ? data->data_len : (ADV_NAME_MAX - 1);
        memcpy(name, data->data, len);
        name[len] = '\0';
    }
    return true;
}

static void device_found(const bt_addr_le_t *addr, s8_t rssi, u8_t evtype, struct net_buf_simple *buf)
{
    char le_addr[BT_ADDR_LE_STR_LEN];
    char name[ADV_NAME_MAX] = { 0 };

    bt_addr_le_to_str(addr, le_addr, sizeof(le_addr));
    if (buf) {
        bt_data_parse(buf, adv_name_cb, name);
    }

    if (name[0] && (strncmp(name, "IKT_", 4) == 0 || strncmp(name, "InkTag_", 7) == 0)) {
        LOG_I("inktag found: %s %s, connecting...\r\n", le_addr, name);
        strncpy(g_dev_name, name, sizeof(g_dev_name) - 1);
        strncpy(g_dev_mac, le_addr, sizeof(g_dev_mac) - 1);
        bt_le_scan_stop();
        struct bt_conn *conn = bt_conn_create_le(addr, BT_LE_CONN_PARAM_DEFAULT);
        if (!conn) {
            LOG_E("create le failed\r\n");
            bt_le_scan_start(BT_LE_SCAN_ACTIVE, device_found);
        }
    }
}

/* ---------------- 特征发现 ---------------- */

static u8_t disc_chrc_cb(struct bt_conn *conn, const struct bt_gatt_attr *attr,
                         struct bt_gatt_discover_params *params)
{
    struct bt_gatt_chrc *chrc;

    if (!attr) {
        LOG_I("chrc discovery done: cmd=%04x ver=%04x\r\n", cmd_value_handle, ver_value_handle);
        if (cmd_value_handle) {
            gatt_act_request(GATT_ACT_SUBSCRIBE);
        }
        return BT_GATT_ITER_STOP;
    }

    chrc = attr->user_data;
    if (bt_uuid_cmp(chrc->uuid, &ink_cmd_uuid.uuid) == 0) {
        cmd_value_handle = chrc->value_handle;
        LOG_I("COMMAND chrc value=%04x props=%02x\r\n", chrc->value_handle, chrc->properties);
    } else if (bt_uuid_cmp(chrc->uuid, &ink_ver_uuid.uuid) == 0) {
        ver_value_handle = chrc->value_handle;
        LOG_I("VERSION chrc value=%04x props=%02x\r\n", chrc->value_handle, chrc->properties);
    }
    return BT_GATT_ITER_CONTINUE;
}

/* ---------------- 服务发现 ---------------- */

static u8_t disc_svc_cb(struct bt_conn *conn, const struct bt_gatt_attr *attr,
                        struct bt_gatt_discover_params *params)
{
    struct bt_gatt_service_val *svc;

    if (!attr) {
        /* 服务发现全部结束，转发到任务里发起特征发现 */
        if (svc_start) {
            LOG_I("== inktag service [%04x-%04x]\r\n", svc_start, svc_end);
            gatt_act_request(GATT_ACT_DISCOVER_CHRC);
        } else {
            LOG_E("inktag service not found\r\n");
        }
        return BT_GATT_ITER_STOP;
    }

    svc = attr->user_data;
    {
        char str[37];
        bt_uuid_to_str(svc->uuid, str, sizeof(str));
        LOG_I("service uuid=%s [%04x-%04x]\r\n", str, attr->handle, svc->end_handle);
    }

    if (bt_uuid_cmp(svc->uuid, &ink_svc_uuid.uuid) == 0) {
        svc_start = attr->handle;
        svc_end = svc->end_handle;
    }
    return BT_GATT_ITER_CONTINUE;
}

/* ---------------- 写命令特征 ---------------- */

int ble_write_command(const uint8_t *data, uint16_t len)
{
    if (!ink_conn || !cmd_value_handle) {
        return -1;
    }
    return bt_gatt_write_without_response(ink_conn, cmd_value_handle, data, len, false);
}

/* ---------------- 连接回调 ---------------- */

static void mtu_exchanged_cb(struct bt_conn *conn, u8_t err, struct bt_gatt_exchange_params *params)
{
    uint16_t mtu = bt_gatt_get_mtu(conn);
    LOG_I("MTU exchanged: %d (err=%d)\r\n", mtu, err);

    if (err) {
        /* 连接已断，不要再发 GATT 请求；等 disconnected 回调重扫 */
        LOG_E("MTU exchange failed, wait disconnect\r\n");
        return;
    }

    disc_svc.uuid = NULL;   /* 发现所有主服务，逐个比对 UUID */
    disc_svc.func = disc_svc_cb;
    disc_svc.start_handle = 0x0001;
    disc_svc.end_handle = 0xffff;
    disc_svc.type = BT_GATT_DISCOVER_PRIMARY;
    if (bt_gatt_discover(conn, &disc_svc)) {
        LOG_E("service discover failed\r\n");
    }
}

/* 延迟重新扫描：等 BLE 栈彻底清理连接对象，避免重连用到陈旧连接导致断言 */
static void restart_scan_delayed(void)
{
    printf("[DBG] restart_scan enter\r\n");
    vTaskDelay(pdMS_TO_TICKS(800));
    printf("[DBG] restart_scan after delay\r\n");
    bt_le_scan_start(BT_LE_SCAN_ACTIVE, device_found);
    printf("[DBG] restart_scan started\r\n");
}

static void connected(struct bt_conn *conn, u8_t err)
{
    if (err) {
        LOG_E("connect failed err=%d\r\n", err);
        restart_scan_delayed();
        return;
    }

    LOG_I("connected\r\n");
    ink_conn = conn;

    mtu_exch.func = mtu_exchanged_cb;
    if (bt_gatt_exchange_mtu(conn, &mtu_exch)) {
        LOG_E("exchange mtu failed\r\n");
    }
}

static void disconnected(struct bt_conn *conn, u8_t reason)
{
    printf("[DBG] disconnected reason=%d\r\n", reason);
    ink_conn = NULL;
    svc_start = svc_end = 0;
    cmd_value_handle = 0;
    ver_value_handle = 0;
    g_ble_ready = 0;
    restart_scan_delayed();
}

static struct bt_conn_cb conn_callbacks = {
    .connected = connected,
    .disconnected = disconnected,
};

/* ---------------- 使能回调 ---------------- */

static void bt_enable_cb(int err)
{
    if (err) {
        LOG_E("BLE enable failed %d\r\n", err);
        return;
    }
    bt_conn_cb_register(&conn_callbacks);
    LOG_I("BLE enabled, start scan\r\n");
    if (bt_le_scan_start(BT_LE_SCAN_ACTIVE, device_found)) {
        LOG_E("scan start failed\r\n");
    }
}

void ble_central_init(void)
{
    gatt_act_sem = xSemaphoreCreateBinary();
    xTaskCreate(gatt_action_task, "gattact", 8192, NULL, 15, NULL);

    btble_controller_init(configMAX_PRIORITIES - 1);
    hci_driver_init();
    bt_enable(bt_enable_cb);
}
