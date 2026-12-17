#include "FreeRTOS.h"
#include "task.h"
#include "semphr.h"
#include <string.h>
#include <stdio.h>

#include "ink_protocol.h"
#include "ble_central.h"
#include "render.h"
#include "ntp.h"

#define DBG_TAG "INK"
#include "log.h"

#define RESP_BUF_MAX 512

/* 屏幕配置（从 GET_SCREEN_PROFILE 解析） */
static uint16_t g_screen_w = 0, g_screen_h = 0;
static uint16_t g_screen_vw = 0, g_screen_vh = 0;
static uint16_t g_screen_vx = 0, g_screen_vy = 0;
static uint8_t g_screen_color = 0;
static uint8_t g_screen_transform = 0;

/* 图片帧缓冲（2bpp 索引色，最大支持 4.2寸 400x300） */
#define IMG_MAX ((400 * 300 + 3) / 4)
static uint8_t g_canvas[IMG_MAX];     /* 画布缓冲区（服务端 2bpp 数据） */
static uint8_t g_img[IMG_MAX];        /* 设备满幅缓冲区 */

static SemaphoreHandle_t g_resp_sem = NULL;
static volatile uint8_t g_tx = 0;
static volatile uint8_t g_resp_opcode = 0;
static volatile uint8_t g_resp_tx = 0;
static volatile uint8_t g_resp_status = 0;
static volatile uint16_t g_resp_len = 0;
static uint8_t g_resp_buf[RESP_BUF_MAX];

static uint16_t g_write_payload = 237;   /* HELLO 握手协商的写负载大小 */
static uint16_t g_frame_size = 244;      /* HELLO 握手协商的帧大小 */

static SemaphoreHandle_t g_clock_sem = NULL;
static TaskHandle_t g_clock_task_handle = NULL;

/* 待执行的异步动作（避免在 mqtt_task 里同步阻塞 BLE 传输） */
typedef enum {
    PENDING_NONE = 0,
    PENDING_CLEAR,
    PENDING_IMAGE,
} pending_act_t;
static volatile pending_act_t g_pending = PENDING_NONE;

static uint32_t g_img_rx_len = 0;

extern int wifi_is_ready(void);

static void ink_do_calendar(void);
static void ink_do_clear(void);
static void ink_do_image_end(void);
static void ink_clock_task(void *arg);

void ink_protocol_init(void)
{
    g_resp_sem = xSemaphoreCreateBinary();
    g_clock_sem = xSemaphoreCreateBinary();
}

/* BLE notify 回调：解析响应帧 [opcode, tx, status] + payload，
 * 事件帧 [opcode(>=0xE0), 0, status, origin_opcode, origin_tx] + payload
 */
void ink_on_notify(const uint8_t *data, uint16_t len)
{
    uint8_t opcode, tx, status;

    if (len < 3) {
        return;
    }
    opcode = data[0];
    tx = data[1];
    status = data[2];

    if (opcode >= 0xE0) {
        if (len < 5) {
            return;
        }
        LOG_I("[EVT] op=0x%02x status=0x%02x origin=0x%02x tx=%d\r\n",
              opcode, status, data[3], data[4]);
        return;
    }

    if (opcode == g_resp_opcode && tx == g_resp_tx) {
        uint16_t pl = len - 3;
        if (pl > RESP_BUF_MAX) {
            pl = RESP_BUF_MAX;
        }
        memcpy(g_resp_buf, data + 3, pl);
        g_resp_len = pl;
        g_resp_status = status;
        if (g_resp_sem) {
            xSemaphoreGive(g_resp_sem);
        }
    }
}

