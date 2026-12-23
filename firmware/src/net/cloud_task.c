/*
 * 云端网络任务（Cloud）：负责 NTP 授时、TLS 1.2/MQTT 3.1.1 建链、周期上报与断线重连。
 *
 * 编译模式：
 * - 普通诊断模式（COLDCHAIN_DURABLE=0）：采样与事件经 RAM 消息队列直接按 30s 封包上报。
 * - 持久化追溯模式（COLDCHAIN_DURABLE=1）：包含 durable.inc 启动独立 Journal 任务落盘，
 *   本任务订阅下行主题、每 10s 上报状态心跳、发送封存卷（sealed）并在收到 CC1 回执后触发回收。
 */

#include "cloud.h"
#include "iotda_ca.h"
#include "soc_osal.h"
#include "systick.h"
#include "trng.h"
#include "mbedtls/net_sockets.h"
#include "mbedtls/ssl.h"
#include "mbedtls/md.h"
#include <string.h>
#include <sys/time.h>
#include <time.h>
#include <stdio.h>

#ifndef MBEDTLS_KEY_EXCHANGE_ECDHE_RSA_ENABLED
#error "IoTDA requires ECDHE-RSA in the WS63 hardware adapter"
#endif
#ifndef MBEDTLS_HAVE_TIME_DATE
#error "IoTDA requires certificate date verification"
#endif

// MQTT 3.1.1 控制报文首字节常量
#define MQTT_PKT_CONNACK      0x20u
#define MQTT_PKT_PUBLISH_QOS0 0x30u
#define MQTT_PKT_PUBACK       0x40u
#define MQTT_PKT_SUBACK       0x90u
#define MQTT_PKT_PINGREQ      0xc0u
#define MQTT_PKT_PINGRESP     0xd0u

static CloudProfile profile;
static bool autonomous;

static CloudLogin login;
static unsigned long samples, events;
static bool enabled, provisioned, linked;
static uint64_t sync_ms;

// 将二进制字节数组编码为小写十六进制字符串（dst 需至少 2 * n + 1 字节）。
static void hex_encode(char *dst, const uint8_t *src, size_t n)
{
    static const char digits[] = "0123456789abcdef";
    for (size_t i = 0; i < n; ++i) {
        dst[2 * i] = digits[src[i] >> 4];
        dst[2 * i + 1] = digits[src[i] & 0x0fu];
    }
    dst[2 * n] = '\0';
}

// 静态分配发送报文缓冲区，彻底避免在任务栈或堆上申请大块内存
#if COLDCHAIN_DURABLE
static uint8_t packet[24000];
#include "durable.inc"
#else
static uint8_t packet[15000];
static Sample batch[30];
#endif

/* ========================== 队列初始化与跨任务入队接口 ========================== */

void cloud_init(void)
{
#if COLDCHAIN_DURABLE
    size_t sample_item_size = sizeof(TaggedTick);
    size_t event_item_size = sizeof(TaggedEvent);
#else
    size_t sample_item_size = sizeof(Sample);
    size_t event_item_size = sizeof(Event);
#endif

    // 创建 60 项采样队列与 8 项即时告警队列，实现采集任务与网络/存储任务的异步解耦
    if (osal_msg_queue_create("uplink", 60, &samples, 0, sample_item_size) != 0) {
        return;
    }
    if (osal_msg_queue_create("alerts", 8, &events, 0, event_item_size) != 0) {
        osal_msg_queue_delete(samples);
        return;
    }

#if COLDCHAIN_DURABLE
    if (!osal_kthread_create(journal_task, NULL, "Journal", 12288)) {
        return;
    }
#endif
    enabled = true;
}

void cloud_online(bool online)
{
    unsigned key = osal_irq_lock();
    linked = online;
#if COLDCHAIN_DURABLE
    if (!online) {
        pending_control.expires = 0;
        ping_probe_requested = false;
        ping_probe_ok = false;
    }
#endif
    osal_irq_restore(key);
}

static bool is_wifi_online(void)
{
    unsigned key = osal_irq_lock();
    bool up = linked;
    osal_irq_restore(key);
    return up;
}

