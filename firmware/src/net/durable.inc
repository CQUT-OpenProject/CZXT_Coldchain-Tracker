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

static Trip active;
static Control requested;
static char connection[17];
static bool probe_requested, probe_ok;
static bool restored;
typedef struct {
    Event event;
    char batch[25];
} TaggedEvent;
typedef struct {
    Tick tick;
    char batch[25];
} TaggedTick;

static uint64_t utc_now(void) { return login.epoch_ms + (uapi_systick_get_ms() - sync_ms); }

static Trip snapshot(void)
{
    unsigned key = osal_irq_lock();
    Trip t = active;
    osal_irq_restore(key);
    return t;
}

static void label(char batch[25])
{
    unsigned key = osal_irq_lock();
    Trip t = active;
    bool ready = restored;
    osal_irq_restore(key);
    if (!ready) {
        batch[0] = 0;
        return;
    }
    if (t.batch[0])
        memcpy(batch, t.batch, 25);
    else
        strcpy(batch, "board-diagnostics");
}

static void disconnect_control(void)
{
    unsigned key = osal_irq_lock();
    connection[0] = 0;
    requested.expires = 0;
    probe_requested = probe_ok = false;
    osal_irq_restore(key);
}

static int switch_trip(uint64_t sampled)
{
    unsigned key = osal_irq_lock();
    Control c = requested;
    bool live = linked && connection[0] && c.expires && !strcmp(c.session, connection) &&
                c.next.version == active.version + 1;
    probe_ok = false;
    probe_requested = live;
    osal_irq_restore(key);
    if (!live)
        return 0;
    // 只等待网络任务在封卷后发出的 PINGRESP。采集任务独立运行。
    bool confirmed = false;
    while (uapi_systick_get_ms() - sampled < 650) {
        key = osal_irq_lock();
        confirmed = probe_ok && linked && !strcmp(c.session, connection);
        bool waiting = probe_requested;
        osal_irq_restore(key);
        if (confirmed || !waiting)
            break;
        osal_msleep(10);
    }
    if (!confirmed)
        return 0;
    c.next.effective = utc_now();
    if (c.next.effective >= c.expires)
        return 0;
    int rc = trip_save(&c.next);
    if (rc)
        return rc;
    key = osal_irq_lock();
    active = c.next;
    requested.expires = 0;
    osal_irq_restore(key);
    return 0;
}

void cloud_tick(const Tick *tick)
{
    if (!enabled)
        return;
    TaggedTick copy = {.tick = *tick};
    label(copy.batch);
    if (osal_msg_queue_write_copy(samples, &copy, sizeof(copy), 0))
        osal_printk("Coldchain: journal=dropped seq=%u\r\n", (unsigned)tick->sample.seq);
}
static int restore_journal(void)
{
    Trip initial = {0};
    int rc = volume_open();
    if (rc)
        return rc;
    for (unsigned i = 0; i < LOG_CAPACITY; ++i) {
        rc = volume_load(i, &ring[i].data);
        if (rc == LFS_ERR_NOENT)
            continue;
        if (rc)
            return rc;
        if (strcmp(ring[i].data.device, login.device))
            return LFS_ERR_INVAL;
        transfer(i, READY);
    }

    rc = trip_load(&initial);
    if (rc)
        return rc;
    unsigned irq = osal_irq_lock();
    active = initial;
    restored = true;
    osal_irq_restore(irq);
    return 0;
}

