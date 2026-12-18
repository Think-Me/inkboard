#include <Arduino.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/semphr.h>
#include <string.h>
#include <stdio.h>

#include "ink_protocol.h"
#include "render.h"
#include "gateway_hal.h"

/* 每屏独立的协议状态 */
ink_slot_t g_slots[INK_SLOT_MAX];

/* 图片画布缓冲（2bpp 索引色，最大支持 4.2寸 400x300 = 30000 字节）。
 * 按需 malloc 实际大小（2.13寸 7625 / 4.2寸 30000），传输结束后释放；
 * 输出帧分块实时变换直发 BLE，不再需要第二块 30KB 满幅缓冲。 */
#define IMG_MAX INK_IMG_MAX_BYTES
static uint8_t *g_canvas = NULL;      /* 画布缓冲区（按需分配） */
static int      g_canvas_cap = 0;     /* 当前 g_canvas 的已分配字节数 */
static uint32_t g_img_rx_len = 0;
static uint8_t  g_img_owner_slot = 0; /* 当前 canvas 属于哪个 slot */
static SemaphoreHandle_t g_canvas_mutex = NULL; /* 保护 canvas 写入 vs render 读取 */

static SemaphoreHandle_t g_clock_sem = NULL;
static TaskHandle_t g_clock_task_handle = NULL;

/* clock 任务队列（替代原单一 g_pending，避免两屏动作互相覆盖） */
typedef enum {
    JOB_CALENDAR = 0,
    JOB_CLEAR,
    JOB_IMAGE,
} job_act_t;
typedef struct {
    uint8_t  slot;
    uint8_t  act;
    uint32_t gen;
    uint8_t *buf;      /* JOB_IMAGE: detached canvas (owned by this job) */
    uint32_t rx_len;
} clock_job_t;
#define JOB_Q_SIZE 8
static clock_job_t g_job_q[JOB_Q_SIZE];
static volatile int g_job_head = 0, g_job_tail = 0;
static volatile uint32_t g_img_gen = 0;  /* 图像代数，丢弃过期 IMAGE job */

/* NTP 同步只做一次（第一块屏连接时） */
static uint8_t g_ntp_done = 0;

extern int wifi_is_ready(void);

static void ink_do_calendar(uint8_t slot);
static void ink_do_clear(uint8_t slot);
static void ink_do_image_end(uint8_t slot, uint8_t *buf, uint32_t rx_len);
static void ink_clock_task(void *arg);
typedef void (*ink_chunk_fill_fn)(void *ctx, uint8_t *dst, uint32_t off, uint32_t len);
static int ink_transfer_filled_frame(uint8_t slot, uint8_t format, uint32_t total,
                                     ink_chunk_fill_fn fill, void *ctx);

/* -------- clock 队列操作（在 mqtt 任务上下文调用，单生产者） -------- */
static void job_enqueue(uint8_t slot, job_act_t act, uint32_t gen)
{
    int next = (g_job_head + 1) % JOB_Q_SIZE;
    if (next == g_job_tail) return; /* 满则丢弃（极低频事件） */
    g_job_q[g_job_head].slot = slot;
    g_job_q[g_job_head].act = (uint8_t)act;
    g_job_q[g_job_head].gen = gen;
    g_job_q[g_job_head].buf = NULL;
    g_job_q[g_job_head].rx_len = 0;
    g_job_head = next;
    if (g_clock_sem) xSemaphoreGive(g_clock_sem);
}

static void job_enqueue_image(uint8_t slot, uint32_t gen, uint8_t *buf, uint32_t rx_len)
{
    int next = (g_job_head + 1) % JOB_Q_SIZE;
    if (next == g_job_tail) {
        if (buf) free(buf);
        LOG_E("job queue full, dropping image slot=%d\r\n", slot);
        return;
    }
    g_job_q[g_job_head].slot = slot;
    g_job_q[g_job_head].act = JOB_IMAGE;
    g_job_q[g_job_head].gen = gen;
    g_job_q[g_job_head].buf = buf;
    g_job_q[g_job_head].rx_len = rx_len;
    g_job_head = next;
    if (g_clock_sem) xSemaphoreGive(g_clock_sem);
}

