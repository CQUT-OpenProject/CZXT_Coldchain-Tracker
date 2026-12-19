#include "wifi_frame.h"
#include "soc_osal.h"
#include "systick.h"
#include "uart.h"
#include "wifi_device.h"
#include "lwip/netifapi.h"
#include <string.h>

// UART0 is shared with debug output. Replace the SDK's AT receiver only in Wi-Fi mode.
#if COLDCHAIN_MQTT
#include "cloud.h"
#include "nv.h"
#define PROFILE_KEY 0x5cc1u
typedef struct {
    char cloud[305], wifi[WIFI_FRAME_MAX + 1];
} SavedFrames;
static SavedFrames saved;
static CloudProfile profile;
static bool save_pending;
static char frame[304];

static bool restore(WifiCredentials *credentials)
{
    uint16_t n = 0;
    errcode_t rc = uapi_nv_read(PROFILE_KEY, sizeof(saved), &n, (uint8_t *)&saved);
    if (rc || n != sizeof(saved) || saved.cloud[304] || saved.wifi[WIFI_FRAME_MAX] ||
        !profile_decode(saved.cloud, strlen(saved.cloud), &profile) ||
        !wifi_decode(saved.wifi, strlen(saved.wifi), credentials)) {
        osal_printk("Coldchain: profile=unavailable rc=0x%x\r\n", (unsigned)rc);
        return false;
    }
    return true;
}

static void persist(void)
{
    SavedFrames check;
    uint16_t n = 0;
    errcode_t rc = uapi_nv_read(PROFILE_KEY, sizeof(check), &n, (uint8_t *)&check);
    if (rc == ERRCODE_NV_KEY_NOT_FOUND ||
        (!rc && n == sizeof(check) && !memcmp(check.cloud, "CCI2=", 5))) {
        rc = uapi_nv_write(PROFILE_KEY, (const uint8_t *)&saved, sizeof(saved));
        if (!rc) rc = uapi_nv_read(PROFILE_KEY, sizeof(check), &n, (uint8_t *)&check);
        if (!rc && n == sizeof(check) && !memcmp(&check, &saved, n)) {
            osal_printk("Coldchain: wifi=saved\r\n");
            save_pending = false;
            return;
        }
    }
    osal_printk("Coldchain: wifi=save_error rc=0x%x\r\n", (unsigned)rc);
}
#else
static char frame[WIFI_FRAME_MAX];
#endif
static size_t used;
static bool ready, discard;

static void receive(const void *bytes, uint16_t size, bool error)
{
    if (ready) return;
    if (error || !bytes) {
        discard = true;
        return;
    }
    const uint8_t *p = bytes;
    for (unsigned i = 0; i < size; ++i) {
        if (p[i] == '\n') {
            if (used && !discard) {
                ready = true;
                return;
            }
            used = 0;
            discard = false;
        } else if (used == sizeof(frame)) {
            discard = true;
        } else if (!discard) {
            frame[used++] = p[i];
        }
    }
}

static void clear_bytes(void *p, size_t n)
{
    volatile uint8_t *dst = p;
    while (n--) *dst++ = 0;
}

static void provision(wifi_sta_config_stru *config)
{
    WifiCredentials credentials;
#if COLDCHAIN_MQTT
    bool stored = restore(&credentials);
    bool permanent = false;
    uint64_t deadline = uapi_systick_get_ms() + 4000;
#endif
    for (;;) {
        unsigned key = osal_irq_lock();
        bool available = ready;
        osal_irq_restore(key);
        if (!available) {
#if COLDCHAIN_MQTT
            if (stored && uapi_systick_get_ms() >= deadline) {
                if (!cloud_autostart(&profile)) {
                    osal_printk("Coldchain: profile=start_error\r\n");
                    stored = false;
                    continue;
                }
                osal_printk("Coldchain: profile=restored\r\n");
                break;
            }
#endif
            osal_msleep(20);
            continue;
        }
        // A complete frame is immutable until the consumer releases it.
        bool ping = used == 5 && !memcmp(frame, "CCW1?", 5);
        bool accepted = !ping && wifi_decode(frame, used, &credentials);
#if COLDCHAIN_MQTT
        bool profile_ping = used == 5 && !memcmp(frame, "CCI2?", 5);
        bool decoded = profile_decode(frame, used, &profile);
        if (decoded) {
            permanent = true;
            memset(&saved, 0, sizeof(saved));
            memcpy(saved.cloud, frame, used);
        }
        bool cloud_ping = used == 5 && !memcmp(frame, "CCI1?", 5);
        bool configured = !permanent && used > 5 && !memcmp(frame, "CCI1=", 5) &&
                          cloud_provision(frame, used);
        if (configured || decoded) stored = false;
        if (profile_ping || cloud_ping || ping) deadline = uapi_systick_get_ms() + 6000;
        if (accepted && permanent) {
            memcpy(saved.wifi, frame, used);
            accepted = cloud_autostart(&profile);
            save_pending = accepted;
        }
#endif
        clear_bytes(frame, sizeof(frame));
        key = osal_irq_lock();
        used = 0;
        ready = false;
        osal_irq_restore(key);
#if COLDCHAIN_MQTT
        if (profile_ping || decoded) {
            osal_printk("Coldchain: wifi=%s\r\n", profile_ping ? "profile_ready" : "cloud_accepted");
            continue;
        }
        if (cloud_ping || configured) {
            osal_printk("Coldchain: wifi=%s\r\n",cloud_ping?"cloud_ready":"cloud_accepted");
            continue;
        }
#endif
        if (accepted) break;
        osal_printk("Coldchain: wifi=%s\r\n", ping ? "ready" : "invalid");
    }
    memcpy(config->ssid, credentials.ssid, sizeof(credentials.ssid));
    memcpy(config->pre_shared_key, credentials.password, sizeof(credentials.password));
    clear_bytes(&credentials, sizeof(credentials));
    config->ip_type = DHCP;
    osal_printk("Coldchain: wifi=accepted\r\n");
}