/* 发送命令并停等响应（指定事务号），返回 status（0=OK） */
static int ink_command_tx(uint8_t opcode, const uint8_t *payload, uint16_t payload_len,
                          uint8_t *resp, uint16_t *resp_len, uint32_t timeout_ms, uint8_t tx)
{
    uint8_t packet[3 + RESP_BUF_MAX];

    if (payload_len > RESP_BUF_MAX) {
        return -1;
    }

    packet[0] = opcode;
    packet[1] = tx;
    packet[2] = 0x10;   /* wire_flags = FRAME_TAG | NONE */
    if (payload_len) {
        memcpy(packet + 3, payload, payload_len);
    }

    g_resp_opcode = opcode;
    g_resp_tx = tx;
    g_resp_len = 0;

    if (ble_write_command(packet, 3 + payload_len) != 0) {
        LOG_E("ble write fail op=0x%02x\r\n", opcode);
        return -2;
    }

    if (xSemaphoreTake(g_resp_sem, pdMS_TO_TICKS(timeout_ms)) != pdTRUE) {
        LOG_E("cmd timeout op=0x%02x\r\n", opcode);
        return -3;
    }

    if (resp && resp_len) {
        *resp_len = g_resp_len;
        if (g_resp_len) {
            memcpy(resp, g_resp_buf, g_resp_len);
        }
    }
    return g_resp_status;
}

/* 发送命令（自动分配事务号），返回 status（0=OK） */
int ink_command(uint8_t opcode, const uint8_t *payload, uint16_t payload_len,
                uint8_t *resp, uint16_t *resp_len, uint32_t timeout_ms)
{
    uint8_t tx = ++g_tx;
    if (tx == 0) {
        g_tx = 1;
        tx = 1;
    }
    return ink_command_tx(opcode, payload, payload_len, resp, resp_len, timeout_ms, tx);
}

/* SET_TIME：给墨水屏内部 RTC 校时。payload = <IhB：
 *   [0..3] Unix 秒(LE)  [4..5] 时区分钟(LE, 480=UTC+8)  [6] 周起始(1=周一) */
static void ink_set_device_time(void)
{
    uint64_t unix_sec;
    uint8_t payload[7];
    uint8_t resp[RESP_BUF_MAX];
    uint16_t resp_len;
    int16_t tz_min = 480;      /* UTC+8 */
    uint8_t week_start = 1;    /* 周一 */

    if (ntp_now(&unix_sec) != 0) {
        LOG_E("no time yet, skip set_time\r\n");
        return;
    }
    payload[0] = (uint8_t)(unix_sec & 0xFF);
    payload[1] = (uint8_t)((unix_sec >> 8) & 0xFF);
    payload[2] = (uint8_t)((unix_sec >> 16) & 0xFF);
    payload[3] = (uint8_t)((unix_sec >> 24) & 0xFF);
    payload[4] = (uint8_t)(tz_min & 0xFF);
    payload[5] = (uint8_t)((tz_min >> 8) & 0xFF);
    payload[6] = week_start;

    if (ink_command(INK_CMD_SET_TIME, payload, 7, resp, &resp_len, 10000) == 0) {
        LOG_I("device time set\r\n");
    } else {
        LOG_E("SET_TIME failed\r\n");
    }
}

/* 切到墨水屏原生显示模式（先校时再切） */
static void ink_native_mode(uint8_t mode)
{
    uint8_t resp[RESP_BUF_MAX];
    uint16_t resp_len;

    if (!ble_is_ready()) {
        return;
    }
    ink_set_device_time();
    if (ink_command(INK_CMD_SET_DISPLAY_MODE, &mode, 1, resp, &resp_len, 10000) == 0) {
        LOG_I("native mode %d ok\r\n", mode);
    } else {
        LOG_E("SET_DISPLAY_MODE(%d) failed\r\n", mode);
    }
}

