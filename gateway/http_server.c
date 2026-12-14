#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <lwip/sockets.h>
#include <lwip/inet.h>
#include <lwip/netdb.h>
#include "FreeRTOS.h"
#include "task.h"
#include "http_server.h"

#define DBG_TAG "HTTP"
#include "log.h"

#define HTTP_PORT 80
#define HTTP_STACK_SIZE 2048

static provisioning_cb_t g_cb = NULL;

static const char PAGE_OK[] =
    "HTTP/1.1 200 OK\r\n"
    "Content-Type: text/html; charset=utf-8\r\n"
    "Connection: close\r\n"
    "\r\n"
    "<!DOCTYPE html><html><head><meta charset='utf-8'>"
    "<meta name='viewport' content='width=device-width,initial-scale=1'>"
    "<title>inktag 网关配网</title></head><body>"
    "<h2>已保存，正在连接 WiFi...</h2>"
    "<p>网关即将重启并连接 <b>%s</b>，可关闭本页面。</p>"
    "</body></html>";

static const char PAGE_FORM[] =
    "HTTP/1.1 200 OK\r\n"
    "Content-Type: text/html; charset=utf-8\r\n"
    "Connection: close\r\n"
    "\r\n"
    "<!DOCTYPE html><html><head><meta charset='utf-8'>"
    "<meta name='viewport' content='width=device-width,initial-scale=1'>"
    "<title>inktag 网关配网</title></head><body>"
    "<h2>inktag 蓝牙网关配网</h2>"
    "<form action='/save' method='get'>"
    "<p>WiFi 名称(SSID):<br><input name='ssid' type='text'></p>"
    "<p>WiFi 密码:<br><input name='pass' type='password'></p>"
    "<p><button type='submit'>保存并连接</button></p>"
    "</form></body></html>";

static void url_decode(char *dst, const char *src, size_t max)
{
    size_t n = 0;
    while (*src && n + 1 < max) {
        if (*src == '%' && src[1] && src[2]) {
            char a = src[1], b = src[2];
            int hi = (a >= '0' && a <= '9') ? a - '0' : (a >= 'a' && a <= 'f') ? a - 'a' + 10 : (a >= 'A' && a <= 'F') ? a - 'A' + 10 : -1;
            int lo = (b >= '0' && b <= '9') ? b - '0' : (b >= 'a' && b <= 'f') ? b - 'a' + 10 : (b >= 'A' && b <= 'F') ? b - 'A' + 10 : -1;
            if (hi >= 0 && lo >= 0) {
                dst[n++] = (char)((hi << 4) | lo);
                src += 3;
                continue;
            }
        }
        if (*src == '+') {
            dst[n++] = ' ';
            src++;
            continue;
        }
        dst[n++] = *src++;
    }
    dst[n] = '\0';
}

/* 从 query 字符串里取 key=value，写入 out（URL 解码后） */
static int query_param(const char *query, const char *key, char *out, size_t outlen)
{
    const char *p = query;
    size_t klen = strlen(key);

    while (p && *p) {
        if (strncmp(p, key, klen) == 0 && p[klen] == '=') {
            const char *v = p + klen + 1;
            const char *end = strchr(v, '&');
            char tmp[128];
            size_t len = end ? (size_t)(end - v) : strlen(v);
            if (len >= sizeof(tmp)) len = sizeof(tmp) - 1;
            memcpy(tmp, v, len);
            tmp[len] = '\0';
            url_decode(out, tmp, outlen);
            return 0;
        }
        p = strchr(p, '&');
        if (p) p++;
    }
    return -1;
}

static void send_all(int fd, const char *data, size_t len)
{
    size_t sent = 0;
    while (sent < len) {
        int n = send(fd, data + sent, len - sent, 0);
        if (n <= 0) return;
        sent += (size_t)n;
    }
}

static void handle_client(int client)
{
    char req[512];
    int n = recv(client, req, sizeof(req) - 1, 0);
    if (n <= 0) {
        close(client);
        return;
    }
    req[n] = '\0';

    /* 解析 GET <path>?<query> HTTP/1.1 */
    if (strncmp(req, "GET ", 4) != 0) {
        close(client);
        return;
    }
    char *path_start = req + 4;
    char *path_end = strchr(path_start, ' ');
    if (!path_end) {
        close(client);
        return;
    }
    *path_end = '\0';

    char *query = strchr(path_start, '?');
    if (query) {
        *query = '\0';
        query++;
    }

    if (strcmp(path_start, "/save") == 0 && query) {
        char ssid[64] = { 0 };
        char pass[96] = { 0 };
        if (query_param(query, "ssid", ssid, sizeof(ssid)) == 0 && ssid[0] && g_cb) {
            query_param(query, "pass", pass, sizeof(pass));
            g_cb(ssid, pass);
            char body[512];
            snprintf(body, sizeof(body), PAGE_OK, ssid);
            send_all(client, body, strlen(body));
            close(client);
            return;
        }
    }

    send_all(client, PAGE_FORM, strlen(PAGE_FORM));
    close(client);
}

static void http_server_task(void *arg)
{
    (void)arg;
    int server = socket(AF_INET, SOCK_STREAM, 0);
    if (server < 0) {
        LOG_E("socket fail");
        vTaskDelete(NULL);
        return;
    }

    int opt = 1;
    setsockopt(server, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(HTTP_PORT);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);

    if (bind(server, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        LOG_E("bind fail");
        close(server);
        vTaskDelete(NULL);
        return;
    }
    if (listen(server, 4) < 0) {
        LOG_E("listen fail");
        close(server);
        vTaskDelete(NULL);
        return;
    }
    LOG_I("http server on port %d", HTTP_PORT);

    while (1) {
        struct sockaddr_in cli;
        socklen_t clen = sizeof(cli);
        int client = accept(server, (struct sockaddr *)&cli, &clen);
        if (client < 0) {
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        handle_client(client);
    }
}

void provision_http_server_start(provisioning_cb_t cb)
{
    g_cb = cb;
    if (xTaskCreate(http_server_task, "httpd", HTTP_STACK_SIZE, NULL, 15, NULL) != pdPASS) {
        LOG_E("http task create fail");
    }
}
