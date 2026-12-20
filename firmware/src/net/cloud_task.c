#include "cloud.h"
#include "iotda_ca.h"
#include "soc_osal.h"
#include "systick.h"
#include "trng.h"
#include "mbedtls/net_sockets.h"
#include "mbedtls/ssl.h"
#include <string.h>
#include <sys/time.h>
#include <time.h>
#include <stdio.h>
#include "mbedtls/md.h"

static CloudProfile profile;
static bool autonomous;

#ifndef MBEDTLS_KEY_EXCHANGE_ECDHE_RSA_ENABLED
#error "IoTDA requires ECDHE-RSA in the WS63 hardware adapter"
#endif
#ifndef MBEDTLS_HAVE_TIME_DATE
#error "IoTDA requires certificate date verification"
#endif

static CloudLogin login;
static unsigned long samples, events;
static bool enabled, provisioned, linked;
static uint64_t sync_ms;
#if COLDCHAIN_DURABLE
static uint8_t packet[24000];
#include "durable.inc"
#else
static uint8_t packet[15000];
static Sample batch[30];
#endif

void cloud_init(void)
{
#if COLDCHAIN_DURABLE
    if (osal_msg_queue_create("uplink", 60, &samples, 0, sizeof(TaggedTick)) != 0)
        return;
#else
    if (osal_msg_queue_create("uplink", 60, &samples, 0, sizeof(Sample)) != 0)
        return;
#endif
#if COLDCHAIN_DURABLE
    size_t event_size = sizeof(TaggedEvent);
#else
    size_t event_size = sizeof(Event);
#endif
    if (osal_msg_queue_create("alerts", 8, &events, 0, event_size) != 0) {
        osal_msg_queue_delete(samples);
        return;
    }
#if COLDCHAIN_DURABLE
    if (!osal_kthread_create(journal_task, NULL, "Journal", 12288))
        return;
#endif
    enabled = true;
}

void cloud_online(bool online)
{
    unsigned key = osal_irq_lock();
    linked = online;
#if COLDCHAIN_DURABLE
    if (!online) {
        requested.expires = 0;
        probe_requested = probe_ok = false;
    }
#endif
    osal_irq_restore(key);
}

static bool online(void)
{
    unsigned key = osal_irq_lock();
    bool up = linked;
    osal_irq_restore(key);
    return up;
}

void cloud_sample(const Sample *s)
{
    unsigned key = osal_irq_lock();
    bool active = provisioned;
    osal_irq_restore(key);
    if (!active)
        return;
    Sample copy = *s;
    if (copy.time.uptime_ms < sync_ms)
        return;
    copy.time.utc_ms = (int64_t)(login.epoch_ms + copy.time.uptime_ms - sync_ms);
    if (osal_msg_queue_write_copy(samples, &copy, sizeof(copy), 0) != 0)
        osal_printk("Coldchain: mqtt=sample_dropped seq=%u\r\n", (unsigned)s->seq);
}

void cloud_event(const Event *e)
{
    if (!enabled)
        return;
#if COLDCHAIN_DURABLE
    TaggedEvent copy = {.event = *e};
    label(copy.batch);
#else
    Event copy = *e;
#endif
    if (osal_msg_queue_write_copy(events, &copy, sizeof(copy), 0) != 0)
        osal_printk("Coldchain: mqtt=event_dropped seq=%u\r\n", (unsigned)e->seq);
}

static int random_bytes(void *ctx, unsigned char *out, size_t len)
{
    (void)ctx;
    return uapi_drv_cipher_trng_get_random_bytes(out, (uint32_t)len) == 0 ? 0 : -1;
}

static int exchange(mbedtls_ssl_context *ssl, size_t size, uint8_t type, uint16_t id)
{
    if (!size)
        return -1;
    for (size_t pos = 0; pos < size;) {
        int n = mbedtls_ssl_write(ssl, packet + pos, size - pos);
        if (n <= 0)
            return n ? n : -2;
        pos += (size_t)n;
    }
#if COLDCHAIN_DURABLE
    int result;
    do {
        result = receive_frame(ssl, type, id);
    } while (result == 0);
    return result == 1 ? 0 : -1;
#else
    uint8_t ack[4];
    for (size_t pos = 0; pos < sizeof(ack);) {
        int n = mbedtls_ssl_read(ssl, ack + pos, sizeof(ack) - pos);
        if (n <= 0)
            return n ? n : -3;
        pos += (size_t)n;
    }
    if (ack[0] != type || ack[1] != 2 || ack[2] != (uint8_t)(id >> 8) || ack[3] != (uint8_t)id)
        return -100 - (int)ack[3];
    return 0;
#endif
}

