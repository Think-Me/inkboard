#ifndef __INK_PROTOCOL_H__
#define __INK_PROTOCOL_H__

#include <stdint.h>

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

/* 初始化（创建信号量等），在连接前调用 */
void ink_protocol_init(void);

/* BLE notify 回调入口（由 ble_central 转发） */
void ink_on_notify(const uint8_t *data, uint16_t len);

/* 连接+订阅完成后，执行 HELLO 握手与基础查询 */
void ink_protocol_start(void);

/* 发送一条命令并等待响应（停等 ACK），返回 status（0=OK，负值=超时/错误） */
int ink_command(uint8_t opcode, const uint8_t *payload, uint16_t payload_len,
                uint8_t *resp, uint16_t *resp_len, uint32_t timeout_ms);

/* 传输一张直接帧（显示一次，不存储）到墨水屏。
 * format: 传输格式(TRANSFER_DUAL_1BPP=2 等)，planes/plane_lens: 位平面数据 */
int ink_transfer_direct_frame(uint8_t format, uint8_t num_planes,
                              const uint8_t **planes, const uint32_t *plane_lens);

/* 切换到日历（原生模式，SET_TIME 校时 + SET_DISPLAY_MODE） */
void ink_refresh_now(void);

/* 清屏（原生 CLEAR 模式） */
void ink_clear(void);

/* 图片分片接收：begin 重置，append 追加（写画布缓冲），end 校验并传图 */
void ink_canvas_size(int *width, int *height);
void ink_image_begin(void);
int ink_image_append(const uint8_t *data, uint16_t len);
void ink_image_end(void);

#ifdef __cplusplus
}
#endif

#endif /* __INK_PROTOCOL_H__ */
