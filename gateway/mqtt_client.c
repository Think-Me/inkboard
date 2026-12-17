#include <lwip/sockets.h>
#include <lwip/netdb.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

#include "FreeRTOS.h"
#include "task.h"

#include "mqtt.h"          /* MQTT-C 库 */
#include "mqtt_client.h"
#include "ble_central.h"
#include "ink_protocol.h"

#define DBG_TAG "MQTT"
#include "log.h"

static struct mqtt_client g_client;
static uint8_t g_sendbuf[2048];
static uint8_t g_recvbuf[1024];
static char g_img_b64[1024];      /* 图片分片 base64 字符串（480 字节原始→640 base64） */
static uint8_t g_img_raw[800];    /* 图片分片解码后数据 */
static char g_current_content[32] = "none";  /* 当前显示内容类型（weather/todo/canvas/image） */
static volatile uint32_t g_heartbeat_sec = 5;  /* 心跳间隔（秒），可被服务端 set_hb 命令修改 */

/* main.c 提供的心跳间隔持久化（media 分区） */
extern int hb_cfg_load(uint32_t *sec);
extern int hb_cfg_save(uint32_t sec);

extern int wifi_is_ready(void);

/* 非阻塞 TCP socket */
static int open_nb_socket(const char *addr, const char *port)
{
    struct addrinfo hints = { 0 };
    struct addrinfo *servinfo, *p;
    int sockfd = -1;
    int rv;

    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;

    rv = getaddrinfo(addr, port, &hints, &servinfo);
    if (rv != 0) {
        return -1;
    }

    for (p = servinfo; p != NULL; p = p->ai_next) {
        sockfd = socket(p->ai_family, p->ai_socktype, p->ai_protocol);
        if (sockfd == -1) {
            continue;
        }
        rv = connect(sockfd, p->ai_addr, p->ai_addrlen);
        if (rv == -1) {
            close(sockfd);
            sockfd = -1;
            continue;
        }
        break;
    }
    freeaddrinfo(servinfo);

    if (sockfd != -1) {
        int mode = 1;
        ioctlsocket(sockfd, FIONBIO, &mode);
    }
    return sockfd;
}

/* 从 JSON 提取 "key":"字符串值" */
static int json_str(const char *json, const char *key, char *out, int out_max)
{
    char full[40];
    const char *p, *s, *e;
    snprintf(full, sizeof(full), "\"%s\":", key);
    p = strstr(json, full);
    if (!p) {
        return -1;
    }
    p += strlen(full);
    if (*p != '"') {
        return -1;
    }
    s = p + 1;
    e = strchr(s, '"');
    if (!e) {
        return -1;
    }
    {
        int n = (int)(e - s);
        if (n > out_max - 1) {
            n = out_max - 1;
        }
        memcpy(out, s, n);
        out[n] = '\0';
    }
    return 0;
}

/* 标准 base64 解码，返回解码字节数，失败返回 -1 */
static int b64_decode(const char *in, uint8_t *out, int out_max)
{
    static const char tbl[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    int len = (int)strlen(in);
    uint32_t val = 0;
    int bits = 0, j = 0;
    int i;

    for (i = 0; i < len; i++) {
        const char *p;
        char c = in[i];
        if (c == '=') {
            break;
        }
        p = strchr(tbl, c);
        if (!p) {
            continue;
        }
        val = (val << 6) | (int)(p - tbl);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (j >= out_max) {
                return -1;
            }
            out[j++] = (uint8_t)((val >> bits) & 0xFF);
        }
    }
    return j;
}

typedef enum { PUB_KIND_STATUS = 0, PUB_KIND_RESP } pub_kind_t;
static void pub_request(pub_kind_t kind, const char *cmd, int ok);