void ink_protocol_init(void)
{
    for (int i = 0; i < INK_SLOT_MAX; i++) {
        g_slots[i].resp_sem = xSemaphoreCreateBinary();
        memset(g_slots[i].name, 0, sizeof(g_slots[i].name));
        memset(g_slots[i].mac, 0, sizeof(g_slots[i].mac));
        memset(g_slots[i].content, 0, sizeof(g_slots[i].content));
        strcpy(g_slots[i].content, "none");
        g_slots[i].battery_mv = 0;
        g_slots[i].battery_pct = -1;
        g_slots[i].rssi = 0;
    }
    g_clock_sem = xSemaphoreCreateBinary();
    g_canvas_mutex = xSemaphoreCreateMutex();
}

/* 复位某 slot 的停等状态（断线时调用） */
void ink_slot_reset(uint8_t slot)
{
    if (slot >= INK_SLOT_MAX) return;
    ink_slot_t *c = &g_slots[slot];
    c->ready = 0;
    c->resp_opcode = c->resp_tx = c->resp_status = 0;
    c->resp_len = 0;
    c->battery_mv = 0;
    c->battery_pct = -1;
    c->rssi = 0;
    memset(c->content, 0, sizeof(c->content));
    strcpy(c->content, "none");
    if (c->resp_sem) xSemaphoreTake(c->resp_sem, 0); /* 清掉残留 give */
}

/* BLE notify 回调：按 slot 解析响应帧 [opcode, tx, status] + payload */
void ink_on_notify(uint8_t slot, const uint8_t *data, uint16_t len)
{
    uint8_t opcode, tx, status;
    if (slot >= INK_SLOT_MAX) return;
    ink_slot_t *c = &g_slots[slot];

    if (len < 3) return;
    opcode = data[0];
    tx = data[1];
    status = data[2];

    if (opcode >= 0xE0) {
        if (len < 5) return;
        LOG_I("[EVT] slot=%d op=0x%02x status=0x%02x origin=0x%02x tx=%d\r\n",
              slot, opcode, status, data[3], data[4]);
        return;
    }

    if (opcode == c->resp_opcode && tx == c->resp_tx) {
        uint16_t pl = len - 3;
        if (pl > INK_RESP_BUF_MAX) pl = INK_RESP_BUF_MAX;
        memcpy(c->resp_buf, data + 3, pl);
        c->resp_len = pl;
        c->resp_status = status;
        if (c->resp_sem) xSemaphoreGive(c->resp_sem);
    }
}

/* 发送命令并停等响应（指定事务号），返回 status（0=OK） */
static int ink_command_tx(uint8_t slot, uint8_t opcode, const uint8_t *payload, uint16_t payload_len,
                          uint8_t *resp, uint16_t *resp_len, uint32_t timeout_ms, uint8_t tx)
{
    uint8_t packet[3 + INK_RESP_BUF_MAX];
    ink_slot_t *c = &g_slots[slot];

    if (payload_len > INK_RESP_BUF_MAX) return -1;

    packet[0] = opcode;
    packet[1] = tx;
    packet[2] = 0x10;   /* wire_flags = FRAME_TAG | NONE */
    if (payload_len) memcpy(packet + 3, payload, payload_len);

    /* 先清掉上一次可能残留的信号量，再设置匹配器 */
    if (c->resp_sem) xSemaphoreTake(c->resp_sem, 0);
    c->resp_opcode = opcode;
    c->resp_tx = tx;
    c->resp_len = 0;

    if (ble_write_command(slot, packet, 3 + payload_len) != 0) {
        LOG_E("ble write fail slot=%d op=0x%02x\r\n", slot, opcode);
        return -2;
    }

    if (xSemaphoreTake(c->resp_sem, pdMS_TO_TICKS(timeout_ms)) != pdTRUE) {
        LOG_E("cmd timeout slot=%d op=0x%02x\r\n", slot, opcode);
        return -3;
    }

    if (resp && resp_len) {
        *resp_len = c->resp_len;
        if (c->resp_len) memcpy(resp, c->resp_buf, c->resp_len);
    }
    return c->resp_status;
}