// 非持久化诊断模式下的采样入队接口（校时前不入队，避免时间无效）。
void cloud_sample(const Sample *s)
{
    unsigned key = osal_irq_lock();
    bool active = provisioned;
    osal_irq_restore(key);
    if (!active) {
        return;
    }

    Sample copy = *s;
    if (copy.time.uptime_ms < sync_ms) {
        return;
    }
    copy.time.utc_ms = (int64_t)(login.epoch_ms + copy.time.uptime_ms - sync_ms);
    if (osal_msg_queue_write_copy(samples, &copy, sizeof(copy), 0) != 0) {
        osal_printk("Coldchain: mqtt=sample_dropped seq=%u\r\n", (unsigned)s->seq);
    }
}

// 即时告警事件入队接口（温度超限/恢复、存储写满/恢复均走独立高优队列立即发送）。
void cloud_event(const Event *e)
{
    if (!enabled) {
        return;
    }
#if COLDCHAIN_DURABLE
    TaggedEvent copy = {.event = *e};
    resolve_batch_label(copy.batch);
#else
    Event copy = *e;
#endif
    if (osal_msg_queue_write_copy(events, &copy, sizeof(copy), 0) != 0) {
        osal_printk("Coldchain: mqtt=event_dropped seq=%u\r\n", (unsigned)e->seq);
    }
}

/* ========================== TLS 硬件随机数与 MQTT 请求-应答 ========================== */

static int random_bytes(void *ctx, unsigned char *out, size_t len)
{
    (void)ctx;
    return uapi_drv_cipher_trng_get_random_bytes(out, (uint32_t)len) == 0 ? 0 : -1;
}

// 发送当前 packet 缓冲中的整帧 MQTT 报文，并阻塞等待匹配的确认报文（CONNACK / PUBACK / SUBACK / PINGRESP）。
static int mqtt_exchange(mbedtls_ssl_context *ssl, size_t size, uint8_t expected_type, uint16_t id)
{
    if (size == 0) {
        return -1;
    }
    for (size_t pos = 0; pos < size;) {
        int written = mbedtls_ssl_write(ssl, packet + pos, size - pos);
        if (written <= 0) {
            return written != 0 ? written : -2;
        }
        pos += (size_t)written;
    }

#if COLDCHAIN_DURABLE
    // 持久化模式在等待应答期间，可能交错收到云端推送的下行 PUBLISH，由 receive_frame 顺带处理
    int result;
    do {
        result = receive_frame(ssl, expected_type, id);
    } while (result == 0);
    return result == 1 ? 0 : -1;
#else
    uint8_t ack[4];
    for (size_t pos = 0; pos < sizeof(ack);) {
        int got = mbedtls_ssl_read(ssl, ack + pos, sizeof(ack) - pos);
        if (got <= 0) {
            return got != 0 ? got : -3;
        }
        pos += (size_t)got;
    }
    if (ack[0] != expected_type || ack[1] != 2 ||
        ack[2] != (uint8_t)(id >> 8) || ack[3] != (uint8_t)(id & 0xffu)) {
        return -100 - (int)ack[3];
    }
    return 0;
#endif
}

/* ========================== 上报主循环（诊断模式 / 持久化模式） ========================== */

