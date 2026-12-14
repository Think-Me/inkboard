#ifndef __BLE_CENTRAL_H__
#define __BLE_CENTRAL_H__

#ifdef __cplusplus
extern "C" {
#endif

/* 设置 BLE/WiFi 共享 EM 内存（BLE 启用时链接器 __EM_SIZE=32K） */
int btblecontroller_em_config(void);

/* 初始化 BLE 控制器 + 主机栈，并使能扫描 */
void ble_central_init(void);

/* 向 ink-tag 命令特征(COMMAND)写入数据，返回 0=成功 */
int ble_write_command(const uint8_t *data, uint16_t len);

/* 是否已连接并完成 GATT 订阅（可传输图片） */
int ble_is_ready(void);

/* 当前墨水屏名称 / MAC（未连接返回空串） */
const char *ble_get_device_name(void);
const char *ble_get_device_mac(void);

#ifdef __cplusplus
}
#endif

#endif /* __BLE_CENTRAL_H__ */