/* 连接+订阅完成后：HELLO 握手 + 读取设备信息 + 屏幕配置 */
void ink_protocol_start(void)
{
    uint8_t buf[RESP_BUF_MAX];
    uint16_t len;
    int status;
    uint16_t frame_size, write_payload;

    g_screen_vw = g_screen_vh = 0;
    status = ink_command(INK_CMD_HELLO, NULL, 0, buf, &len, 5000);
    if (status != 0) {
        LOG_E("HELLO failed status=%d\r\n", status);
        return;
    }
    frame_size = 0;
    write_payload = 20;
    if (len >= 6) {
        frame_size = buf[2] | (buf[3] << 8);
        write_payload = buf[4] | (buf[5] << 8);
        if (write_payload < 20) {
            write_payload = 20;
        }
    }
    g_frame_size = frame_size;
    g_write_payload = write_payload;
    LOG_I("HELLO ok: frame_size=%d write_payload=%d\r\n", frame_size, write_payload);

    status = ink_command(INK_CMD_GET_DEVICE_INFO, NULL, 0, buf, &len, 5000);
    if (status != 0) {
        LOG_E("GET_DEVICE_INFO failed status=%d\r\n", status);
        return;
    }
    if (len >= 23 && buf[0] == 1) {
        uint8_t board_len = buf[1], name_len = buf[2];
        uint32_t app_ver = buf[11] | (buf[12] << 8) | ((uint32_t)buf[13] << 16) | ((uint32_t)buf[14] << 24);
        char board_id[32] = { 0 };
        char dev_name[32] = { 0 };
        if (board_len > 31) board_len = 31;
        if (name_len > 31) name_len = 31;
        memcpy(board_id, buf + 23, board_len);
        memcpy(dev_name, buf + 23 + board_len, name_len);
        LOG_I("device: board=%s name=%s app_ver=0x%08x\r\n", board_id, dev_name, app_ver);
    } else {
        LOG_I("device info: len=%d first=%d\r\n", len, buf[0]);
    }

    status = ink_command(INK_CMD_GET_SCREEN_PROFILE, NULL, 0, buf, &len, 5000);
    if (status != 0) {
        LOG_E("GET_SCREEN_PROFILE failed status=%d\r\n", status);
        return;
    }
    if (len >= 17) {
        uint16_t w = buf[5] | (buf[6] << 8);
        uint16_t h = buf[7] | (buf[8] << 8);
        uint16_t vx = buf[9] | (buf[10] << 8);
        uint16_t vy = buf[11] | (buf[12] << 8);
        uint16_t vw = buf[13] | (buf[14] << 8);
        uint16_t vh = buf[15] | (buf[16] << 8);
        if (!vw || !vh || (uint32_t)vx + vw > w || (uint32_t)vy + vh > h ||
            (uint32_t)w * h > IMG_MAX * 4u) {
            LOG_E("unsupported screen profile %dx%d\r\n", w, h);
            return;
        }
        g_screen_w = w;
        g_screen_h = h;
        g_screen_vx = vx;
        g_screen_vy = vy;
        g_screen_vw = vw;
        g_screen_vh = vh;
        g_screen_color = buf[3];
        g_screen_transform = buf[4] & 0x0F;
        LOG_I("screen: driver=%d color=%d transform=%d %dx%d (visible %dx%d)\r\n",
              buf[1], buf[3], g_screen_transform, w, h, vw, vh);
    } else {
        LOG_I("screen profile: len=%d\r\n", len);
    }

    /* 等 WiFi 连上（最多 20 秒）再校时 */
    {
        int waited = 0;
        while (!wifi_is_ready() && waited < 20000) {
            vTaskDelay(pdMS_TO_TICKS(500));
            waited += 500;
        }
        if (wifi_is_ready()) {
            if (ntp_sync_and_init() == 0) {
                LOG_I("NTP synced\r\n");
            } else {
                LOG_E("NTP sync failed\r\n");
            }
        } else {
            LOG_E("WiFi not ready, skip NTP\r\n");
        }
    }

    /* 只创建一次事件驱动任务（避免 BLE 重连时重复创建）。
     * 不在连接时自动刷新（墨水屏刷新率低，由命令触发）。 */
    if (g_clock_task_handle == NULL) {
        xTaskCreate(ink_clock_task, "clock", 8192, NULL, 15, &g_clock_task_handle);
    }
}

/* ---------------- 日历 / 清屏 / 刷新 ---------------- */

static void ink_do_calendar(void)
{
    ink_native_mode(INK_DISPLAY_CALENDAR);
}

void ink_refresh_now(void)
{
    if (g_clock_sem) {
        xSemaphoreGive(g_clock_sem);
    }
}

void ink_clear(void)
{
    g_pending = PENDING_CLEAR;
    if (g_clock_sem) {
        xSemaphoreGive(g_clock_sem);
    }
}

static void ink_do_clear(void)
{
    uint8_t resp[RESP_BUF_MAX];
    uint16_t resp_len;
    uint8_t mode = INK_DISPLAY_CLEAR;
    if (!ble_is_ready()) {
        return;
    }
    if (ink_command(INK_CMD_SET_DISPLAY_MODE, &mode, 1, resp, &resp_len, 10000) == 0) {
        LOG_I("screen cleared\r\n");
    }
}