/* 发送命令（自动分配事务号） */
int ink_command(uint8_t slot, uint8_t opcode, const uint8_t *payload, uint16_t payload_len,
                uint8_t *resp, uint16_t *resp_len, uint32_t timeout_ms)
{
    ink_slot_t *c = &g_slots[slot];
    uint8_t tx = ++c->tx;
    if (tx == 0) { c->tx = 1; tx = 1; }
    return ink_command_tx(slot, opcode, payload, payload_len, resp, resp_len, timeout_ms, tx);
}

/* SET_TIME：payload = <IhB：Unix秒(LE)+时区分钟(LE)+周起始 */
static void ink_set_device_time(uint8_t slot)
{
    uint64_t unix_sec;
    uint8_t payload[7];
    uint8_t resp[INK_RESP_BUF_MAX];
    uint16_t resp_len;
    int16_t tz_min = 480;
    uint8_t week_start = 1;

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

    if (ink_command(slot, INK_CMD_SET_TIME, payload, 7, resp, &resp_len, 10000) == 0) {
        LOG_I("device time set\r\n");
    } else {
        LOG_E("SET_TIME failed\r\n");
    }
}

static void ink_native_mode(uint8_t slot, uint8_t mode)
{
    uint8_t resp[INK_RESP_BUF_MAX];
    uint16_t resp_len;
    if (!ble_is_ready(slot)) return;
    ink_set_device_time(slot);
    if (ink_command(slot, INK_CMD_SET_DISPLAY_MODE, &mode, 1, resp, &resp_len, 10000) == 0) {
        LOG_I("native mode %d ok\r\n", mode);
    } else {
        LOG_E("SET_DISPLAY_MODE(%d) failed\r\n", mode);
    }
}

