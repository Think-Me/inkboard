#ifndef __MQTT_CLIENT_H__
#define __MQTT_CLIENT_H__

#ifdef __cplusplus
extern "C" {
#endif

/* ====== MQTT 配置（按你的部署修改这里） ====== */
#define MQTT_HOST      "your.mqtt.broker"   /* TODO: 改成你的 Mosquitto 服务器地址 */
#define MQTT_PORT      1883
#define MQTT_GW_ID     "gw001"           /* 网关唯一 ID（多网关时需不同） */
#define MQTT_USER      ""                /* 留空表示无认证 */
#define MQTT_PASS      ""

/* Topic 约定：gw/{网关ID}/cmd(订阅) status/resp(发布) */
#define MQTT_TOPIC_CMD     "gw/" MQTT_GW_ID "/cmd"
#define MQTT_TOPIC_STATUS  "gw/" MQTT_GW_ID "/status"
#define MQTT_TOPIC_RESP    "gw/" MQTT_GW_ID "/resp"

/* 启动 MQTT 客户端任务（会等 WiFi 就绪后自动连接） */
void mqtt_client_start(void);

/* 发布一条状态消息（设备列表等）到 status topic */
void mqtt_publish_status(void);

/* 发布命令执行结果到 resp topic */
void mqtt_publish_resp(const char *cmd, int ok);

#ifdef __cplusplus
}
#endif

#endif /* __MQTT_CLIENT_H__ */
