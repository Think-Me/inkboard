#ifndef __MQTT_CLIENT_H__
#define __MQTT_CLIENT_H__

#ifdef __cplusplus
extern "C" {
#endif

// 真实凭据不入库。两种方式覆盖默认值（任选其一）：
//   1) 本地文件 mqtt_local.h（已 gitignore）——推荐，一次配置后每次编译自动生效；
//   2) 编译期 -DMQTT_USER='"..."' 等 build flag。
#if defined(__has_include)
#  if __has_include("mqtt_local.h")
#    include "mqtt_local.h"
#  endif
#endif
#ifndef MQTT_HOST
#define MQTT_HOST  "YOUR_MQTT_HOST"
#endif
#ifndef MQTT_PORT
#define MQTT_PORT  1883
#endif
#ifndef MQTT_GW_ID
#define MQTT_GW_ID "gw001"
#endif
#ifndef MQTT_USER
#define MQTT_USER  "YOUR_MQTT_USER"
#endif
#ifndef MQTT_PASS
#define MQTT_PASS  "YOUR_MQTT_PASSWORD"
#endif

#define MQTT_TOPIC_CMD     "gw/" MQTT_GW_ID "/cmd"
#define MQTT_TOPIC_STATUS  "gw/" MQTT_GW_ID "/status"
#define MQTT_TOPIC_RESP    "gw/" MQTT_GW_ID "/resp"

void mqtt_client_start(void);
void mqtt_publish_status(void);
void mqtt_publish_resp(const char* cmd, int ok);

#ifdef __cplusplus
}
#endif
#endif
