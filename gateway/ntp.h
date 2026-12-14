#ifndef __NTP_H__
#define __NTP_H__

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 通过 NTP 获取当前 Unix 时间（秒）。返回 0=成功，负值=失败。
 * 会等待最多约 5 秒，成功后可调用 ntp_unix_to_cal 转换。 */
int ntp_get_time(uint64_t *unix_time_sec);

/* Unix 时间转日历（北京时间 UTC+8）。 */
void ntp_unix_to_cal(uint64_t unix_sec, int *year, int *mon, int *day,
                     int *hour, int *min, int *sec);

/* 执行一次 NTP 同步并初始化本地走时基准。返回 0=成功 */
int ntp_sync_and_init(void);

/* 获取当前时间（本地走时，基于上次同步的基准）。返回 0=成功，-1=尚未同步 */
int ntp_now(uint64_t *unix_sec);

/* 若距上次同步超过 interval_sec 则重新同步。返回 0=成功 */
int ntp_re_sync(uint32_t interval_sec);

#ifdef __cplusplus
}
#endif

#endif /* __NTP_H__ */
