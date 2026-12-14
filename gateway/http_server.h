#ifndef __HTTP_SERVER_H__
#define __HTTP_SERVER_H__

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*provisioning_cb_t)(const char *ssid, const char *pass);

void provision_http_server_start(provisioning_cb_t cb);

#ifdef __cplusplus
}
#endif

#endif /* __HTTP_SERVER_H__ */