/* 连接+订阅完成后：HELLO + 设备信息 + 屏参（每屏各一次） */
void ink_protocol_start(uint8_t slot)
{
    uint8_t buf[INK_RESP_BUF_MAX];
    uint16_t len;
    int status;
    ink_slot_t *c = &g_slots[slot];

    status = ink_command(slot, INK_CMD_HELLO, NULL, 0, buf, &len, 5000);
    if (status != 0) { LOG_E("HELLO failed slot=%d status=%d\r\n", slot, status); return; }
    c->frame_size = 0;
    c->write_payload = 20;
    if (len >= 6) {
        c->frame_size = buf[2] | (buf[3] << 8);
        c->write_payload = buf[4] | (buf[5] << 8);
        if (c->write_payload < 20) c->write_payload = 20;
    }
    LOG_I("HELLO ok slot=%d frame_size=%d write_payload=%d\r\n", slot, c->frame_size, c->write_payload);

    status = ink_command(slot, INK_CMD_GET_DEVICE_INFO, NULL, 0, buf, &len, 5000);
    if (status != 0) { LOG_E("GET_DEVICE_INFO failed slot=%d\r\n", slot); return; }
    if (len >= 23 && buf[0] == 1) {
        uint8_t board_len = buf[1], name_len = buf[2];
        char dev_name[32] = { 0 };
        if (board_len > 31) board_len = 31;
        if (name_len > 31) name_len = 31;
        if (23 + board_len + name_len <= len) {
            memcpy(dev_name, buf + 23 + board_len, name_len);
            strncpy(c->name, dev_name, sizeof(c->name) - 1);
        }
        LOG_I("device slot=%d name=%s\r\n", slot, c->name);
    }

    status = ink_command(slot, INK_CMD_GET_SCREEN_PROFILE, NULL, 0, buf, &len, 5000);
    if (status != 0) { LOG_E("GET_SCREEN_PROFILE failed slot=%d\r\n", slot); return; }
    if (len >= 17) {
        c->screen_w = buf[5] | (buf[6] << 8);
        c->screen_h = buf[7] | (buf[8] << 8);
        c->screen_vx = buf[9] | (buf[10] << 8);
        c->screen_vy = buf[11] | (buf[12] << 8);
        c->screen_vw = buf[13] | (buf[14] << 8);
        c->screen_vh = buf[15] | (buf[16] << 8);
        c->screen_color = buf[3];
        c->screen_transform = buf[4] & 0x0F;
        LOG_I("screen slot=%d color=%d transform=%d %dx%d (visible %dx%d)\r\n",
              slot, c->screen_color, c->screen_transform,
              c->screen_w, c->screen_h, c->screen_vw, c->screen_vh);
    }

    /* 读取电量（非致命） */
    if (ink_read_status(slot) == 0) {
        LOG_I("battery slot=%d %dmV %d%%\r\n", slot, c->battery_mv, c->battery_pct);
    }

    /* NTP 只同步一次（第一块屏） */
    if (!g_ntp_done) {
        int waited = 0;
        while (!wifi_is_ready() && waited < 20000) {
            vTaskDelay(pdMS_TO_TICKS(500));
            waited += 500;
        }
        if (wifi_is_ready() && ntp_sync_and_init() == 0) {
            LOG_I("NTP synced\r\n");
        } else {
            LOG_E("NTP sync failed/skipped\r\n");
        }
        g_ntp_done = 1;
    }

    c->ready = 1;
    if (g_clock_task_handle == NULL) {
        xTaskCreate(ink_clock_task, "clock", 8192, NULL, 15, &g_clock_task_handle);
    }
}

/* ---------------- 日历 / 清屏 / 刷新 ---------------- */
static void ink_do_calendar(uint8_t slot) { ink_native_mode(slot, INK_DISPLAY_CALENDAR); }

void ink_refresh_now(uint8_t slot) { job_enqueue(slot, JOB_CALENDAR, 0); }
void ink_clear(uint8_t slot)       { job_enqueue(slot, JOB_CLEAR, 0); }

static void ink_do_clear(uint8_t slot)
{
    uint8_t resp[INK_RESP_BUF_MAX];
    uint16_t resp_len;
    uint8_t mode = INK_DISPLAY_CLEAR;
    if (!ble_is_ready(slot)) return;
    if (ink_command(slot, INK_CMD_SET_DISPLAY_MODE, &mode, 1, resp, &resp_len, 10000) == 0) {
        LOG_I("screen cleared slot=%d\r\n", slot);
    }
}

/* ---------------- 图片分片接收（共享 canvas） ---------------- */
void ink_image_begin(uint8_t slot)
{
    int cw, ch, need;
    ink_slot_t *c = &g_slots[slot];
    if (slot >= INK_SLOT_MAX) return;
    render_canvas_size(c->screen_vw, c->screen_vh, c->screen_transform, &cw, &ch);
    need = (cw * ch + 3) / 4;
    if (need <= 0 || need > IMG_MAX) {
        LOG_E("image begin slot=%d bad canvas size (%dx%d -> %d bytes)\r\n", slot, c->screen_vw, c->screen_vh, need);
        g_img_owner_slot = 0xFF;
        g_img_rx_len = 0;
        return;
    }

    if (xSemaphoreTake(g_canvas_mutex, pdMS_TO_TICKS(20000)) == pdTRUE) {
        if (g_canvas && g_canvas_cap < need) {
            free(g_canvas);
            g_canvas = NULL;
            g_canvas_cap = 0;
        }
        if (!g_canvas) {
            g_canvas = (uint8_t *)malloc(need);  // only the size this tag actually needs
            g_canvas_cap = g_canvas ? need : 0;
        }
        if (!g_canvas) {
            LOG_E("image canvas alloc failed (%d bytes, free heap %u)\r\n",
                  need, (unsigned)ESP.getFreeHeap());
            g_img_owner_slot = 0xFF;
            g_img_rx_len = 0;
        } else {
            g_img_owner_slot = slot;
            g_img_rx_len = 0;
            g_img_gen++;
            LOG_I("image begin slot=%d need=%d cap=%d heap=%u\r\n",
                  slot, need, g_canvas_cap, (unsigned)ESP.getFreeHeap());
        }
        xSemaphoreGive(g_canvas_mutex);
    }
}