#if !COLDCHAIN_DURABLE
static int publish_diagnostics(mbedtls_ssl_context *ssl)
{
    static size_t count;
    static Event event;
    static bool event_pending;
    static uint64_t flush_at;

    Config cfg = {
        .device = login.device,
        .batch = "board-diagnostics",
        .boot = login.boot,
        .volume = login.boot,
        .low10 = 20,
        .high10 = 80
    };
    uint16_t packet_id = 1;

    while (is_wifi_online()) {
        // 1. 优先取出并发送即时告警事件
        unsigned ev_size = sizeof(event);
        if (!event_pending && osal_msg_queue_read_copy(events, &event, &ev_size, 0) == 0) {
            event_pending = true;
            if (event.time.uptime_ms >= sync_ms) {
                event.time.utc_ms = (int64_t)(login.epoch_ms + event.time.uptime_ms - sync_ms);
            }
        }

        // 2. 若无待发事件，则凑满 30 条或到达 30 秒窗口截止时间后打包发送采样
        if (!event_pending && count < 30) {
            unsigned sample_size = sizeof(Sample);
            if (osal_msg_queue_read_copy(samples, &batch[count], &sample_size, 0) == 0) {
                if (count == 0) {
                    flush_at = batch[0].time.uptime_ms + 30000;
                }
                ++count;
                if (count < 30) {
                    continue;
                }
            }
            if (count == 0 || (count < 30 && uapi_systick_get_ms() < flush_at)) {
                osal_msleep(50);
                continue;
            }
        }

        size_t len = mqtt_publish_packet(packet, sizeof(packet), &cfg, packet_id,
                                         batch, event_pending ? 0 : count,
                                         event_pending ? &event : NULL);
        int rc = mqtt_exchange(ssl, len, MQTT_PKT_PUBACK, packet_id);
        if (rc != 0) {
            return rc;
        }

        osal_printk("Coldchain: mqtt=puback id=%u samples=%u seq=%u\r\n",
                    (unsigned)packet_id, event_pending ? 0 : (unsigned)count,
                    (unsigned)(event_pending ? event.seq : batch[0].seq));
        if (event_pending) {
            event_pending = false;
        } else {
            count = 0;
        }
        if (++packet_id == 0) {
            packet_id = 1;
        }
    }
    return -4;
}
#endif

#if COLDCHAIN_DURABLE
// 断线时保留尚未收到 PUBACK 的事件，重连后优先重发，不丢即时告警。
static bool event_pending;

// 准备下一条待发送的 PUBLISH 报文：优先发即时事件，其次发到期的 READY 封存卷（45s 重发退避）。
static int prepare_durable_publish(bool initialized, uint16_t packet_id, size_t *length_out)
{
    static TaggedEvent tagged;
    unsigned ev_size = sizeof(tagged);

    if (initialized && !event_pending &&
        osal_msg_queue_read_copy(events, &tagged, &ev_size, 0) == 0) {
        event_pending = true;
        if (tagged.batch[0] == '\0') {
            resolve_batch_label(tagged.batch);
        }
        if (tagged.event.time.uptime_ms >= sync_ms) {
            tagged.event.time.utc_ms =
                (int64_t)(login.epoch_ms + tagged.event.time.uptime_ms - sync_ms);
        }
    }

    *length_out = 0;
    if (event_pending) {
        char volume[48];
        format_volume_id(volume, tagged.event.sample_seq);
        Config cfg = {
            .device = login.device,
            .batch = tagged.batch,
            .boot = login.boot,
            .volume = volume,
            .low10 = 20,
            .high10 = 80
        };
        *length_out = mqtt_publish_packet(packet, sizeof(packet), &cfg, packet_id,
                                          NULL, 0, &tagged.event);
        return *length_out > 0 ? 0 : -1;
    }

    // 扫描 4 个槽位，选取已封卷且超过重发退避期的卷打包为 sealed 报文并计算预期回执
    uint64_t now_ms = uapi_systick_get_ms();
    for (unsigned i = 0; i < LOG_CAPACITY; ++i) {
        if (get_slot_phase(i) != SLOT_READY || ring[i].retry_at_ms > now_ms) {
            continue;
        }
        *length_out = mqtt_seal(packet, sizeof(packet), &ring[i].data, packet_id,
                                receipt_hash, ring[i].receipt);
        if (*length_out == 0) {
            return -1;
        }
        ring[i].retry_at_ms = now_ms + 45000;
        osal_printk("Coldchain: journal=send slot=%u id=%u\r\n", i, (unsigned)packet_id);
        break;
    }
    return 0;
}