#if !COLDCHAIN_DURABLE
static int publish(mbedtls_ssl_context *ssl)
{
    static size_t count;
    static Event event;
    static bool pending;
    Config cfg = {.device = login.device,
                  .batch = "board-diagnostics",
                  .boot = login.boot,
                  .volume = login.boot,
                  .low10 = 20,
                  .high10 = 80};
    uint16_t id = 1;
    static uint64_t flush_at;
    while (online()) {
        unsigned size = sizeof(event);
        if (!pending && osal_msg_queue_read_copy(events, &event, &size, 0) == 0) {
            pending = true;
            if (event.time.uptime_ms >= sync_ms)
                event.time.utc_ms = (int64_t)(login.epoch_ms + event.time.uptime_ms - sync_ms);
        }
        if (!pending && count < 30) {
            size = sizeof(Sample);
            if (osal_msg_queue_read_copy(samples, &batch[count], &size, 0) == 0) {
                if (!count)
                    flush_at = batch[0].time.uptime_ms + 30000;
                ++count;
                if (count < 30)
                    continue;
            }
            if (!count || (count < 30 && uapi_systick_get_ms() < flush_at)) {
                osal_msleep(50);
                continue;
            }
        }
        size_t n = mqtt_publish_packet(packet, sizeof(packet), &cfg, id, batch, pending ? 0 : count,
                                       pending ? &event : NULL);
        int rc = exchange(ssl, n, 0x40, id);
        if (rc)
            return rc;
        osal_printk("Coldchain: mqtt=puback id=%u samples=%u seq=%u\r\n", (unsigned)id,
                    pending ? 0 : (unsigned)count, (unsigned)(pending ? event.seq : batch[0].seq));
        if (pending)
            pending = false;
        else
            count = 0;
        if (++id == 0)
            id = 1;
    }
    return -4;
}

#endif
#if COLDCHAIN_DURABLE
// 断线时保留尚未收到 PUBACK 的事件，重连后优先重发。
static bool event_pending;

static int prepare_publish(bool initialized, uint16_t id, size_t *length)
{
    static TaggedEvent tagged;
    unsigned size = sizeof(tagged);
    if (initialized && !event_pending && !osal_msg_queue_read_copy(events, &tagged, &size, 0)) {
        event_pending = true;
        if (!tagged.batch[0])
            label(tagged.batch);
        if (tagged.event.time.uptime_ms >= sync_ms)
            tagged.event.time.utc_ms = login.epoch_ms + tagged.event.time.uptime_ms - sync_ms;
    }
    *length = 0;
    if (event_pending) {
        char volume[48];
        volume_id(volume, tagged.event.sample_seq);
        Config cfg = {.device = login.device,
                      .batch = tagged.batch,
                      .boot = login.boot,
                      .volume = volume,
                      .low10 = 20,
                      .high10 = 80};
        *length = mqtt_publish_packet(packet, sizeof(packet), &cfg, id, NULL, 0, &tagged.event);
        if (!*length)
            return -1;
    } else {
        for (unsigned i = 0; i < LOG_CAPACITY; ++i) {
            uint64_t now = uapi_systick_get_ms();
            if (phase(i) != READY || ring[i].retry > now)
                continue;
            *length = mqtt_seal(packet, sizeof(packet), &ring[i].data, id, receipt_hash,
                               ring[i].receipt);
            if (!*length)
                return -1;
            ring[i].retry = now + 45000;
            osal_printk("Coldchain: journal=send slot=%u id=%u\r\n", i, (unsigned)id);
            break;
        }
    }
    return 0;
}