int ink_image_append(uint8_t slot, const uint8_t *data, uint16_t len)
{
    int cw, ch, expected;
    ink_slot_t *c = &g_slots[slot];
    int ret = 0;

    render_canvas_size(c->screen_vw, c->screen_vh, c->screen_transform, &cw, &ch);
    expected = (cw * ch + 3) / 4;

    if (xSemaphoreTake(g_canvas_mutex, pdMS_TO_TICKS(5000)) == pdTRUE) {
        if (!g_canvas || expected > g_canvas_cap || expected > IMG_MAX) {
            ret = -1;
        } else if (g_img_owner_slot != slot) {
            ret = -2; /* 属另一屏的分片，忽略 */
        } else if ((int)g_img_rx_len + len > expected) {
            ret = -1;
        } else {
            memcpy(g_canvas + g_img_rx_len, data, len);
            g_img_rx_len += len;
        }
        xSemaphoreGive(g_canvas_mutex);
    } else {
        ret = -3;
    }
    return ret;
}

void ink_image_end(uint8_t slot)
{
    uint8_t *buf = NULL;
    uint32_t rx_len = 0, gen = 0;
    if (xSemaphoreTake(g_canvas_mutex, pdMS_TO_TICKS(5000)) == pdTRUE) {
        gen = g_img_gen;
        if (g_img_owner_slot == slot) {
            buf = g_canvas;
            rx_len = g_img_rx_len;
            g_canvas = NULL;
            g_canvas_cap = 0;
            g_img_owner_slot = 0xFF;
            g_img_rx_len = 0;
        }
        xSemaphoreGive(g_canvas_mutex);
    }
    LOG_I("image end slot=%d rx=%d\r\n", slot, (int)rx_len);
    job_enqueue_image(slot, gen, buf, rx_len);
}

/* Fill callback for ink_transfer_filled_frame(): transforms canvas bytes on demand. */
typedef struct {
    const uint8_t *src;
    int cw, ch, full_w, full_h, visible_w, visible_h, visible_x, visible_y, transform;
} tfill_ctx_t;

static void fill_transformed_chunk(void *vctx, uint8_t *dst, uint32_t off, uint32_t len)
{
    tfill_ctx_t *t = (tfill_ctx_t *)vctx;
    render_transform_chunk(t->src, t->cw, t->ch, dst, t->full_w, t->full_h,
                           t->visible_w, t->visible_h, t->visible_x, t->visible_y,
                           t->transform, off, len);
}

/* 渲染 + 传输（clock 任务内串行执行）：不分配满幅输出缓冲，边变换边发 BLE。
 * `canvas` 是本 job 独占的画布（已从共享槽摘下），传输期间 mqtt 可继续收下一张图。 */
