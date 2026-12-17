#ifndef __MQTT_CLIENT_H__
#define __MQTT_CLIENT_H__

#ifdef __cplusplus
extern "C" {
#endif

// Defaults — override at build time with -DMQTT_GW_ID="..." etc. if needed.
// These match the existing inkboard gateway broker / server.
#ifndef MQTT_HOST
#define MQTT_HOST  "hp.eber.vip"
#endif
#ifndef MQTT_PORT
#define MQTT_PORT  20083
#endif
#ifndef MQTT_GW_ID
#define MQTT_GW_ID "gw001"
#endif
#ifndef MQTT_USER
#define MQTT_USER  "smalltv"
#endif
#ifndef MQTT_PASS
#define MQTT_PASS  "Lsz123456"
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