/* 收到服务器下发的命令 */
static void handle_command(const char *msg, int len)
{
    static char buf[2048];   /* 静态缓冲，不占任务栈（mqtt_task 单线程串行处理消息） */
    char cmd[32] = "";
    char arg[128] = "";

    if (len > (int)sizeof(buf) - 1) {
        len = sizeof(buf) - 1;
    }
    memcpy(buf, msg, len);
    buf[len] = '\0';

    if (json_str(buf, "cmd", cmd, sizeof(cmd)) != 0) {
        LOG_E("bad cmd json\r\n");
        return;
    }

    /* This firmware owns one active BLE connection. A stale command must
     * never draw the previous device's frame on the newly connected tag. */
    if (json_str(buf, "dev", arg, sizeof(arg)) == 0 && arg[0] &&
        (!ble_is_ready() || (strcmp(arg, ble_get_device_mac()) != 0 &&
                             strcmp(arg, ble_get_device_name()) != 0))) {
        return;
    }
    if (strcmp(cmd, "refresh") == 0) {
        LOG_I("cmd: refresh\r\n");
        ink_refresh_now();
        pub_request(PUB_KIND_RESP, "refresh", 1);
    } else if (strcmp(cmd, "list") == 0) {
        LOG_I("cmd: list\r\n");
        pub_request(PUB_KIND_STATUS, NULL, 0);
        pub_request(PUB_KIND_RESP, "list", 1);
    } else if (strcmp(cmd, "set_mode") == 0) {
        /* 现在只有日历模式，set_mode 等价于 refresh（切日历） */
        LOG_I("cmd: set_mode\r\n");
        ink_refresh_now();
        pub_request(PUB_KIND_RESP, "set_mode", 1);
    } else if (strcmp(cmd, "clear") == 0) {
        LOG_I("cmd: clear\r\n");
        ink_clear();
        pub_request(PUB_KIND_RESP, "clear", 1);
    } else if (strcmp(cmd, "img_b") == 0) {
        ink_image_begin();
        if (json_str(buf, "content", g_current_content, sizeof(g_current_content)) != 0) {
            strncpy(g_current_content, "image", sizeof(g_current_content) - 1);
            g_current_content[sizeof(g_current_content) - 1] = '\0';
        }
        pub_request(PUB_KIND_RESP, "img_b", 1);
    } else if (strcmp(cmd, "img_c") == 0) {
        if (json_str(buf, "data", g_img_b64, sizeof(g_img_b64)) == 0) {
            int n = b64_decode(g_img_b64, g_img_raw, sizeof(g_img_raw));
            if (n > 0) {
                ink_image_append(g_img_raw, (uint16_t)n);
            }
        }
        /* 分片不回 resp，避免刷屏 */
    } else if (strcmp(cmd, "img_e") == 0) {
        ink_image_end();
        pub_request(PUB_KIND_RESP, "img_e", 1);
    } else if (strcmp(cmd, "set_hb") == 0) {
        /* 服务端下发心跳间隔（秒），限制 2..55（须小于 MQTT keepalive 60s） */
        if (json_str(buf, "sec", arg, sizeof(arg)) == 0) {
            int sec = atoi(arg);
            if (sec < 2) sec = 2;
            if (sec > 55) sec = 55;
            g_heartbeat_sec = (uint32_t)sec;
            hb_cfg_save((uint32_t)sec);   /* 持久化到 flash，重启后保持 */
            LOG_I("cmd: set_hb %d (saved)\r\n", sec);
            pub_request(PUB_KIND_RESP, "set_hb", 1);
        } else {
            pub_request(PUB_KIND_RESP, "set_hb", 0);
        }
    } else {
        LOG_I("cmd: unknown %s\r\n", cmd);
        pub_request(PUB_KIND_RESP, "unknown", 0);
    }
}

/* 收到 PUBLISH 消息的回调 */
static void publish_cb(void **state, struct mqtt_response_publish *published)
{
    (void)state;
    if (published->topic_name_size == strlen(MQTT_TOPIC_CMD) &&
        memcmp(published->topic_name, MQTT_TOPIC_CMD, published->topic_name_size) == 0) {
        handle_command((const char *)published->application_message,
                       (int)published->application_message_size);
    }
}

void mqtt_publish_status(void)
{
    char json[512];
    const char *dev_name = ble_get_device_name();
    const char *dev_mac = ble_get_device_mac();

    int w, h;
    ink_canvas_size(&w, &h);
    if (ble_is_ready() && dev_name[0] && w > 0 && h > 0) {
        snprintf(json, sizeof(json),
                 "{\"gw\":\"%s\",\"online\":true,\"content\":\"%s\",\"devices\":[{\"name\":\"%s\",\"mac\":\"%s\",\"w\":%d,\"h\":%d}]}",
                 MQTT_GW_ID, g_current_content, dev_name, dev_mac, w, h);
    } else {
        snprintf(json, sizeof(json),
                 "{\"gw\":\"%s\",\"online\":true,\"content\":\"%s\",\"devices\":[]}",
                 MQTT_GW_ID, g_current_content);
    }
    mqtt_publish(&g_client, MQTT_TOPIC_STATUS, json, strlen(json), 0);
}

void mqtt_publish_resp(const char *cmd, int ok)
{
    char json[256];
    snprintf(json, sizeof(json),
             "{\"gw\":\"%s\",\"cmd\":\"%s\",\"ok\":%s}",
             MQTT_GW_ID, cmd, ok ? "true" : "false");
    mqtt_publish(&g_client, MQTT_TOPIC_RESP, json, strlen(json), 0);
}

