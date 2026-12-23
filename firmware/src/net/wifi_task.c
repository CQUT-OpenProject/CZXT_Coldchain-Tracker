/*
 * Wi-Fi STA 配网与断线自动重连任务（ColdWifi）。
 *
 * 设计特点：
 * 1. 中断上下半部分离：UART0 接收回调 on_uart_rx() 仅在中断上下文将字节拷贝进静态帧缓冲并置
 *    frame_ready 标志，所有帧解析、CRC 校验、NV 持久化与联网操作都在任务上下文完成。
 * 2. 凭据安全擦除：消费完配网帧和临时凭据后，使用 volatile 逐字节清零（防止编译器优化掉 memset）。
 * 3. 独立指数退避重连：Wi-Fi 断连后由本任务独立按 1s -> 2s -> 4s -> 8s -> 16s 退避重连，
 *    绝不阻塞采样任务（Coldchain）和本地落盘任务（Journal）。
 */

#include "wifi_frame.h"
#include "soc_osal.h"
#include "systick.h"
#include "uart.h"
#include "wifi_device.h"
#include "lwip/netifapi.h"
#include <string.h>

// UART0 与调试输出共用；仅在 Wi-Fi 模式下接管 SDK 的 AT 接收回调。
#if COLDCHAIN_MQTT
#include "cloud.h"
#include "nv.h"

#define PROFILE_NV_KEY 0x5cc1u

// 持久化保存在用户 NV 中的两段原始校验帧（云凭据 CCI2 + 热点凭据 CCW1）
typedef struct {
    char cloud[305];
    char wifi[WIFI_FRAME_MAX + 1];
} SavedFrames;

static SavedFrames saved_frames;
static CloudProfile saved_cloud_profile;
static bool save_pending;
static char rx_frame[304];

// 启动时从用户 NV 读出并双重校验保存的云凭据与热点凭据。
static bool restore_saved_profile(WifiCredentials *credentials)
{
    uint16_t actual_len = 0;
    errcode_t rc = uapi_nv_read(PROFILE_NV_KEY, sizeof(saved_frames), &actual_len,
                                (uint8_t *)&saved_frames);
    bool valid = (rc == ERRCODE_SUCC) &&
                 actual_len == sizeof(saved_frames) &&
                 saved_frames.cloud[304] == '\0' &&
                 saved_frames.wifi[WIFI_FRAME_MAX] == '\0' &&
                 profile_decode(saved_frames.cloud, strlen(saved_frames.cloud),
                                &saved_cloud_profile) &&
                 wifi_decode(saved_frames.wifi, strlen(saved_frames.wifi), credentials);
    if (!valid) {
        osal_printk("Coldchain: profile=unavailable rc=0x%x\r\n", (unsigned)rc);
        return false;
    }
    return true;
}

// 取得 DHCP 租约确认热点真实可用后，才将配网凭据写入用户 NV 并读回逐字节比对。
static void persist_profile_to_nv(void)
{
    SavedFrames verify_buf;
    uint16_t actual_len = 0;
    errcode_t rc = uapi_nv_read(PROFILE_NV_KEY, sizeof(verify_buf), &actual_len,
                                (uint8_t *)&verify_buf);

    // 仅允许写入空槽位或覆盖本程序写入的旧 CCI2 记录，防止误覆写其他 NV 项
    bool can_write = (rc == ERRCODE_NV_KEY_NOT_FOUND) ||
                     (rc == ERRCODE_SUCC && actual_len == sizeof(verify_buf) &&
                      memcmp(verify_buf.cloud, "CCI2=", 5) == 0);
    if (can_write) {
        rc = uapi_nv_write(PROFILE_NV_KEY, (const uint8_t *)&saved_frames, sizeof(saved_frames));
        if (rc == ERRCODE_SUCC) {
            rc = uapi_nv_read(PROFILE_NV_KEY, sizeof(verify_buf), &actual_len,
                              (uint8_t *)&verify_buf);
        }
        if (rc == ERRCODE_SUCC && actual_len == sizeof(verify_buf) &&
            memcmp(&verify_buf, &saved_frames, actual_len) == 0) {
            osal_printk("Coldchain: wifi=saved\r\n");
            save_pending = false;
            return;
        }
    }
    osal_printk("Coldchain: wifi=save_error rc=0x%x\r\n", (unsigned)rc);
}
#else
static char rx_frame[WIFI_FRAME_MAX];
#endif