static int ink_flush_frame(uint8_t slot, int cw, int ch, const uint8_t *canvas)
{
    ink_slot_t *c = &g_slots[slot];
    uint32_t total = ((uint32_t)c->screen_w * (uint32_t)c->screen_h + 3) / 4;
    tfill_ctx_t tf = { canvas, cw, ch, c->screen_w, c->screen_h,
                       c->screen_vw, c->screen_vh, c->screen_vx, c->screen_vy, c->screen_transform };
    if (!tf.src) return -4;
    return ink_transfer_filled_frame(slot, RENDER_FORMAT_INDEXED_2BPP, total,
                                     fill_transformed_chunk, &tf);
}

static void ink_do_image_end(uint8_t slot, uint8_t *buf, uint32_t rx_len)
{
    int cw, ch, expected;
    ink_slot_t *c = &g_slots[slot];

    render_canvas_size(c->screen_vw, c->screen_vh, c->screen_transform, &cw, &ch);
    expected = (cw * ch + 3) / 4;
    if (!buf || (int)rx_len != expected) {
        LOG_E("image size mismatch slot=%d: %d != %d\r\n", slot, (int)rx_len, expected);
    } else if (ink_flush_frame(slot, cw, ch, buf) == 0) {
        LOG_I("image displayed OK slot=%d\r\n", slot);
    } else {
        LOG_E("image display failed slot=%d\r\n", slot);
    }
    if (buf) free(buf);
}

/* ---------------- 事件驱动 clock 任务（单任务串行刷新） ---------------- */
static void ink_clock_task(void *arg)
{
    (void)arg;
    while (1) {
        BaseType_t got = xSemaphoreTake(g_clock_sem, pdMS_TO_TICKS(30000));
        if (got != pdTRUE) {
            /* 30s 无刷新任务：周期采集电量/信号（与刷新共用单任务，天然串行） */
            for (int i = 0; i < INK_SLOT_MAX; i++) {
                if (g_slots[i].ready) {
                    ink_read_status((uint8_t)i);
                    g_slots[i].rssi = ble_read_rssi((uint8_t)i);
                }
            }
            continue;
        }
        while (g_job_tail != g_job_head) {
            clock_job_t job = g_job_q[g_job_tail];
            g_job_tail = (g_job_tail + 1) % JOB_Q_SIZE;
            switch (job.act) {
                case JOB_CLEAR:   ink_do_clear(job.slot); break;
                case JOB_IMAGE:   ink_do_image_end(job.slot, job.buf, job.rx_len); break;
                default:          ink_do_calendar(job.slot); break;
            }
        }
    }
}

/* ---------------- 遥测：电量 / 信号 ---------------- */

/* 1S 锂电池电压(mV)→百分比，线性插值。与 Go 端 VoltageToPercent 同一张表。 */
static const struct { uint16_t mv; int8_t pct; } battery_curve[] = {
    {3000, 0}, {3300, 2}, {3400, 5}, {3500, 12}, {3600, 22},
    {3700, 32}, {3750, 42}, {3800, 52}, {3850, 62}, {3950, 72},
    {4000, 80}, {4100, 90}, {4200, 100},
};

int ink_battery_percent(uint16_t mv)
{
    if (mv < 1500 || mv > 6000) return -1;
    if (mv <= 3000) return 0;
    if (mv >= 4200) return 100;
    for (int i = 0; i + 1 < (int)(sizeof(battery_curve) / sizeof(battery_curve[0])); i++) {
        uint16_t a = battery_curve[i].mv, b = battery_curve[i + 1].mv;
        if (mv >= a && mv <= b) {
            int num = (int)(mv - a) * (battery_curve[i + 1].pct - battery_curve[i].pct);
            int den = (int)(b - a);
            int pct = battery_curve[i].pct + (den ? (num + den / 2) / den : 0);
            if (pct < 0) pct = 0;
            if (pct > 100) pct = 100;
            return pct;
        }
    }
    return -1;
}

/* GET_STATUS(0x04)：读电压并缓存到 slot。
 * 响应 payload: [0]=版本, [2]=flags(bit0x04=电压有效), [8:10]=电压mV(LE) */