static int publish_durable(mbedtls_ssl_context *ssl, mbedtls_net_context *net)
{
    // 1. 订阅本设备下行主题，用于接收整卷确认回执（CC1）和批次控制指令（B1）
    size_t sub_len = mqtt_subscribe(packet, sizeof(packet), login.device);
    int rc = mqtt_exchange(ssl, sub_len, MQTT_PKT_SUBACK, 1);
    if (rc != 0) {
        return rc;
    }

    // 2. 为本次 MQTT 会话生成随机 16 位十六进制会话令牌，防止重放历史控制指令
    uint8_t nonce[8];
    if (random_bytes(NULL, nonce, sizeof(nonce)) != 0) {
        return -1;
    }
    char token[17];
    hex_encode(token, nonce, sizeof(nonce));
    unsigned lock = osal_irq_lock();
    memcpy(active_session, token, sizeof(active_session));
    osal_irq_restore(lock);

    uint16_t packet_id = 2; // Packet ID 1 已用于 SUBSCRIBE
    uint64_t next_state_report_ms = 0;
    uint64_t next_ping_ms = 0;
    uint32_t last_reported_version = 0;

    while (is_wifi_online()) {
        unsigned key = osal_irq_lock();
        bool initialized = journal_restored;
        bool need_probe = ping_probe_requested;
        osal_irq_restore(key);

        uint64_t now_ms = uapi_systick_get_ms();
        Trip trip = snapshot_active_trip();

        // A. 每 10 秒或在批次版本变更时立即上报一次在线状态心跳
        if (initialized && (now_ms >= next_state_report_ms || trip.version != last_reported_version)) {
            size_t len = mqtt_state(packet, sizeof(packet), login.device, packet_id, active_session,
                                    &trip, utc_now(), cloud_storage() == STORE_OK);
            if (mqtt_exchange(ssl, len, MQTT_PKT_PUBACK, packet_id) != 0) {
                return -1;
            }
            last_reported_version = trip.version;
            next_state_report_ms = now_ms + 10000;
            next_ping_ms = now_ms + 45000;
            if (++packet_id == 0) {
                packet_id = 2;
            }
            continue;
        }

        // B. 响应 Journal 任务的批次切换探活请求，或按 45 秒周期发送 MQTT 保活 PINGREQ
        if (need_probe || now_ms >= next_ping_ms) {
            packet[0] = MQTT_PKT_PINGREQ;
            packet[1] = 0;
            if (mqtt_exchange(ssl, 2, MQTT_PKT_PINGRESP, 0) != 0) {
                return -1;
            }
            if (need_probe) {
                key = osal_irq_lock();
                ping_probe_ok = ping_probe_requested;
                ping_probe_requested = false;
                osal_irq_restore(key);
            }
            next_ping_ms = now_ms + 45000;
        }

        // C. 尝试发送即时事件或待确认的封存卷
        size_t pub_len = 0;
        if (prepare_durable_publish(initialized, packet_id, &pub_len) != 0) {
            return -1;
        }
        if (pub_len > 0) {
            rc = mqtt_exchange(ssl, pub_len, MQTT_PKT_PUBACK, packet_id);
            if (rc != 0) {
                return rc;
            }
            event_pending = false;
            if (++packet_id == 0) {
                packet_id = 2;
            }
            continue;
        }

        // D. 空闲时等待最多 100ms 监听下行回执与批次切换指令
        fd_set reads;
        FD_ZERO(&reads);
        FD_SET(net->fd, &reads);
        struct timeval wait = {.tv_sec = 0, .tv_usec = 100000};
        int ready = mbedtls_ssl_check_pending(ssl)
                        ? 1
                        : select(net->fd + 1, &reads, NULL, NULL, &wait);
        if (ready < 0 || (ready > 0 && receive_frame(ssl, 0, 0) < 0)) {
            return -1;
        }
    }
    return -4;
}
#endif

/* ========================== TLS 建链、NTP 授时与凭据签名 ========================== */