// 中断与任务共享的串口行缓冲状态
static size_t rx_used;
static bool rx_ready;
static bool rx_discard;

/* ========================== 串口中断上半部与安全清零 ========================== */

// UART0 接收中断回调（上半部）：仅按行收集字节到静态缓冲区，遇到 '\n' 后置位 rx_ready 交由任务处理。
static void on_uart_rx(const void *bytes, uint16_t size, bool error)
{
    // 上一帧尚未被任务消费前不覆盖缓冲区
    if (rx_ready) {
        return;
    }
    if (error || !bytes) {
        rx_discard = true;
        return;
    }

    const uint8_t *src = bytes;
    for (unsigned i = 0; i < size; ++i) {
        if (src[i] == '\n') {
            if (rx_used > 0 && !rx_discard) {
                rx_ready = true;
                return;
            }
            rx_used = 0;
            rx_discard = false;
        } else if (rx_used == sizeof(rx_frame)) {
            // 超长帧标记丢弃，直到遇到下一个换行符再重新同步
            rx_discard = true;
        } else if (!rx_discard) {
            rx_frame[rx_used++] = (char)src[i];
        }
    }
}

// 防止编译器死存储消除优化的敏感内存清零函数。
static void clear_sensitive_bytes(void *p, size_t n)
{
    volatile uint8_t *dst = p;
    while (n-- > 0) {
        *dst++ = 0;
    }
}

static bool frame_equals(const char *literal, size_t literal_len)
{
    return rx_used == literal_len && memcmp(rx_frame, literal, literal_len) == 0;
}

/* ========================== 配网握手下半部（任务上下文） ========================== */

static void wait_for_provision(wifi_sta_config_stru *config)
{
    WifiCredentials credentials;
#if COLDCHAIN_MQTT
    bool has_stored = restore_saved_profile(&credentials);
    bool permanent_mode = false;
    // 上电预留 4 秒串口配网窗口；无人操作时自动使用 NV 中保存的凭据上线
    uint64_t autostart_deadline = uapi_systick_get_ms() + 4000;
#endif

    for (;;) {
        unsigned key = osal_irq_lock();
        bool available = rx_ready;
        osal_irq_restore(key);

        if (!available) {
#if COLDCHAIN_MQTT
            if (has_stored && uapi_systick_get_ms() >= autostart_deadline) {
                if (!cloud_autostart(&saved_cloud_profile)) {
                    osal_printk("Coldchain: profile=start_error\r\n");
                    has_stored = false;
                    continue;
                }
                osal_printk("Coldchain: profile=restored\r\n");
                break;
            }
#endif
            osal_msleep(20);
            continue;
        }

        // rx_ready 为 true 期间，中断不会写入 rx_frame，可安全解析整帧
        bool is_wifi_ping = frame_equals("CCW1?", 5);
        bool wifi_accepted = !is_wifi_ping && wifi_decode(rx_frame, rx_used, &credentials);

#if COLDCHAIN_MQTT
        bool is_profile_ping = frame_equals("CCI2?", 5);
        bool profile_decoded = profile_decode(rx_frame, rx_used, &saved_cloud_profile);
        if (profile_decoded) {
            permanent_mode = true;
            memset(&saved_frames, 0, sizeof(saved_frames));
            memcpy(saved_frames.cloud, rx_frame, rx_used);
        }

        bool is_cloud_ping = frame_equals("CCI1?", 5);
        bool temp_cloud_ok = !permanent_mode && rx_used > 5 &&
                             memcmp(rx_frame, "CCI1=", 5) == 0 &&
                             cloud_provision(rx_frame, rx_used);

        // 串口收到任何新云凭据后取消旧 NV 自动恢复
        if (temp_cloud_ok || profile_decoded) {
            has_stored = false;
        }
        // 收到配网握手探测帧时顺延等待窗口，方便主机脚本继续发送
        if (is_profile_ping || is_cloud_ping || is_wifi_ping) {
            autostart_deadline = uapi_systick_get_ms() + 6000;
        }
        if (wifi_accepted && permanent_mode) {
            memcpy(saved_frames.wifi, rx_frame, rx_used);
            wifi_accepted = cloud_autostart(&saved_cloud_profile);
            save_pending = wifi_accepted;
        }
#endif

        // 立刻擦除串口帧缓冲中的密码原文，并归还缓冲区给中断上半部
        clear_sensitive_bytes(rx_frame, sizeof(rx_frame));
        key = osal_irq_lock();
        rx_used = 0;
        rx_ready = false;
        osal_irq_restore(key);

#if COLDCHAIN_MQTT
        if (is_profile_ping || profile_decoded) {
            osal_printk("Coldchain: wifi=%s\r\n",
                        is_profile_ping ? "profile_ready" : "cloud_accepted");
            continue;
        }
        if (is_cloud_ping || temp_cloud_ok) {
            osal_printk("Coldchain: wifi=%s\r\n",
                        is_cloud_ping ? "cloud_ready" : "cloud_accepted");
            continue;
        }
#endif

        if (wifi_accepted) {
            break;
        }
        osal_printk("Coldchain: wifi=%s\r\n", is_wifi_ping ? "ready" : "invalid");
    }

    memcpy(config->ssid, credentials.ssid, sizeof(credentials.ssid));
    memcpy(config->pre_shared_key, credentials.password, sizeof(credentials.password));
    clear_sensitive_bytes(&credentials, sizeof(credentials));
    config->ip_type = DHCP;
    osal_printk("Coldchain: wifi=accepted\r\n");
}