int ink_read_status(uint8_t slot)
{
    uint8_t resp[INK_RESP_BUF_MAX];
    uint16_t len;
    ink_slot_t *c = &g_slots[slot];
    if (slot >= INK_SLOT_MAX) return -1;

    int st = ink_command(slot, INK_CMD_GET_STATUS, NULL, 0, resp, &len, 5000);
    if (st != 0) return st;
    if (len < 10 || resp[0] != 1) return -2;
    if (!(resp[2] & 0x04)) return -3;

    uint16_t mv = resp[8] | (resp[9] << 8);
    if (mv < 1500 || mv > 6000) return -4;

    c->battery_mv = mv;
    c->battery_pct = ink_battery_percent(mv);
    return 0;
}

/* ---------------- CRC32（zlib 兼容，多项式 0xEDB88320，全局只读表） ---------------- */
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
    if (!g_crc32_ready) crc32_init_table();
    crc = crc ^ 0xFFFFFFFFu;
    for (uint32_t i = 0; i < len; i++) {
        crc = g_crc32_table[(crc ^ data[i]) & 0xFF] ^ (crc >> 8);
    }
    return crc ^ 0xFFFFFFFFu;
}

/* ---------------- 图片传输（分块生成帧，整次传输共用同一 tx） ---------------- */
/* Sends a `total`-byte plane whose contents are produced on demand by `fill`
 * (used for streaming the transform straight from the canvas without a full-size
 * destination buffer). */
static int ink_transfer_filled_frame(uint8_t slot, uint8_t format, uint32_t total,
                                     ink_chunk_fill_fn fill, void *ctx)
{
    uint8_t desc[20];
    uint8_t resp[INK_RESP_BUF_MAX];
    uint16_t resp_len;
    uint32_t crc = 0;
    uint16_t chunk_size;
    int status;
    uint8_t tx;
    ink_slot_t *c = &g_slots[slot];

    tx = ++c->tx;
    if (tx == 0) { c->tx = 1; tx = 1; }

    {
        uint8_t tmp[128];
        uint32_t off = 0;
        while (off < total) {
            uint32_t n = total - off;
            if (n > sizeof(tmp)) n = sizeof(tmp);
            fill(ctx, tmp, off, n);
            crc = crc32_update(crc, tmp, n);
            off += n;
        }
    }

    memset(desc, 0, sizeof(desc));
    desc[0] = 0x01;
    desc[1] = format;
    desc[2] = 1;
    desc[3] = 0;
    desc[4] = total & 0xFF;
    desc[5] = (total >> 8) & 0xFF;
    desc[6] = (total >> 16) & 0xFF;
    desc[7] = (total >> 24) & 0xFF;
    desc[8] = crc & 0xFF;
    desc[9] = (crc >> 8) & 0xFF;
    desc[10] = (crc >> 16) & 0xFF;
    desc[11] = (crc >> 24) & 0xFF;
    desc[12] = total & 0xFF;
    desc[13] = (total >> 8) & 0xFF;
    desc[14] = (total >> 16) & 0xFF;
    desc[15] = (total >> 24) & 0xFF;

    status = ink_command_tx(slot, INK_CMD_TRANSFER_BEGIN, desc, sizeof(desc), resp, &resp_len, 30000, tx);
    if (status != 0) { LOG_E("TRANSFER_BEGIN failed slot=%d status=%d\r\n", slot, status); return status; }
    chunk_size = c->write_payload;
    if (resp_len >= 4) {
        uint16_t device_chunk = resp[2] | (resp[3] << 8);
        if (device_chunk && device_chunk < chunk_size) chunk_size = device_chunk;
    }
    if (chunk_size < 20) chunk_size = 20;
    LOG_I("transfer begin slot=%d total=%d chunk=%d\r\n", slot, (int)total, chunk_size);

    {
        uint8_t payload[4 + 512];
        uint32_t off = 0;
        while (off < total) {
            uint32_t max_chunk = (uint32_t)(chunk_size - 4);
            if (max_chunk > 512) max_chunk = 512;
            uint32_t remaining = total - off;
            uint32_t chunk = remaining < max_chunk ? remaining : max_chunk;
            payload[0] = off & 0xFF;
            payload[1] = (off >> 8) & 0xFF;
            payload[2] = (off >> 16) & 0xFF;
            payload[3] = (off >> 24) & 0xFF;
            fill(ctx, payload + 4, off, chunk);
            status = ink_command_tx(slot, INK_CMD_TRANSFER_WRITE, payload, 4 + chunk, resp, &resp_len, 15000, tx);
            if (status != 0) {
                LOG_E("TRANSFER_WRITE failed slot=%d status=%d off=%d\r\n", slot, status, (int)off);
                ink_command_tx(slot, INK_CMD_TRANSFER_ABORT, NULL, 0, resp, &resp_len, 5000, tx);
                return status;
            }
            off += chunk;
        }
    }
    status = ink_command_tx(slot, INK_CMD_TRANSFER_COMMIT, NULL, 0, resp, &resp_len, 60000, tx);
    if (status != 0) { LOG_E("TRANSFER_COMMIT failed slot=%d\r\n", slot); return status; }
    LOG_I("transfer commit done slot=%d\r\n", slot);
    return 0;
}

