#ifndef __INK_PROTOCOL_H__
#define __INK_PROTOCOL_H__

#include <stdint.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ink-tag V2 协议：命令 opcode */
#define INK_CMD_HELLO               0x01
#define INK_CMD_GET_CAPABILITIES    0x02
#define INK_CMD_GET_DEVICE_INFO     0x03
#define INK_CMD_GET_STATUS          0x04
#define INK_CMD_GET_TIME            0x05
#define INK_CMD_SET_TIME            0x06
#define INK_CMD_GET_SCREEN_PROFILE  0x07
#define INK_CMD_SET_SCREEN_PROFILE  0x08
#define INK_CMD_SET_DISPLAY_MODE    0x09
#define INK_CMD_DISPLAY_ACTION      0x0A
#define INK_CMD_CANCEL              0x0B
#define INK_CMD_TRANSFER_BEGIN      0x10
#define INK_CMD_TRANSFER_WRITE      0x11
#define INK_CMD_TRANSFER_COMMIT     0x12
#define INK_CMD_TRANSFER_ABORT      0x13
#define INK_CMD_GET_TRANSFER_STATUS 0x14
#define INK_CMD_GET_SETTINGS        0x0C
#define INK_CMD_SET_SETTINGS        0x0D

/* DisplayModeV2（墨水屏原生模式） */
#define INK_DISPLAY_CALENDAR     0x01
#define INK_DISPLAY_CLEAR        0x03

#define INK_RESP_BUF_MAX 512
#define INK_SLOT_MAX     2

/* 每块屏独立的协议状态（停等/屏参/MTU/标识）。
 * 图片 canvas/img 是全局共享的一对缓冲，不在此结构内。 */
typedef struct {
    SemaphoreHandle_t resp_sem;
    volatile uint8_t  resp_opcode, resp_tx, resp_status;
    volatile uint16_t resp_len;
    uint8_t           resp_buf[INK_RESP_BUF_MAX];
    uint8_t           tx;

    uint16_t screen_w, screen_h;
    uint16_t screen_vx, screen_vy, screen_vw, screen_vh;
    uint8_t  screen_color, screen_transform;

    uint16_t write_payload, frame_size;

    char     name[32];
    char     mac[18];
    uint8_t  ready;

    /* 遥测（内容标识/电量/信号） */
    char     content[32];      /* 当前内容标识，默认 "none" */
    uint16_t battery_mv;       /* 电压 mV，0=未知 */
    int8_t   battery_pct;      /* 百分比 0..100，-1=未知 */
    int8_t   rssi;             /* dBm，0=未知 */
} ink_slot_t;

extern ink_slot_t g_slots[INK_SLOT_MAX];

/* 初始化（创建信号量等），在连接前调用 */
void ink_protocol_init(void);

/* BLE notify 回调入口（由 ble_central 转发），slot 由 conn 路由得到 */
void ink_on_notify(uint8_t slot, const uint8_t *data, uint16_t len);

/* 连接+订阅完成后，执行 HELLO 握手与基础查询 */
void ink_protocol_start(uint8_t slot);

/* 发送一条命令并等待响应（停等 ACK），返回 status（0=OK，负值=超时/错误） */
int ink_command(uint8_t slot, uint8_t opcode, const uint8_t *payload, uint16_t payload_len,
                uint8_t *resp, uint16_t *resp_len, uint32_t timeout_ms);

/* 传输一张直接帧（显示一次，不存储）到墨水屏 */
int ink_transfer_direct_frame(uint8_t slot, uint8_t format, uint8_t num_planes,
                              const uint8_t **planes, const uint32_t *plane_lens);

/* 切换到日历（原生模式，SET_TIME 校时 + SET_DISPLAY_MODE） */
void ink_refresh_now(uint8_t slot);

/* 清屏（原生 CLEAR 模式） */
void ink_clear(uint8_t slot);

/* 图片分片接收：begin 重置，append 追加（写画布缓冲），end 校验并传图 */
void ink_image_begin(uint8_t slot);
int ink_image_append(uint8_t slot, const uint8_t *data, uint16_t len);
void ink_image_end(uint8_t slot);

/* 复位某 slot 的停等状态（断线时由 ble_central 调用） */
void ink_slot_reset(uint8_t slot);

/* 读取墨水屏电压（GET_STATUS 0x04）并缓存到 slot；返回 0=成功，负=失败 */
int ink_read_status(uint8_t slot);

/* 锂电池电压(mV)→百分比；[1500,6000] 外返回 -1 */
int ink_battery_percent(uint16_t mv);

#ifdef __cplusplus
}
#endif

#endif /* __INK_PROTOCOL_H__ */