static int publish_durable(mbedtls_ssl_context *ssl, mbedtls_net_context *net)
{
    int rc = exchange(ssl, mqtt_subscribe(packet, sizeof(packet), login.device), 0x90, 1);
    if (rc)
        return rc;
    uint8_t nonce[8];
    if (random_bytes(NULL, nonce, sizeof(nonce)))
        return -1;
    char token[17];
    hex_encode(token, nonce, sizeof(nonce));
    unsigned lock = osal_irq_lock();
    memcpy(connection, token, sizeof(connection));
    osal_irq_restore(lock);
    uint16_t id = 2;
    uint64_t report_at = 0, ping_at = 0;
    uint32_t previous = 0;
    while (online()) {
        unsigned key = osal_irq_lock();
        bool initialized = restored;
        bool probe = probe_requested;
        osal_irq_restore(key);
        uint64_t clock_ms = uapi_systick_get_ms();
        Trip state = snapshot();
        if (initialized && (clock_ms >= report_at || state.version != previous)) {
            size_t len = mqtt_state(packet, sizeof(packet), login.device, id, connection, &state,
                                    utc_now(), cloud_storage() == STORE_OK);
            if (exchange(ssl, len, 0x40, id))
                return -1;
            previous = state.version;
            report_at = clock_ms + 10000;
            ping_at = clock_ms + 45000;
            if (++id == 0)
                id = 2;
            continue;
        }
        if (probe || clock_ms >= ping_at) {
            packet[0] = 0xc0;
            packet[1] = 0;
            if (exchange(ssl, 2, 0xd0, 0))
                return -1;
            if (probe) {
                key = osal_irq_lock();
                probe_ok = probe_requested;
                probe_requested = false;
                osal_irq_restore(key);
            }
            ping_at = clock_ms + 45000;
        }
        size_t n;
        if (prepare_publish(initialized, id, &n))
            return -1;
        if (n) {
            rc = exchange(ssl, n, 0x40, id);
            if (rc)
                return rc;
            event_pending = false;
            if (++id == 0)
                id = 2;
            continue;
        }
        fd_set reads;
        FD_ZERO(&reads);
        FD_SET(net->fd, &reads);
        struct timeval wait = {.tv_usec = 100000};
        int ready =
            mbedtls_ssl_check_pending(ssl) ? 1 : select(net->fd + 1, &reads, NULL, NULL, &wait);
        if (ready < 0 || (ready && receive_frame(ssl, 0, 0) < 0))
            return -1;
    }
    return -4;
}
#endif