/* ---------------- 图片传输（直接帧，整次传输共用同一 tx） ---------------- */
int ink_transfer_direct_frame(uint8_t slot, uint8_t format, uint8_t num_planes,
                              const uint8_t **planes, const uint32_t *plane_lens)
{
    uint8_t desc[20];
    uint8_t resp[INK_RESP_BUF_MAX];
    uint16_t resp_len;
    uint32_t total = 0, crc = 0;
    uint16_t chunk_size;
    int status, i;
    uint8_t tx;
    ink_slot_t *c = &g_slots[slot];

    tx = ++c->tx;
    if (tx == 0) { c->tx = 1; tx = 1; }

    for (i = 0; i < num_planes; i++) {
        total += plane_lens[i];
        crc = crc32_update(crc, planes[i], plane_lens[i]);
    }

    memset(desc, 0, sizeof(desc));
    desc[0] = 0x01;
    desc[1] = format;
    desc[2] = num_planes;
    desc[3] = 0;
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

    status = ink_command_tx(slot, INK_CMD_TRANSFER_BEGIN, desc, sizeof(desc), resp, &resp_len, 30000, tx);
    if (status != 0) { LOG_E("TRANSFER_BEGIN failed slot=%d status=%d\r\n", slot, status); return status; }
    chunk_size = c->write_payload;
    if (resp_len >= 4) {
        uint16_t device_chunk = resp[2] | (resp[3] << 8);
        if (device_chunk && device_chunk < chunk_size) chunk_size = device_chunk;
    }
    if (chunk_size < 20) chunk_size = 20;
    LOG_I("transfer begin slot=%d total=%d chunk=%d\r\n", slot, total, chunk_size);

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
            status = ink_command_tx(slot, INK_CMD_TRANSFER_WRITE, payload, 4 + chunk, resp, &resp_len, 15000, tx);
            if (status != 0) {
                LOG_E("TRANSFER_WRITE failed slot=%d status=%d off=%d\r\n", slot, status, off);
                ink_command_tx(slot, INK_CMD_TRANSFER_ABORT, NULL, 0, resp, &resp_len, 5000, tx);
                return status;
            }
            off += chunk;
        }
    }
    status = ink_command_tx(slot, INK_CMD_TRANSFER_COMMIT, NULL, 0, resp, &resp_len, 60000, tx);
    if (status != 0) { LOG_E("TRANSFER_COMMIT failed slot=%d\r\n", slot); return status; }
    LOG_I("transfer commit done slot=%d\r\n", slot);
    return 0;
}