/* ---------------- 图片分片接收 ---------------- */

void ink_canvas_size(int *width, int *height)
{
    render_canvas_size(g_screen_vw, g_screen_vh, g_screen_transform, width, height);
}

void ink_image_begin(void)
{
    g_img_rx_len = 0;
}

int ink_image_append(const uint8_t *data, uint16_t len)
{
    int cw, ch;
    int expected;

    render_canvas_size(g_screen_vw, g_screen_vh, g_screen_transform, &cw, &ch);
    expected = (cw * ch + 3) / 4;
    if (expected > IMG_MAX || (int)g_img_rx_len + len > expected) {
        return -1;
    }
    memcpy(g_canvas + g_img_rx_len, data, len);
    g_img_rx_len += len;
    return 0;
}

static int ink_flush_frame(int cw, int ch)
{
    render_transform(g_canvas, cw, ch, g_img, g_screen_w, g_screen_h,
                     g_screen_vw, g_screen_vh, g_screen_vx, g_screen_vy,
                     g_screen_transform);
    {
        uint32_t img_len = (g_screen_w * g_screen_h + 3) / 4;
        const uint8_t *planes[1];
        uint32_t lens[1];
        planes[0] = g_img;
        lens[0] = img_len;
        return ink_transfer_direct_frame(RENDER_FORMAT_INDEXED_2BPP, 1, planes, lens);
    }
}

void ink_image_end(void)
{
    g_pending = PENDING_IMAGE;
    if (g_clock_sem) {
        xSemaphoreGive(g_clock_sem);
    }
}

static void ink_do_image_end(void)
{
    int cw, ch;
    int expected;

    render_canvas_size(g_screen_vw, g_screen_vh, g_screen_transform, &cw, &ch);
    expected = (cw * ch + 3) / 4;
    if (expected <= 0 || expected > IMG_MAX || (uint32_t)g_screen_w * g_screen_h > IMG_MAX * 4u || (int)g_img_rx_len != expected) {
        LOG_E("image size mismatch: %d != %d\r\n", (int)g_img_rx_len, expected);
        return;
    }
    if (ink_flush_frame(cw, ch) == 0) {
        LOG_I("image displayed OK\r\n");
    } else {
        LOG_E("image display failed\r\n");
    }
}

/* ---------------- 事件驱动任务 ---------------- */

static void ink_clock_task(void *arg)
{
    (void)arg;
    while (1) {
        xSemaphoreTake(g_clock_sem, portMAX_DELAY);
        LOG_I("clock: wake pending=%d\r\n", (int)g_pending);
        switch (g_pending) {
            case PENDING_CLEAR:
                g_pending = PENDING_NONE;
                ink_do_clear();
                break;
            case PENDING_IMAGE:
                g_pending = PENDING_NONE;
                ink_do_image_end();
                break;
            default:
                ink_do_calendar();
                break;
        }
        LOG_I("clock: done\r\n");
    }
}

/* ---------------- CRC32（zlib 兼容，多项式 0xEDB88320） ---------------- */

static uint32_t g_crc32_table[256];
static int g_crc32_ready = 0;

static void crc32_init_table(void)
{
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i;
        for (int j = 0; j < 8; j++) {
            c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
        }
        g_crc32_table[i] = c;
    }
    g_crc32_ready = 1;
}

static uint32_t crc32_update(uint32_t crc, const uint8_t *data, uint32_t len)
{
    if (!g_crc32_ready) {
        crc32_init_table();
    }
    crc = crc ^ 0xFFFFFFFFu;
    for (uint32_t i = 0; i < len; i++) {
        crc = g_crc32_table[(crc ^ data[i]) & 0xFF] ^ (crc >> 8);
    }
    return crc ^ 0xFFFFFFFFu;
}

/* ---------------- 图片传输（直接帧） ---------------- */