static int journal_task(void *arg)
{
    (void)arg;
    while (1) {
        unsigned key = osal_irq_lock();
        bool ready = provisioned || identity_ready;
        osal_irq_restore(key);
        if (ready)
            break;
        osal_msleep(100);
    }
    unsigned slot = LOG_CAPACITY;
    bool waiting = false;
    int rc = restore_journal();
    if (rc)
        goto fail;
    static Volume current;

    TaggedTick item;
    Tick tick;
    for (;;) {
        unsigned free_slot = LOG_CAPACITY, free_count = 0;
        for (unsigned i = 0; i < LOG_CAPACITY; ++i) {
            if (phase(i) == CONFIRMED) {
                rc = volume_retire(i, &ring[i].data);
                if (rc)
                    goto fail;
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
        if (cloud_storage() != STORE_FULL || free_count >= 2)
            status_update(STORE_OK);
        unsigned size = sizeof(item);
        if (!waiting && osal_msg_queue_read_copy(samples, &item, &size, 0)) {
            status_update(STORE_OK);
            osal_msleep(50);
            continue;
        }
        if (!item.batch[0])
            label(item.batch);
        tick = item.tick;
        Sample *s = &tick.sample;
        waiting = current.count && current.samples[0].seq / 30 != s->seq / 30;
        if (!waiting) {
            if (!current.count) {
                slot = free_slot;
                memcpy(current.batch, item.batch, sizeof(current.batch));
                current.low10 = 20;
                current.high10 = 80;
                memcpy(current.device, login.device, sizeof(current.device));
                memcpy(current.boot, login.boot, sizeof(current.boot));
                volume_id(current.volume, s->seq);
            }
            if (strcmp(current.batch, item.batch)) {
                rc = LFS_ERR_INVAL;
                goto fail;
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
            if (s->seq % 30 != 29) {
                if (s->seq % 10 == 9) {
                    uint64_t begin = uapi_systick_get_ms();
                    rc = volume_checkpoint(slot, &current);
                    if (rc)
                        goto fail;
                    osal_printk("Coldchain: journal=checkpoint samples=%u write_ms=%u\r\n",
                                current.count, (unsigned)(uapi_systick_get_ms() - begin));
                }
                continue;
            }
        }
        uint64_t start = uapi_systick_get_ms();
        // 若丢失了窗口尾部，最后一次快照已经是完整的可恢复短卷。
        if (waiting && current.samples[current.count - 1].seq % 10 == 9)
            rc = volume_finish_checkpoint(slot, &current);
        else
            rc = volume_save(slot, &current);
        if (rc)
            goto fail;
        memcpy(&ring[slot].data, &current, sizeof(current));
        transfer(slot, READY);
        osal_printk("Coldchain: journal=sealed slot=%u samples=%u write_ms=%u\r\n", slot,
                    current.count, (unsigned)(uapi_systick_get_ms() - start));
        if (!waiting && free_count > 1) {
            rc = switch_trip(s->time.uptime_ms);
            if (rc)
                goto fail;
        }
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
    if (!sha || mbedtls_md(sha, data, n, digest))
        return false;
    memcpy(out, "CC1-", 4);
    hex_encode(out + 4, digest, 32);
    return true;
}
static int read_exact(mbedtls_ssl_context *ssl, uint8_t *dst, size_t n)
{
    while (n) {
        int got = mbedtls_ssl_read(ssl, dst, n);
        if (got <= 0)
            return -1;
        dst += got;
        n -= got;
    }
    return 0;
}
static int receive_frame(mbedtls_ssl_context *ssl, unsigned type, unsigned id)
{
    uint8_t h[2], body[1024];
    if (read_exact(ssl, h, 2))
        return -1;
    unsigned n = h[1] & 127;
    if (h[1] & 128) {
        uint8_t hi;
        if (read_exact(ssl, &hi, 1) || !hi || hi > 8)
            return -1;
        n += 128 * hi;
    }
    if (n > sizeof(body) || read_exact(ssl, body, n))
        return -1;
    if (h[0] == 0xd0 && !n && type == 0xd0)
        return 1;
    if (h[0] == 0x30) {
        Control c;
        Trip current = snapshot();
        if (mqtt_control(body, n, login.device, connection, &current, utc_now(), &c)) {
            unsigned key = osal_irq_lock();
            if (linked && health == STORE_OK && active.version == current.version &&
                (!requested.expires ||
                 requested.expires <= login.epoch_ms + uapi_systick_get_ms() - sync_ms)) {
                requested = c;
            }
            osal_irq_restore(key);
            return 0;
        }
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