static int run_mqtt_session(void)
{
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config conf;
    mbedtls_net_context net;
    mbedtls_x509_crt ca;
    size_t conn_len;
    mbedtls_ssl_init(&ssl);
    mbedtls_ssl_config_init(&conf);
    mbedtls_net_init(&net);
    mbedtls_x509_crt_init(&ca);

    const char *stage = "ca";
    int rc = mbedtls_x509_crt_parse_der(&ca, iotda_root, sizeof(iotda_root));
    if (rc != 0) {
        goto done;
    }

    stage = "config";
    rc = mbedtls_ssl_config_defaults(&conf, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM,
                                     MBEDTLS_SSL_PRESET_DEFAULT);
    if (rc != 0) {
        goto done;
    }

    // 仅启用 ECDHE-RSA + AES-GCM 与 P-256 曲线，强制校验证书信任链和主机名
    static const int cipher_suites[] = {
        MBEDTLS_TLS_ECDHE_RSA_WITH_AES_128_GCM_SHA256,
        MBEDTLS_TLS_ECDHE_RSA_WITH_AES_256_GCM_SHA384,
        0
    };
    static const uint16_t curves[] = {MBEDTLS_SSL_IANA_TLS_GROUP_SECP256R1, 0};
    mbedtls_ssl_conf_ciphersuites(&conf, cipher_suites);
    mbedtls_ssl_conf_groups(&conf, curves);
    mbedtls_ssl_conf_authmode(&conf, MBEDTLS_SSL_VERIFY_REQUIRED);
    mbedtls_ssl_conf_ca_chain(&conf, &ca, NULL);
    mbedtls_ssl_conf_rng(&conf, random_bytes, NULL);
    mbedtls_ssl_conf_read_timeout(&conf, 12000);

    rc = mbedtls_ssl_setup(&ssl, &conf);
    if (rc != 0) {
        goto done;
    }
    rc = mbedtls_ssl_set_hostname(&ssl, login.host);
    if (rc != 0) {
        goto done;
    }

    stage = "tcp";
    rc = mbedtls_net_connect(&net, login.host, "8883", MBEDTLS_NET_PROTO_TCP);
    if (rc != 0) {
        goto done;
    }
    mbedtls_ssl_set_bio(&ssl, &net, mbedtls_net_send, mbedtls_net_recv, mbedtls_net_recv_timeout);

    stage = "tls";
    rc = mbedtls_ssl_handshake(&ssl);
    if (rc != 0) {
        osal_printk("Coldchain: mqtt=verify flags=0x%x\r\n",
                    (unsigned)mbedtls_ssl_get_verify_result(&ssl));
        goto done;
    }

    stage = "connect";
    conn_len = mqtt_connect_packet(packet, sizeof(packet), &login);
    rc = mqtt_exchange(&ssl, conn_len, MQTT_PKT_CONNACK, 0);
    // 发送完毕立即擦除缓冲中的密码明文
    memset(packet, 0, sizeof(packet));
    if (rc != 0) {
        goto done;
    }

    osal_printk("Coldchain: mqtt=online boot=%s\r\n", login.boot);
    stage = "publish";
#if COLDCHAIN_DURABLE
    rc = publish_durable(&ssl, &net);
#else
    rc = publish_diagnostics(&ssl);
#endif

done:
#if COLDCHAIN_DURABLE
    disconnect_control();
#endif
    osal_printk("Coldchain: mqtt=%s_error rc=%d\r\n", stage, rc);
    mbedtls_net_free(&net);
    mbedtls_ssl_free(&ssl);
    mbedtls_ssl_config_free(&conf);
    mbedtls_x509_crt_free(&ca);
    return rc;
}

// 依次向三个国内 NTP 服务器请求 UTC 时间，用于 TLS 证书有效期校验与采样时间戳锚定。
static bool sync_clock_ntp(void)
{
    static const char *const ntp_servers[] = {
        "ntp.aliyun.com", "time1.cloud.tencent.com", "cn.pool.ntp.org"
    };

    for (unsigned i = 0; is_wifi_online() && i < sizeof(ntp_servers) / sizeof(ntp_servers[0]); ++i) {
        uint8_t request[48] = {0x23}; // LI=0, VN=4, Mode=3 (Client)
        uint8_t reply[48];
        uint8_t boot_rand[8];
        if (random_bytes(NULL, request + 40, 8) != 0 ||
            random_bytes(NULL, boot_rand, sizeof(boot_rand)) != 0) {
            return false;
        }

        mbedtls_net_context net;
        mbedtls_net_init(&net);
        uint64_t epoch_ms = 0;
        if (mbedtls_net_connect(&net, ntp_servers[i], "123", MBEDTLS_NET_PROTO_UDP) == 0 &&
            mbedtls_net_send(&net, request, sizeof(request)) == (int)sizeof(request) &&
            mbedtls_net_recv_timeout(&net, reply, sizeof(reply), 3500) == (int)sizeof(reply)) {
            epoch_ms = ntp_epoch(reply, request + 40);
        }
        mbedtls_net_free(&net);

        if (epoch_ms == 0) {
            continue;
        }

        struct timeval tv = {
            .tv_sec = (time_t)(epoch_ms / 1000),
            .tv_usec = (suseconds_t)((epoch_ms % 1000) * 1000)
        };
        if (settimeofday(&tv, NULL) != 0) {
            return false;
        }

        sync_ms = uapi_systick_get_ms();
        login.epoch_ms = epoch_ms;
#if !COLDCHAIN_DURABLE
        hex_encode(login.boot, boot_rand, sizeof(boot_rand));
#endif
        unsigned key = osal_irq_lock();
        provisioned = true;
        osal_irq_restore(key);
        osal_printk("Coldchain: clock=synced\r\n");
        return true;
    }
    return false;
}