int ink_transfer_direct_frame(uint8_t format, uint8_t num_planes,
                              const uint8_t **planes, const uint32_t *plane_lens)
{
    uint8_t desc[20];
    uint8_t resp[RESP_BUF_MAX];
    uint16_t resp_len;
    uint32_t total = 0, crc = 0;
    uint16_t chunk_size;
    int status;
    int i;
    uint8_t tx;   /* 整个传输（BEGIN/WRITE/COMMIT）共用同一个事务号 */

    tx = ++g_tx;
    if (tx == 0) {
        g_tx = 1;
        tx = 1;
    }

    for (i = 0; i < num_planes; i++) {
        total += plane_lens[i];
        crc = crc32_update(crc, planes[i], plane_lens[i]);
    }

    memset(desc, 0, sizeof(desc));
    desc[0] = 0x01;          /* DIRECT_FRAME */
    desc[1] = format;        /* TRANSFER_INDEXED_2BPP 等 */
    desc[2] = num_planes;    /* 位平面数 */
    desc[3] = 0;             /* black_mask | (rotation << 2) */
    desc[4] = total & 0xFF;
    desc[5] = (total >> 8) & 0xFF;
    desc[6] = (total >> 16) & 0xFF;
    desc[7] = (total >> 24) & 0xFF;
    desc[8] = crc & 0xFF;
    desc[9] = (crc >> 8) & 0xFF;
    desc[10] = (crc >> 16) & 0xFF;
    desc[11] = (crc >> 24) & 0xFF;
    desc[12] = plane_lens[0] & 0xFF;
    desc[13] = (plane_lens[0] >> 8) & 0xFF;
    desc[14] = (plane_lens[0] >> 16) & 0xFF;
    desc[15] = (plane_lens[0] >> 24) & 0xFF;
    if (num_planes > 1) {
        desc[16] = plane_lens[1] & 0xFF;
        desc[17] = (plane_lens[1] >> 8) & 0xFF;
        desc[18] = (plane_lens[1] >> 16) & 0xFF;
        desc[19] = (plane_lens[1] >> 24) & 0xFF;
    }

    status = ink_command_tx(INK_CMD_TRANSFER_BEGIN, desc, sizeof(desc), resp, &resp_len, 30000, tx);
    if (status != 0) {
        LOG_E("TRANSFER_BEGIN failed status=%d\r\n", status);
        return status;
    }
    chunk_size = g_write_payload;
    if (resp_len >= 4) {
        uint16_t device_chunk = resp[2] | (resp[3] << 8);
        if (device_chunk) {
            chunk_size = device_chunk < g_write_payload ? device_chunk : g_write_payload;
        }
    }
    if (chunk_size < 20) {
        chunk_size = 20;
    }
    LOG_I("transfer begin: total=%d chunk=%d\r\n", total, chunk_size);

    /* 逐块写：payload = offset(4字节LE) + data */
    for (i = 0; i < num_planes; i++) {
        const uint8_t *data = planes[i];
        uint32_t off = 0;
        while (off < plane_lens[i]) {
            uint32_t remaining = plane_lens[i] - off;
            uint32_t chunk = remaining < (chunk_size - 4) ? remaining : (chunk_size - 4);
            uint8_t payload[4 + 300];
            payload[0] = off & 0xFF;
            payload[1] = (off >> 8) & 0xFF;
            payload[2] = (off >> 16) & 0xFF;
            payload[3] = (off >> 24) & 0xFF;
            memcpy(payload + 4, data + off, chunk);
            status = ink_command_tx(INK_CMD_TRANSFER_WRITE, payload, 4 + chunk, resp, &resp_len, 15000, tx);
            if (status != 0) {
                LOG_E("TRANSFER_WRITE failed status=%d offset=%d\r\n", status, off);
                ink_command_tx(INK_CMD_TRANSFER_ABORT, NULL, 0, resp, &resp_len, 5000, tx);
                return status;
            }
            off += chunk;
        }
    }
    LOG_I("transfer write done, commit\r\n");

    status = ink_command_tx(INK_CMD_TRANSFER_COMMIT, NULL, 0, resp, &resp_len, 60000, tx);
    if (status != 0) {
        LOG_E("TRANSFER_COMMIT failed status=%d\r\n", status);
        return status;
    }
    LOG_I("transfer commit done, waiting refresh...\r\n");
    return 0;
}