/* ---------------- 异步发布队列 ----------------
 * handle_command 在 mqtt_sync 的 publish_cb 里执行（此时 mqtt_sync 持有 client->mutex，
 * 而 BL618 的 mutex 是 FreeRTOS 非递归 mutex）。若在回调里调用 mqtt_publish（也锁同一
 * mutex）会死锁。因此 handle_command 里的发布转发到独立任务，锁外执行。 */
#define PUB_QUEUE_SIZE 8
typedef struct {
    pub_kind_t kind;
    char cmd[32];
    int ok;
} pub_req_t;

static pub_req_t g_pub_queue[PUB_QUEUE_SIZE];
static volatile int g_pq_head = 0, g_pq_tail = 0;
static SemaphoreHandle_t g_pq_sem = NULL;

static void pub_request(pub_kind_t kind, const char *cmd, int ok)
{
    int next = (g_pq_head + 1) % PUB_QUEUE_SIZE;
    if (next == g_pq_tail) {
        return;   /* 队列满，丢弃 */
    }
    g_pub_queue[g_pq_head].kind = kind;
    strncpy(g_pub_queue[g_pq_head].cmd, cmd ? cmd : "",
            sizeof(g_pub_queue[0].cmd) - 1);
    g_pub_queue[g_pq_head].cmd[sizeof(g_pub_queue[0].cmd) - 1] = '\0';
    g_pub_queue[g_pq_head].ok = ok;
    g_pq_head = next;
    if (g_pq_sem) {
        xSemaphoreGive(g_pq_sem);
    }
}

static void mqtt_pub_task(void *arg)
{
    (void)arg;
    while (1) {
        if (xSemaphoreTake(g_pq_sem, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        while (g_pq_tail != g_pq_head) {
            pub_req_t *r = &g_pub_queue[g_pq_tail];
            if (r->kind == PUB_KIND_STATUS) {
                mqtt_publish_status();
            } else {
                mqtt_publish_resp(r->cmd, r->ok);
            }
            g_pq_tail = (g_pq_tail + 1) % PUB_QUEUE_SIZE;
        }
    }
}

static void mqtt_task(void *arg)
{
    (void)arg;
    int sockfd;
    int ret;

    /* 加载持久化的心跳间隔（失败则保持默认 5 秒） */
    {
        uint32_t sec;
        if (hb_cfg_load(&sec) == 0) {
            g_heartbeat_sec = sec;
            LOG_I("heartbeat loaded: %u s\r\n", (unsigned)sec);
        }
    }

    /* 等 WiFi 就绪 */
    while (!wifi_is_ready()) {
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
    LOG_I("wifi ready, connect broker\r\n");

    while (1) {
        char port_str[8];
        snprintf(port_str, sizeof(port_str), "%d", MQTT_PORT);
        sockfd = open_nb_socket(MQTT_HOST, port_str);
        if (sockfd < 0) {
            LOG_E("broker connect fail, retry 10s\r\n");
            vTaskDelay(pdMS_TO_TICKS(10000));
            continue;
        }

        mqtt_init(&g_client, sockfd, g_sendbuf, sizeof(g_sendbuf),
                  g_recvbuf, sizeof(g_recvbuf), publish_cb);

        ret = mqtt_connect(&g_client, MQTT_GW_ID,
                           NULL, NULL, 0,
                           MQTT_USER[0] ? MQTT_USER : NULL,
                           MQTT_PASS[0] ? MQTT_PASS : NULL,
                           MQTT_CONNECT_CLEAN_SESSION, 60);
        if (ret != MQTT_OK) {
            LOG_E("mqtt_connect fail %d, retry\r\n", ret);
            close(sockfd);
            vTaskDelay(pdMS_TO_TICKS(10000));
            continue;
        }
        mqtt_subscribe(&g_client, MQTT_TOPIC_CMD, 0);
        LOG_I("mqtt connected + subscribed\r\n");
        mqtt_publish_status();

        {
            uint32_t last_status = xTaskGetTickCount() / configTICK_RATE_HZ;
            while (1) {
                if (mqtt_sync(&g_client) != MQTT_OK) {
                    LOG_E("mqtt sync err, reconnect\r\n");
                    break;
                }
                vTaskDelay(pdMS_TO_TICKS(100));
                uint32_t now = xTaskGetTickCount() / configTICK_RATE_HZ;
                if (now - last_status >= g_heartbeat_sec) {
                    last_status = now;
                    mqtt_publish_status();
                }
            }
        }

        close(sockfd);
        vTaskDelay(pdMS_TO_TICKS(5000));
    }
}

void mqtt_client_start(void)
{
    g_pq_sem = xSemaphoreCreateBinary();
    xTaskCreate(mqtt_pub_task, "mqttpub", 2048, NULL, 15, NULL);
    xTaskCreate(mqtt_task, "mqtt", 4096, NULL, 15, NULL);
}
