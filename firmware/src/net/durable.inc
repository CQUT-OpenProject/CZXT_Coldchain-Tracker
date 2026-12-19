// 持久化构建时由 cloud_task.c 包含；仅日志任务修改文件。
// 所有权通过下方状态转换在写入任务 -> 网络任务 -> 写入任务间流转。
#include "lfs.h"
#include <inttypes.h>
#include <sys/select.h>
typedef enum { EMPTY, READY, CONFIRMED } Phase;
static struct {
    Volume data;
    Phase phase;
    char receipt[69];
    uint64_t retry;
} ring[LOG_CAPACITY];
static bool identity_ready;
static Storage health = STORE_ERROR;
static Phase phase(unsigned i)
{
    unsigned key = osal_irq_lock();
    Phase p = ring[i].phase;
    osal_irq_restore(key);
    return p;
}
static void transfer(unsigned i, Phase p)
{
    unsigned key = osal_irq_lock();
    ring[i].phase = p;
    osal_irq_restore(key);
}
Storage cloud_storage(void)
{
    unsigned key = osal_irq_lock();
    Storage state = health;
    osal_irq_restore(key);
    return state;
}
static void status_update(Storage state)
{
    unsigned key = osal_irq_lock();
    health = state;
    osal_irq_restore(key);
}
static void volume_id(char *out, uint64_t seq)
{
    snprintf(out, 48, "%s-%" PRIu64, login.boot, seq / 30);
}

void cloud_tick(const Tick *tick)
{
    if (!enabled) return;
    Tick copy = *tick;
    if (osal_msg_queue_write_copy(samples, &copy, sizeof(copy), 0))
        osal_printk("Coldchain: journal=dropped seq=%u\r\n", (unsigned)tick->sample.seq);
}
static int journal_task(void *arg)
{
    (void)arg;
    while (1) {
        unsigned key = osal_irq_lock();
        bool ready = provisioned || identity_ready;
        osal_irq_restore(key);
        if (ready) break;
        osal_msleep(100);
    }
    bool waiting = false;
    int rc = volume_open();
    if (rc) goto fail;
    for (unsigned i = 0; i < LOG_CAPACITY; ++i) {
        rc = volume_load(i, &ring[i].data);
        if (rc == LFS_ERR_NOENT) continue;
        if (rc) goto fail;
        if (strcmp(ring[i].data.device, login.device)) {
            rc = LFS_ERR_INVAL;
            goto fail;
        }
        transfer(i, READY);
    }
    static Volume current;
    Tick tick;
    for (;;) {
        unsigned free_slot = LOG_CAPACITY, free_count = 0;
        for (unsigned i = 0; i < LOG_CAPACITY; ++i) {
            if (phase(i) == CONFIRMED) {
                rc = volume_retire(i, &ring[i].data);
                if (rc) goto fail;
                osal_printk("Coldchain: journal=retired slot=%u\r\n", i);
                ring[i].retry = 0;
                ring[i].receipt[0] = 0;
                transfer(i, EMPTY);
            }
            if (phase(i) == EMPTY) {
                free_slot = i;
                ++free_count;
            }
        }
        if (!free_count) {
            status_update(STORE_FULL);
            osal_msleep(100);
            continue;
        }
        // 写满恢复时仅在至少有 2 个空闲槽或待写队列排空后再切回正常，避免积压立即回填导致告警抖动。
        if (cloud_storage() != STORE_FULL || free_count >= 2) status_update(STORE_OK);
        unsigned size = sizeof(tick);
        if (!waiting && osal_msg_queue_read_copy(samples, &tick, &size, 0)) {
            status_update(STORE_OK);
            osal_msleep(50);
            continue;
        }
        Sample *s = &tick.sample;
        waiting = current.count && current.samples[0].seq / 30 != s->seq / 30;
        if (!waiting) {
            if (!current.count) {
                memcpy(current.device, login.device, sizeof(current.device));
                memcpy(current.boot, login.boot, sizeof(current.boot));
                volume_id(current.volume, s->seq);
            }
            unsigned key = osal_irq_lock();
            bool synced = provisioned;
            osal_irq_restore(key);
            if (synced && s->time.uptime_ms >= sync_ms)
                s->time.utc_ms = login.epoch_ms + (s->time.uptime_ms - sync_ms);
            current.samples[current.count++] = *s;
            if (tick.has_event) {
                if (current.events >= 10) {
                    rc = LFS_ERR_FBIG;
                    goto fail;
                }
                tick.event.time = s->time;
                current.alerts[current.events++] = tick.event;
            }
            if (s->seq % 30 != 29) continue;
        }
        uint64_t start = uapi_systick_get_ms();
        rc = volume_save(free_slot, &current);
        if (rc) goto fail;
        memcpy(&ring[free_slot].data, &current, sizeof(current));
        transfer(free_slot, READY);
        osal_printk("Coldchain: journal=sealed slot=%u samples=%u write_ms=%u\r\n", free_slot,
                    current.count, (unsigned)(uapi_systick_get_ms() - start));
        memset(&current, 0, sizeof(current));
    }
fail:
    status_update(STORE_ERROR);
    osal_printk("Coldchain: journal=error rc=%d\r\n", rc);
    return -1;
}
static void hex_encode(char *, const uint8_t *, size_t);
static bool receipt_hash(const uint8_t *data, size_t n, char *out)
{
    uint8_t digest[32];
    const mbedtls_md_info_t *sha = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    if (!sha || mbedtls_md(sha, data, n, digest)) return false;
    memcpy(out, "CC1-", 4);
    hex_encode(out + 4, digest, 32);
    return true;
}
static int read_exact(mbedtls_ssl_context *ssl, uint8_t *dst, size_t n)
{
    while (n) {
        int got = mbedtls_ssl_read(ssl, dst, n);
        if (got <= 0) return -1;
        dst += got;
        n -= got;
    }
    return 0;
}
static int receive_frame(mbedtls_ssl_context *ssl, unsigned type, unsigned id)
{
    uint8_t h[2], body[1024];
    if (read_exact(ssl, h, 2)) return -1;
    unsigned n = h[1] & 127;
    if (h[1] & 128) {
        uint8_t hi;
        if (read_exact(ssl, &hi, 1) || hi > 8) return -1;
        n += 128 * hi;
    }
    if (n > sizeof(body) || read_exact(ssl, body, n)) return -1;
    if (h[0] == 0x30) {
        for (unsigned i = 0; i < LOG_CAPACITY; ++i) {
            if (phase(i) == READY && mqtt_receipt(body, n, login.device, ring[i].receipt)) {
                transfer(i, CONFIRMED);
                break;
            }
        }
        return 0;
    }
    if (h[0] != type || !type || n != (type == 0x90 ? 3u : 2u) || body[0] != id / 256 ||
        body[1] != id % 256 || (type == 0x90 && body[2] != 0))
        return -1;
    return 1;
}