static int session(void)
{
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config conf;
    mbedtls_net_context net;
    mbedtls_x509_crt ca;
    mbedtls_ssl_init(&ssl);
    mbedtls_ssl_config_init(&conf);
    mbedtls_net_init(&net);
    mbedtls_x509_crt_init(&ca);
    const char *stage = "ca";
    int rc = mbedtls_x509_crt_parse_der(&ca, iotda_root, sizeof(iotda_root));
    if (rc)
        goto done;
    stage = "config";
    rc = mbedtls_ssl_config_defaults(&conf, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM,
                                     MBEDTLS_SSL_PRESET_DEFAULT);
    if (rc)
        goto done;
    static const int suites[] = {MBEDTLS_TLS_ECDHE_RSA_WITH_AES_128_GCM_SHA256,
                                 MBEDTLS_TLS_ECDHE_RSA_WITH_AES_256_GCM_SHA384, 0};
    static const uint16_t groups[] = {MBEDTLS_SSL_IANA_TLS_GROUP_SECP256R1, 0};
    mbedtls_ssl_conf_ciphersuites(&conf, suites);
    mbedtls_ssl_conf_groups(&conf, groups);
    mbedtls_ssl_conf_authmode(&conf, MBEDTLS_SSL_VERIFY_REQUIRED);
    mbedtls_ssl_conf_ca_chain(&conf, &ca, NULL);
    mbedtls_ssl_conf_rng(&conf, random_bytes, NULL);
    mbedtls_ssl_conf_read_timeout(&conf, 12000);
    rc = mbedtls_ssl_setup(&ssl, &conf);
    if (rc)
        goto done;
    rc = mbedtls_ssl_set_hostname(&ssl, login.host);
    if (rc)
        goto done;
    stage = "tcp";
    rc = mbedtls_net_connect(&net, login.host, "8883", MBEDTLS_NET_PROTO_TCP);
    if (rc)
        goto done;
    mbedtls_ssl_set_bio(&ssl, &net, mbedtls_net_send, mbedtls_net_recv, mbedtls_net_recv_timeout);
    stage = "tls";
    rc = mbedtls_ssl_handshake(&ssl);
    if (rc) {
        osal_printk("Coldchain: mqtt=verify flags=0x%x\r\n",
                    (unsigned)mbedtls_ssl_get_verify_result(&ssl));
        goto done;
    }
    stage = "connect";
    rc = exchange(&ssl, mqtt_connect_packet(packet, sizeof(packet), &login), 0x20, 0);
    memset(packet, 0, sizeof(packet));
    if (rc)
        goto done;
    osal_printk("Coldchain: mqtt=online boot=%s\r\n", login.boot);
    stage = "publish";
#if COLDCHAIN_DURABLE
    rc = publish_durable(&ssl, &net);
#else
    rc = publish(&ssl);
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

static void hex_encode(char *dst, const uint8_t *src, size_t n)
{
    const char digits[] = "0123456789abcdef";
    for (size_t i = 0; i < n; ++i) {
        dst[2 * i] = digits[src[i] >> 4];
        dst[2 * i + 1] = digits[src[i] & 15];
    }
    dst[2 * n] = 0;
}

static bool synchronize(void)
{
    static const char *const servers[] = {"ntp.aliyun.com", "time1.cloud.tencent.com",
                                          "cn.pool.ntp.org"};
    for (unsigned i = 0; online() && i < sizeof(servers) / sizeof(servers[0]); ++i) {
        uint8_t request[48] = {0x23}, reply[48], boot[8];
        if (random_bytes(NULL, request + 40, 8) || random_bytes(NULL, boot, sizeof(boot)))
            return false;
        mbedtls_net_context net;
        mbedtls_net_init(&net);
        uint64_t epoch = 0;
        if (!mbedtls_net_connect(&net, servers[i], "123", MBEDTLS_NET_PROTO_UDP) &&
            mbedtls_net_send(&net, request, 48) == 48 &&
            mbedtls_net_recv_timeout(&net, reply, 48, 3500) == 48)
            epoch = ntp_epoch(reply, request + 40);
        mbedtls_net_free(&net);
        if (!epoch)
            continue;
        struct timeval tv = {.tv_sec = epoch / 1000, .tv_usec = (epoch % 1000) * 1000};
        if (settimeofday(&tv, NULL))
            return false;
        sync_ms = uapi_systick_get_ms();
        login.epoch_ms = epoch;
#if !COLDCHAIN_DURABLE
        hex_encode(login.boot, boot, sizeof(boot));
#endif
        unsigned key = osal_irq_lock();
        provisioned = true;
        osal_irq_restore(key);
        osal_printk("Coldchain: clock=synced\r\n");
        return true;
    }
    return false;
}

static bool sign_login(void)
{
    time_t seconds = (time_t)((login.epoch_ms + uapi_systick_get_ms() - sync_ms) / 1000);
    struct tm utc;
    uint8_t digest[32];
    if (!gmtime_r(&seconds, &utc) ||
        snprintf(login.hour, sizeof(login.hour), "%04d%02d%02d%02d", utc.tm_year + 1900,
                 utc.tm_mon + 1, utc.tm_mday, utc.tm_hour) != 10)
        return false;
    const mbedtls_md_info_t *sha = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    if (!sha || mbedtls_md_hmac(sha, (const uint8_t *)login.hour, 10, profile.secret,
                                profile.length, digest))
        return false;
    hex_encode(login.password, digest, sizeof(digest));
    return true;
}

static int uplink(void *arg)
{
    (void)arg;
    for (;;) {
        while (!online())
            osal_msleep(200);
        if (autonomous && !provisioned && !synchronize())
            osal_printk("Coldchain: clock=retry\r\n");
        else if (autonomous && !sign_login())
            osal_printk("Coldchain: mqtt=sign_error\r\n");
        else
            session();
        osal_msleep(10000);
    }
    return 0;
}

bool cloud_provision(const char *line, size_t length)
{
    if (!enabled || provisioned || !cloud_decode(line, length, &login))
        return false;
    sync_ms = uapi_systick_get_ms();
    struct timeval now = {.tv_sec = login.epoch_ms / 1000,
                          .tv_usec = (login.epoch_ms % 1000) * 1000};
    if (settimeofday(&now, NULL) != 0 || !osal_kthread_create(uplink, NULL, "Cloud", 16384))
        return false;
    unsigned key = osal_irq_lock();
    provisioned = true;
    osal_irq_restore(key);
    return true;
}

bool cloud_autostart(const CloudProfile *saved)
{
    if (!enabled || provisioned || autonomous)
        return false;
    profile = *saved;
    memcpy(login.device, profile.device, sizeof(login.device));
    memcpy(login.host, profile.host, sizeof(login.host));
#if COLDCHAIN_DURABLE
    uint8_t boot[8];
    if (random_bytes(NULL, boot, sizeof(boot)))
        return false;
    hex_encode(login.boot, boot, sizeof(boot));
#endif
    autonomous = true;
    if (osal_kthread_create(uplink, NULL, "Cloud", 16384)) {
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