/* ========================== 热点扫描、关联与 DHCP 维持 ========================== */

static volatile bool scan_done;

static void on_scan_finished(int32_t state, int32_t size)
{
    (void)state;
    (void)size;
    scan_done = true;
}

static const wifi_event_stru wifi_events = {
    .wifi_event_scan_state_changed = on_scan_finished
};

// 定向扫描目标 SSID，仅接受 WPA2-PSK / WPA2-WPA3 混合 / SAE 加密热点，拒绝开放网络。
static bool find_target_ap(wifi_sta_config_stru *config)
{
    wifi_scan_params_stru query = {.scan_type = WIFI_SSID_SCAN};
    memcpy(query.ssid, config->ssid, sizeof(query.ssid));
    query.ssid_len = (int8_t)strlen((const char *)config->ssid);

    scan_done = false;
    errcode_t rc = wifi_sta_scan_advance(&query);
    if (rc != ERRCODE_SUCC) {
        osal_printk("Coldchain: wifi=scan_error rc=0x%x\r\n", (unsigned)rc);
        return false;
    }

    uint64_t deadline = uapi_systick_get_ms() + 8000;
    while (!scan_done && uapi_systick_get_ms() < deadline) {
        osal_msleep(100);
    }
    if (!scan_done) {
        wifi_sta_scan_stop();
        osal_printk("Coldchain: wifi=scan_timeout\r\n");
        return false;
    }

    static wifi_scan_info_stru aps[16];
    uint32_t count = sizeof(aps) / sizeof(aps[0]);
    rc = wifi_sta_get_scan_info(aps, &count);
    if (rc != ERRCODE_SUCC || count > sizeof(aps) / sizeof(aps[0])) {
        osal_printk("Coldchain: wifi=scan_result_error rc=0x%x\r\n", (unsigned)rc);
        return false;
    }

    for (uint32_t i = 0; i < count; ++i) {
        wifi_scan_info_stru *ap = &aps[i];
        if (strncmp(ap->ssid, (const char *)config->ssid, sizeof(ap->ssid)) != 0) {
            continue;
        }
        osal_printk("Coldchain: wifi=found channel=%d rssi=%d security=%d\r\n",
                    (int)ap->channel_num, (int)ap->rssi, (int)ap->security_type);

        bool supported_sec = (ap->security_type == WIFI_SEC_TYPE_WPA2PSK) ||
                             (ap->security_type == WIFI_SEC_TYPE_WPA3_WPA2_PSK_MIX) ||
                             (ap->security_type == WIFI_SEC_TYPE_SAE);
        if (!supported_sec) {
            osal_printk("Coldchain: wifi=unsupported\r\n");
            continue;
        }
        config->security_type = ap->security_type;
        memcpy(config->bssid, ap->bssid, sizeof(config->bssid));
        return true;
    }

    osal_printk("Coldchain: wifi=no_match\r\n");
    return false;
}

