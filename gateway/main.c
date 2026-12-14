#include "FreeRTOS.h"
#include "task.h"
#include "timers.h"
#include "semphr.h"
#include "mem.h"

#include <lwip/tcpip.h>
#include <lwip/sockets.h>
#include <lwip/netdb.h>

#include "bl_fw_api.h"
#include "wifi_mgmr_ext.h"
#include "wifi_mgmr.h"

#include "bflb_irq.h"
#include "bflb_uart.h"
#include "bflb_gpio.h"
#include "bflb_mtd.h"
#include "bflb_mtimer.h"

#include "bl616_glb.h"
#include "rfparam_adapter.h"

#include "board.h"
#include "shell.h"

#include <stdio.h>
#include <string.h>

#include "http_server.h"
#include "ble_central.h"
#include "ink_protocol.h"
#include "mqtt_client.h"

#define DBG_TAG "GW"
#include "log.h"

#define WIFI_STACK_SIZE  (1536)
#define TASK_PRIORITY_FW (16)

#define AP_SSID "inktag-gateway"
#define AP_KEY  "12345678"

#define CFG_MAGIC 0x4D363143U /* "M61C" */

typedef struct {
    uint32_t magic;
    uint8_t  ssid[33];
    uint8_t  pass[65];
} wifi_cfg_t;

/* 心跳配置独立块（media 分区 offset 4096，不与 wifi_cfg 冲突） */
#define HB_CFG_MAGIC   0x48425231U /* "HBR1" */
#define HB_CFG_OFFSET  4096
#define HB_DEFAULT_SEC 5

typedef struct {
    uint32_t magic;
    uint32_t sec;
} hb_cfg_t;

static struct bflb_device_s *uart0;
static TaskHandle_t wifi_fw_task;

static wifi_conf_t conf = {
    .country_code = "CN",
};

static bflb_mtd_handle_t mtd_handle = NULL;

extern void shell_init_with_task(struct bflb_device_s *shell);

/* ---------------- RGB LED 状态指示 ----------------
 * 红=IO12 绿=IO14 蓝=IO15，高电平有效
 * 红=已启动  蓝=热点已开  绿=已连上 WiFi
 */
static struct bflb_device_s *led_gpio = NULL;

static void led_init(void)
{
    led_gpio = bflb_device_get_by_name("gpio");
    bflb_gpio_init(led_gpio, GPIO_PIN_12, GPIO_OUTPUT | GPIO_PULLDOWN | GPIO_SMT_EN | GPIO_DRV_1);
    bflb_gpio_init(led_gpio, GPIO_PIN_14, GPIO_OUTPUT | GPIO_PULLDOWN | GPIO_SMT_EN | GPIO_DRV_1);
    bflb_gpio_init(led_gpio, GPIO_PIN_15, GPIO_OUTPUT | GPIO_PULLDOWN | GPIO_SMT_EN | GPIO_DRV_1);
}

static void led_set(int r, int g, int b)
{
    if (!led_gpio) return;
    if (r) bflb_gpio_set(led_gpio, GPIO_PIN_12);   else bflb_gpio_reset(led_gpio, GPIO_PIN_12);
    if (g) bflb_gpio_set(led_gpio, GPIO_PIN_14);   else bflb_gpio_reset(led_gpio, GPIO_PIN_14);
    if (b) bflb_gpio_set(led_gpio, GPIO_PIN_15);   else bflb_gpio_reset(led_gpio, GPIO_PIN_15);
}

/* ---------------- flash 凭据存储（media 分区） ---------------- */

static int cfg_open(void)
{
    int ret;
    if (mtd_handle) {
        return 0;
    }
    ret = bflb_mtd_open(BFLB_MTD_PARTITION_NAME_ROMFS, &mtd_handle, BFLB_MTD_OPEN_FLAG_BUSADDR);
    if (ret < 0) {
        LOG_E("open media partition fail: %d\r\n", ret);
        return -1;
    }
    return 0;
}

static int cfg_load(wifi_cfg_t *cfg)
{
    if (cfg_open() != 0) {
        return -1;
    }
    memset(cfg, 0, sizeof(*cfg));
    if (bflb_mtd_read(mtd_handle, 0, sizeof(*cfg), (uint8_t *)cfg) < 0) {
        return -1;
    }
    if (cfg->magic != CFG_MAGIC) {
        return -1;
    }
    return 0;
}

static int cfg_save(const wifi_cfg_t *cfg)
{
    if (cfg_open() != 0) {
        return -1;
    }
    bflb_mtd_erase(mtd_handle, 0, 4096);
    if (bflb_mtd_write(mtd_handle, 0, sizeof(*cfg), (const uint8_t *)cfg) < 0) {
        return -1;
    }
    return 0;
}

/* ---------------- 心跳间隔持久化 ---------------- */

