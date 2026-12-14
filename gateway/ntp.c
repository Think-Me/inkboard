#include <lwip/sockets.h>
#include <lwip/inet.h>
#include <lwip/netdb.h>
#include <string.h>
#include <stdio.h>

#include "FreeRTOS.h"
#include "task.h"

#include "ntp.h"

#define DBG_TAG "NTP"
#include "log.h"

#define NTP_SERVER "ntp.aliyun.com"
#define NTP_FALLBACK_IP "203.107.6.88"
#define NTP_PORT 123
#define NTP_PACKET_SIZE 48
#define NTP_EPOCH_OFFSET 2208988800ULL   /* 1900-01-01 → 1970-01-01 */

#define TZ_OFFSET_SEC (8 * 3600)         /* 北京时间 UTC+8 */

int ntp_get_time(uint64_t *unix_time_sec)
{
    int sock;
    struct sockaddr_in addr;
    struct timeval tv;
    uint8_t packet[NTP_PACKET_SIZE];
    int n;
    uint32_t sec;

    sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (sock < 0) {
        LOG_E("socket fail\r\n");
        return -1;
    }

    tv.tv_sec = 5;
    tv.tv_usec = 0;
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(NTP_PORT);

    {
        struct hostent *he = gethostbyname(NTP_SERVER);
        if (he && he->h_addr_list[0]) {
            memcpy(&addr.sin_addr, he->h_addr_list[0], sizeof(addr.sin_addr));
        } else {
            addr.sin_addr.s_addr = inet_addr(NTP_FALLBACK_IP);
        }
    }

    memset(packet, 0, sizeof(packet));
    packet[0] = 0x1B;   /* LI=0, VN=3, Mode=3(client) */

    if (sendto(sock, packet, sizeof(packet), 0,
               (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        LOG_E("sendto fail\r\n");
        close(sock);
        return -2;
    }

    n = recv(sock, packet, sizeof(packet), 0);
    close(sock);
    if (n < NTP_PACKET_SIZE) {
        LOG_E("recv fail n=%d\r\n", n);
        return -3;
    }

    /* 发送时间戳在偏移 40..43（秒，网络字节序） */
    sec = ((uint32_t)packet[40] << 24) | ((uint32_t)packet[41] << 16) |
          ((uint32_t)packet[42] << 8) | (uint32_t)packet[43];
    *unix_time_sec = (uint64_t)sec - NTP_EPOCH_OFFSET;
    return 0;
}

/* 标准 civil-date 算法：自 1970-01-01 起的天数 → 年月日 */
static void civil_from_days(int64_t z, int *y, int *m, int *d)
{
    int64_t era;
    unsigned doe, yoe, doy, mp;
    int64_t yy;
    unsigned dd, mm;

    z += 719468;
    era = (z >= 0 ? z : z - 146096) / 146097;
    doe = (unsigned)(z - era * 146097);
    yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    yy = (int64_t)yoe + era * 400;
    doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    mp = (5 * doy + 2) / 153;
    dd = doy - (153 * mp + 2) / 5 + 1;
    mm = (mp < 10) ? (mp + 3) : (mp - 9);
    *y = (int)(yy + (mm <= 2));
    *m = (int)mm;
    *d = (int)dd;
}

void ntp_unix_to_cal(uint64_t unix_sec, int *year, int *mon, int *day,
                     int *hour, int *min, int *sec)
{
    int64_t local = (int64_t)unix_sec + TZ_OFFSET_SEC;
    int64_t days = local / 86400;
    int64_t sod = local % 86400;
    if (sod < 0) {
        sod += 86400;
        days -= 1;
    }
    civil_from_days(days, year, mon, day);
    *hour = (int)(sod / 3600);
    *min = (int)((sod % 3600) / 60);
    *sec = (int)(sod % 60);
}

/* ---------------- 本地走时基准 ---------------- */

static uint64_t g_base_sec = 0;       /* 上次同步时的 Unix 秒 */
static uint32_t g_base_tick = 0;      /* 上次同步时的 tick 计数 */
static int g_time_valid = 0;

int ntp_sync_and_init(void)
{
    uint64_t sec;
    if (ntp_get_time(&sec) != 0) {
        return -1;
    }
    g_base_sec = sec;
    g_base_tick = xTaskGetTickCount();
    g_time_valid = 1;
    return 0;
}

int ntp_now(uint64_t *unix_sec)
{
    if (!g_time_valid) {
        return -1;
    }
    uint32_t elapsed = (xTaskGetTickCount() - g_base_tick) / configTICK_RATE_HZ;
    *unix_sec = g_base_sec + elapsed;
    return 0;
}

int ntp_re_sync(uint32_t interval_sec)
{
    uint32_t elapsed = (xTaskGetTickCount() - g_base_tick) / configTICK_RATE_HZ;
    if (g_time_valid && elapsed < interval_sec) {
        return 0;   /* 还不需要重同步 */
    }
    return ntp_sync_and_init();
}