static bool is_ap_associated(void)
{
    wifi_linked_info_stru info = {0};
    return wifi_sta_get_ap_info(&info) == 0 && info.conn_state == WIFI_CONNECTED;
}

// 执行一次完整的“扫描 -> 关联 -> DHCP 获取 IP -> 持续保活监控”流程。
static bool run_wifi_connection(wifi_sta_config_stru *config)
{
    if (!find_target_ap(config)) {
        return false;
    }
    errcode_t rc = wifi_sta_connect(config);
    if (rc != ERRCODE_SUCC) {
        osal_printk("Coldchain: wifi=connect_error rc=0x%x\r\n", (unsigned)rc);
        return false;
    }

    uint64_t deadline = uapi_systick_get_ms() + 15000;
    while (!is_ap_associated()) {
        if (uapi_systick_get_ms() >= deadline) {
            osal_printk("Coldchain: wifi=association_timeout\r\n");
            return false;
        }
        osal_msleep(250);
    }

    struct netif *iface = netifapi_netif_find("wlan0");
    if (!iface || netifapi_dhcp_start(iface) != ERR_OK) {
        osal_printk("Coldchain: wifi=dhcp_start_error\r\n");
        return false;
    }

    deadline = uapi_systick_get_ms() + 15000;
    bool online = false;
    while (is_ap_associated()) {
        if (netifapi_dhcp_is_bound(iface) == ERR_OK) {
            if (!online) {
#if COLDCHAIN_MQTT
                if (save_pending) {
                    persist_profile_to_nv();
                }
#endif
                osal_printk("Coldchain: wifi=online\r\n");
#if COLDCHAIN_MQTT
                cloud_online(true);
#endif
                online = true;
            }
        } else if (online || uapi_systick_get_ms() >= deadline) {
            break;
        }
        osal_msleep(online ? 1000 : 250);
    }

#if COLDCHAIN_MQTT
    cloud_online(false);
#endif
    netifapi_dhcp_stop(iface);
    osal_printk("Coldchain: wifi=%s\r\n", online ? "disconnected" : "dhcp_failed");
    return online;
}

int coldchain_wifi(void *arg)
{
    (void)arg;
    while (!wifi_is_wifi_inited()) {
        osal_msleep(100);
    }
    if (!wifi_is_sta_enabled() && wifi_sta_enable() != 0) {
        osal_printk("Coldchain: wifi=enable_error\r\n");
        return -1;
    }
    if (wifi_register_event_cb(&wifi_events) != 0) {
        osal_printk("Coldchain: wifi=event_error\r\n");
        return -1;
    }

    // 接管 UART0 接收回调用于配网握手，替换掉 SDK 默认的 AT 指令接收回调
    uapi_uart_unregister_rx_callback(CONFIG_AT_UART);
    if (uapi_uart_register_rx_callback(CONFIG_AT_UART, UART_RX_CONDITION_FULL_OR_IDLE,
                                       1, on_uart_rx) != 0) {
        osal_printk("Coldchain: wifi=uart_error\r\n");
        return -1;
    }

    wifi_sta_config_stru config = {0};
    osal_printk("Coldchain: wifi=waiting\r\n");
    wait_for_provision(&config);

    // 断线自动重连主循环：失败次数按指数退避（2s -> 4s -> 8s -> 16s 封顶）
    unsigned consecutive_failures = 0;
    for (;;) {
        bool was_online = run_wifi_connection(&config);
        wifi_sta_disconnect();
        if (was_online) {
            consecutive_failures = 0;
        } else if (consecutive_failures < 4) {
            ++consecutive_failures;
        }
        osal_msleep(1000u << consecutive_failures);
    }
    return 0;
}