static volatile bool scan_done;

static void scanned(int32_t state, int32_t size)
{
    (void)state;
    (void)size;
    scan_done = true;
}

static const wifi_event_stru events = { .wifi_event_scan_state_changed = scanned };

static bool find_target(wifi_sta_config_stru *config)
{
    wifi_scan_params_stru query = { .scan_type = WIFI_SSID_SCAN };
    memcpy(query.ssid, config->ssid, sizeof(query.ssid));
    query.ssid_len = (int8_t)strlen((const char *)config->ssid);
    scan_done = false;
    errcode_t rc = wifi_sta_scan_advance(&query);
    if (rc) {
        osal_printk("Coldchain: wifi=scan_error rc=0x%x\r\n", (unsigned)rc);
        return false;
    }
    uint64_t deadline = uapi_systick_get_ms() + 8000;
    while (!scan_done && uapi_systick_get_ms() < deadline) osal_msleep(100);
    if (!scan_done) {
        wifi_sta_scan_stop();
        osal_printk("Coldchain: wifi=scan_timeout\r\n");
        return false;
    }
    static wifi_scan_info_stru aps[16];
    uint32_t count = sizeof(aps) / sizeof(aps[0]);
    rc = wifi_sta_get_scan_info(aps, &count);
    if (rc || count > sizeof(aps) / sizeof(aps[0])) {
        osal_printk("Coldchain: wifi=scan_result_error rc=0x%x\r\n", (unsigned)rc);
        return false;
    }
    for (uint32_t i = 0; i < count; ++i) {
        wifi_scan_info_stru *ap = &aps[i];
        if (strncmp(ap->ssid, (const char *)config->ssid, sizeof(ap->ssid))) continue;
        osal_printk("Coldchain: wifi=found channel=%d rssi=%d security=%d\r\n",
                    (int)ap->channel_num, (int)ap->rssi, (int)ap->security_type);
        if (ap->security_type != WIFI_SEC_TYPE_WPA2PSK &&
            ap->security_type != WIFI_SEC_TYPE_WPA3_WPA2_PSK_MIX &&
            ap->security_type != WIFI_SEC_TYPE_SAE) {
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

static bool linked(void)
{
    wifi_linked_info_stru info = {0};
    return wifi_sta_get_ap_info(&info) == 0 && info.conn_state == WIFI_CONNECTED;
}

static bool connect_once(wifi_sta_config_stru *config)
{
    if (!find_target(config)) return false;
    errcode_t rc = wifi_sta_connect(config);
    if (rc) {
        osal_printk("Coldchain: wifi=connect_error rc=0x%x\r\n", (unsigned)rc);
        return false;
    }
    uint64_t deadline = uapi_systick_get_ms() + 15000;
    while (!linked()) {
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
    while (linked()) {
        if (netifapi_dhcp_is_bound(iface) == ERR_OK) {
#if COLDCHAIN_MQTT
            if (!online && save_pending) persist();
#endif
            if (!online) osal_printk("Coldchain: wifi=online\r\n");
#if COLDCHAIN_MQTT
            if (!online) cloud_online(true);
#endif
            online = true;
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
    while (!wifi_is_wifi_inited()) osal_msleep(100);
    if (!wifi_is_sta_enabled() && wifi_sta_enable() != 0) {
        osal_printk("Coldchain: wifi=enable_error\r\n");
        return -1;
    }
    if (wifi_register_event_cb(&events) != 0) {
        osal_printk("Coldchain: wifi=event_error\r\n");
        return -1;
    }
    uapi_uart_unregister_rx_callback(CONFIG_AT_UART);
    if (uapi_uart_register_rx_callback(CONFIG_AT_UART, UART_RX_CONDITION_FULL_OR_IDLE,
                                        1, receive) != 0) {
        osal_printk("Coldchain: wifi=uart_error\r\n");
        return -1;
    }
    wifi_sta_config_stru config = {0};
    osal_printk("Coldchain: wifi=waiting\r\n");
    provision(&config);
    unsigned failures = 0;
    for (;;) {
        bool online = connect_once(&config);
        wifi_sta_disconnect();
        if (online) failures = 0;
        else if (failures < 4) ++failures;
        osal_msleep(1000u << failures);
    }
    return 0;
}