int hb_cfg_load(uint32_t *sec)
{
    hb_cfg_t hb;
    if (cfg_open() != 0) {
        return -1;
    }
    if (bflb_mtd_read(mtd_handle, HB_CFG_OFFSET, sizeof(hb), (uint8_t *)&hb) < 0) {
        return -1;
    }
    if (hb.magic != HB_CFG_MAGIC || hb.sec < 2 || hb.sec > 55) {
        return -1;
    }
    *sec = hb.sec;
    return 0;
}

int hb_cfg_save(uint32_t sec)
{
    hb_cfg_t hb;
    if (sec < 2) sec = 2;
    if (sec > 55) sec = 55;
    if (cfg_open() != 0) {
        return -1;
    }
    hb.magic = HB_CFG_MAGIC;
    hb.sec = sec;
    bflb_mtd_erase(mtd_handle, HB_CFG_OFFSET, 4096);
    if (bflb_mtd_write(mtd_handle, HB_CFG_OFFSET, sizeof(hb), (const uint8_t *)&hb) < 0) {
        return -1;
    }
    return 0;
}

/* ---------------- WiFi 动作 ---------------- */

static void do_sta_connect(const char *ssid, const char *pass)
{
    wifi_mgmr_sta_connect_params_t params;
    memset(&params, 0, sizeof(params));

    params.ssid_len = strlen(ssid);
    if (params.ssid_len > sizeof(params.ssid)) {
        params.ssid_len = sizeof(params.ssid);
    }
    memcpy(params.ssid, ssid, params.ssid_len);

    if (pass) {
        params.key_len = strlen(pass);
        if (params.key_len > sizeof(params.key)) {
            params.key_len = sizeof(params.key);
        }
        memcpy(params.key, pass, params.key_len);
    }

    params.use_dhcp = 1;
    params.scan_mode = 1;
    params.quick_connect = 0;

    LOG_I("sta connect ssid=%s\r\n", ssid);
    wifi_mgmr_sta_connect(&params);
}

static void do_ap_start(void)
{
    wifi_mgmr_ap_params_t ap;
    memset(&ap, 0, sizeof(ap));

    ap.ssid = AP_SSID;
    ap.key = AP_KEY;
    ap.akm = "WPA2";
    ap.channel = 6;
    ap.use_dhcpd = true;
    ap.ap_max_inactivity = 60000;

    LOG_I("start ap ssid=%s\r\n", AP_SSID);
    wifi_mgmr_ap_start(&ap);
}

/* ---------------- 延迟 WiFi 动作 ----------------
 * WiFi 事件回调在调度器挂起(vTaskSuspendAll)状态下执行，
 * wifi_mgmr_ap_start/sta_connect 内部用带超时的信号量，会触发断言，
 * 因此通过信号量转发到一个独立任务里执行。
 */
typedef enum { WIFI_ACT_NONE = 0, WIFI_ACT_AP, WIFI_ACT_STA } wifi_act_t;

static SemaphoreHandle_t g_wifi_act_sem = NULL;
static volatile wifi_act_t g_wifi_act = WIFI_ACT_NONE;
static char g_sta_ssid[33];
static char g_sta_pass[65];

static void wifi_action_request(wifi_act_t act)
{
    g_wifi_act = act;
    if (g_wifi_act_sem) {
        xSemaphoreGive(g_wifi_act_sem);
    }
}

static void wifi_action_task(void *arg)
{
    (void)arg;
    while (1) {
        if (xSemaphoreTake(g_wifi_act_sem, portMAX_DELAY) == pdTRUE) {
            wifi_act_t act = g_wifi_act;
            g_wifi_act = WIFI_ACT_NONE;
            if (act == WIFI_ACT_AP) {
                do_ap_start();
            } else if (act == WIFI_ACT_STA) {
                do_sta_connect(g_sta_ssid, g_sta_pass);
            }
        }
    }
}

/* ---------------- 配网结果回调（HTTP server 调用） ---------------- */

static void provisioning_save(const char *ssid, const char *pass)
{
    wifi_cfg_t cfg;

    LOG_I("save ssid=%s pass_len=%d\r\n", ssid, (int)strlen(pass));

    memset(&cfg, 0, sizeof(cfg));
    cfg.magic = CFG_MAGIC;
    strncpy((char *)cfg.ssid, ssid, sizeof(cfg.ssid) - 1);
    strncpy((char *)cfg.pass, pass, sizeof(cfg.pass) - 1);

    if (cfg_save(&cfg) != 0) {
        LOG_E("save cfg fail\r\n");
        return;
    }
    LOG_I("cfg saved, reboot\r\n");

    bflb_mtimer_delay_ms(800);
    GLB_SW_System_Reset();
}

/* ---------------- WiFi 事件 ---------------- */

static volatile int g_wifi_ready = 0;

int wifi_is_ready(void)
{
    return g_wifi_ready;
}