// 按华为云 IoTDA 规范，以当前 UTC 小时（YYYYMMDDHH）为密钥对设备长期密钥做 HMAC-SHA256 派生密码。
static bool sign_mqtt_login(void)
{
    time_t now_sec = (time_t)((login.epoch_ms + uapi_systick_get_ms() - sync_ms) / 1000);
    struct tm utc;
    if (!gmtime_r(&now_sec, &utc)) {
        return false;
    }
    if (snprintf(login.hour, sizeof(login.hour), "%04d%02d%02d%02d",
                 utc.tm_year + 1900, utc.tm_mon + 1, utc.tm_mday, utc.tm_hour) != 10) {
        return false;
    }

    uint8_t digest[32];
    const mbedtls_md_info_t *sha = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    if (!sha || mbedtls_md_hmac(sha, (const uint8_t *)login.hour, 10,
                                profile.secret, profile.length, digest) != 0) {
        return false;
    }
    hex_encode(login.password, digest, sizeof(digest));
    return true;
}

static int uplink_task(void *arg)
{
    (void)arg;
    for (;;) {
        while (!is_wifi_online()) {
            osal_msleep(200);
        }
        if (autonomous && !provisioned && !sync_clock_ntp()) {
            osal_printk("Coldchain: clock=retry\r\n");
        } else if (autonomous && !sign_mqtt_login()) {
            osal_printk("Coldchain: mqtt=sign_error\r\n");
        } else {
            run_mqtt_session();
        }
        osal_msleep(10000);
    }
    return 0;
}

/* ========================== 云任务启动入口 ========================== */

// 临时配网（CCI1）启动：用串口下发的 UTC 时间直接校时并拉起 Cloud 任务。
bool cloud_provision(const char *line, size_t length)
{
    if (!enabled || provisioned || !cloud_decode(line, length, &login)) {
        return false;
    }
    sync_ms = uapi_systick_get_ms();
    struct timeval tv = {
        .tv_sec = (time_t)(login.epoch_ms / 1000),
        .tv_usec = (suseconds_t)((login.epoch_ms % 1000) * 1000)
    };
    if (settimeofday(&tv, NULL) != 0 || !osal_kthread_create(uplink_task, NULL, "Cloud", 16384)) {
        return false;
    }

    unsigned key = osal_irq_lock();
    provisioned = true;
    osal_irq_restore(key);
    return true;
}

// 自主持久化（CCP1）启动：保存长期凭据、生成随机 bootId 并拉起 Cloud 任务自动 NTP 校时与重连。
bool cloud_autostart(const CloudProfile *saved)
{
    if (!enabled || provisioned || autonomous) {
        return false;
    }
    profile = *saved;
    memcpy(login.device, profile.device, sizeof(login.device));
    memcpy(login.host, profile.host, sizeof(login.host));

#if COLDCHAIN_DURABLE
    uint8_t boot_rand[8];
    if (random_bytes(NULL, boot_rand, sizeof(boot_rand)) != 0) {
        return false;
    }
    hex_encode(login.boot, boot_rand, sizeof(boot_rand));
#endif

    autonomous = true;
    if (osal_kthread_create(uplink_task, NULL, "Cloud", 16384)) {
#if COLDCHAIN_DURABLE
        unsigned key = osal_irq_lock();
        identity_ready = true;
        osal_irq_restore(key);
#endif
        return true;
    }
    autonomous = false;
    return false;
}