void wifi_event_handler(uint32_t code)
{
    switch (code) {
        case CODE_WIFI_ON_INIT_DONE:
            LOG_I("[EVT] INIT_DONE\r\n");
            led_set(1, 0, 1);   /* 紫红 = 收到 INIT_DONE */
            wifi_mgmr_init(&conf);
            break;

        case CODE_WIFI_ON_MGMR_DONE:
            LOG_I("[EVT] MGMR_DONE\r\n");
            led_set(1, 1, 1);   /* 白 = 收到 MGMR_DONE */
            {
                wifi_cfg_t cfg;
                if (cfg_load(&cfg) == 0 && cfg.ssid[0] != 0) {
                    LOG_I("saved ssid found, connect STA\r\n");
                    strncpy(g_sta_ssid, (char *)cfg.ssid, sizeof(g_sta_ssid) - 1);
                    strncpy(g_sta_pass, (char *)cfg.pass, sizeof(g_sta_pass) - 1);
                    wifi_action_request(WIFI_ACT_STA);
                } else {
                    LOG_I("no saved ssid, start AP\r\n");
                    wifi_action_request(WIFI_ACT_AP);
                }
            }
            break;

        case CODE_WIFI_ON_CONNECTED:
            LOG_I("[EVT] CONNECTED\r\n");
            break;

        case CODE_WIFI_ON_GOT_IP: {
            uint32_t ip = 0, mask = 0, gw = 0, dns = 0;
            wifi_sta_ip4_addr_get(&ip, &mask, &gw, &dns);
            LOG_I("[EVT] GOT_IP %d.%d.%d.%d\r\n",
                  (int)(ip & 0xff), (int)((ip >> 8) & 0xff),
                  (int)((ip >> 16) & 0xff), (int)((ip >> 24) & 0xff));
            led_set(0, 1, 0);
            g_wifi_ready = 1;
            break;
        }

        case CODE_WIFI_ON_DISCONNECT:
            LOG_I("[EVT] DISCONNECT\r\n");
            break;

        case CODE_WIFI_ON_AP_STARTED:
            LOG_I("[EVT] AP_STARTED, start http server\r\n");
            led_set(0, 0, 1);
            provision_http_server_start(provisioning_save);
            break;

        case CODE_WIFI_ON_AP_STOPPED:
            LOG_I("[EVT] AP_STOPPED\r\n");
            break;

        case CODE_WIFI_ON_SCAN_DONE:
            LOG_I("[EVT] SCAN_DONE\r\n");
            break;

        default:
            LOG_I("[EVT] code %u\r\n", (unsigned)code);
            break;
    }
}

/* ---------------- WiFi 固件任务启动 ---------------- */

int wifi_start_firmware_task(void)
{
    LOG_I("starting wifi fw ...\r\n");

    GLB_PER_Clock_UnGate(GLB_AHB_CLOCK_IP_WIFI_PHY | GLB_AHB_CLOCK_IP_WIFI_MAC_PHY | GLB_AHB_CLOCK_IP_WIFI_PLATFORM);
    GLB_AHB_MCU_Software_Reset(GLB_AHB_MCU_SW_WIFI);

    btblecontroller_em_config();

    if (0 != rfparam_init(0, NULL, 0)) {
        LOG_I("PHY RF init failed!\r\n");
        led_set(0, 0, 0);   /* 灭灯 = RF 初始化失败 */
        return -1;
    }
    LOG_I("PHY RF init success!\r\n");

    extern void interrupt0_handler(void);
    bflb_irq_attach(WIFI_IRQn, (irq_callback)interrupt0_handler, NULL);
    bflb_irq_enable(WIFI_IRQn);

    xTaskCreate(wifi_main, (char *)"fw", WIFI_STACK_SIZE, NULL, TASK_PRIORITY_FW, &wifi_fw_task);
    return 0;
}

int main(void)
{
    board_init();
    led_init();
    led_set(1, 0, 0);   /* 红 = board_init 完成 */

    bflb_mtd_init();
    led_set(1, 1, 0);   /* 黄 = mtd_init 完成 */

    uart0 = bflb_device_get_by_name("uart0");
    shell_init_with_task(uart0);
    tcpip_init(NULL, NULL);
    led_set(0, 1, 0);   /* 绿 = shell+tcpip 完成 */

    g_wifi_act_sem = xSemaphoreCreateBinary();
    xTaskCreate(wifi_action_task, "wifictl", 2048, NULL, 15, NULL);

    if (wifi_start_firmware_task() != 0) {
        led_set(0, 0, 0);   /* 灭灯 = RF 初始化失败 */
    } else {
        led_set(0, 1, 1);   /* 青 = WiFi 任务已创建 */
    }

    ink_protocol_init();
    ble_central_init();
    mqtt_client_start();

    vTaskStartScheduler();

    while (1) {
    }
}
