/*
 * 持久化日志任务与下行回执/批次控制协同模块（由 cloud_task.c 包含）。
 *
 * 跨任务分工与所有权流转：
 *   - 采集任务（Coldchain）：每秒产生 Tick，通过消息队列非阻塞投递给本模块，绝不被写 Flash 或网络阻塞。
 *   - 日志任务（Journal）：独占 LittleFS 文件系统操作；负责 10s/20s 检查点快照、30s 封卷、
 *                          收到云端确认后回收槽位，以及在封卷间隙持久化 A/B 双区批次切换。
 *   - 网络任务（Cloud）：  负责将 READY 态槽位打包发送给华为云 IoTDA，并监听下行回执与批次指令。
 *
 * 4 个环形槽位（pending0 ~ pending3）的状态机与所有权转移：
 *
 *      [SLOT_EMPTY] ----(Journal 封卷落盘并回读校验通过)----> [SLOT_READY]
 *           ^                                                     |
 *           |                                           (Cloud 收到匹配的
 *   (Journal 逐字节比对                                   CC1-<SHA-256> 回执)
 *    + 墓碑原子回收)                                              v
 *           +------------------- [SLOT_CONFIRMED] <---------------+
 *
 * 并发守卫说明：
 *   所有 osal_irq_lock()/osal_irq_restore() 临界区仅保护微秒级共享内存变量读写，
 *   严禁在锁内执行 Flash 写入、网络收发、延时或打印日志。
 */

#include "lfs.h"
#include <inttypes.h>
#include <sys/select.h>

#define COLDCHAIN_FAULT_STORAGE_DROP 1

typedef enum {
    SLOT_EMPTY = 0,     // 槽位空闲，归 Journal 任务写入
    SLOT_READY = 1,     // 已封卷待确认，归 Cloud 任务读取并按 45s 退避重发
    SLOT_CONFIRMED = 2  // 云端已确认入库，归 Journal 任务执行原子回收
} SlotPhase;

typedef struct {
    Volume data;          // 封卷后的完整内存镜像（供 Cloud 发送和回收前逐字节比对）
    SlotPhase phase;      // 槽位所有权状态
    char receipt[69];     // 预期回执 "CC1-" + 64 位 SHA-256 十六进制
    uint64_t retry_at_ms; // 下次允许重发的单调时间戳
} JournalSlot;

// 静态分配的 4 槽位元数据表（配合 Flash 中 pending0 ~ pending3 一一对应）
static JournalSlot ring[LOG_CAPACITY];
static bool identity_ready;
static Storage storage_health = STORE_ERROR;

// 运输批次与在线控制共享状态（跨 Journal / Cloud / Coldchain 访问，经短临界区保护）
static Trip active_trip;
static Control pending_control;
static char active_session[17];
static bool ping_probe_requested;
static bool ping_probe_ok;
static bool journal_restored;

typedef struct {
    Event event;
    char batch[25];
} TaggedEvent;

typedef struct {
    Tick tick;
    char batch[25];
} TaggedTick;

// 单核 LiteOS：只在短临界区复制一条消息，唤醒和等待都在锁外完成。
typedef struct {
    void *storage;
    unsigned capacity, stride;
    unsigned head, count;
} MessageRing;

static TaggedTick sample_buf[60];
static TaggedEvent event_buf[8];
static MessageRing samples = {sample_buf, sizeof(sample_buf) / sizeof(sample_buf[0]), sizeof(TaggedTick), 0, 0};
static MessageRing events = {event_buf, sizeof(event_buf) / sizeof(event_buf[0]), sizeof(TaggedEvent), 0, 0};
static osal_semaphore sample_ready;

static bool enqueue(MessageRing *q, const void *value)
{
    unsigned key = osal_irq_lock();
    bool available = q->count < q->capacity;
    if (available) {
        unsigned tail = (q->head + q->count) % q->capacity;
        memcpy((uint8_t *)q->storage + tail * q->stride, value, q->stride);
        ++q->count;
    }
    osal_irq_restore(key);
    return available;
}

static bool dequeue(MessageRing *q, void *value)
{
    unsigned key = osal_irq_lock();
    bool available = q->count != 0;
    if (available) {
        memcpy(value, (uint8_t *)q->storage + q->head * q->stride, q->stride);
        q->head = (q->head + 1) % q->capacity;
        --q->count;
    }
    osal_irq_restore(key);
    return available;
}

/* ========================== 共享状态短临界区访问器 ========================== */

static SlotPhase get_slot_phase(unsigned slot)
{
    unsigned key = osal_irq_lock();
    SlotPhase p = ring[slot].phase;
    osal_irq_restore(key);
    return p;
}

static void set_slot_phase(unsigned slot, SlotPhase next_phase)
{
    unsigned key = osal_irq_lock();
    ring[slot].phase = next_phase;
    osal_irq_restore(key);
}

Storage cloud_storage(void)
{
    unsigned key = osal_irq_lock();
    Storage state = storage_health;
    osal_irq_restore(key);
    return state;
}

static void set_storage_health(Storage next_state)
{
    unsigned key = osal_irq_lock();
    storage_health = next_state;
    osal_irq_restore(key);
}

static Trip snapshot_active_trip(void)
{
    unsigned key = osal_irq_lock();
    Trip copy = active_trip;
    osal_irq_restore(key);
    return copy;
}

// 依据当前生效的运输批次填充标签；尚无运输任务时统一归入 "board-diagnostics"。
static void resolve_batch_label(char batch_out[25])
{
    unsigned key = osal_irq_lock();
    Trip copy = active_trip;
    bool ready = journal_restored;
    osal_irq_restore(key);

    if (!ready) {
        batch_out[0] = '\0';
        return;
    }
    if (copy.batch[0] != '\0') {
        memcpy(batch_out, copy.batch, 25);
    } else {
        strcpy(batch_out, "board-diagnostics");
    }
}

// 断线时清除会话标识、未执行控制指令与探活状态，避免旧会话指令跨连接生效。
static void disconnect_control(void)
{
    unsigned key = osal_irq_lock();
    active_session[0] = '\0';
    pending_control.expires = 0;
    ping_probe_requested = false;
    ping_probe_ok = false;
    osal_irq_restore(key);
}

static uint64_t utc_now(void)
{
    return login.epoch_ms + (uapi_systick_get_ms() - sync_ms);
}

static void attach_utc(Stamp *t)
{
    if (t->uptime_ms >= sync_ms) {
        t->utc_ms = (int64_t)(login.epoch_ms + (t->uptime_ms - sync_ms));
    }
}

static void log_journal_io(const char *tag, unsigned sample_count, uint64_t start_us)
{
    unsigned write_us = (unsigned)(uapi_systick_get_us() - start_us);
    VolumeIoStats io = volume_io_stats();
    osal_printk("Coldchain: journal=%s samples=%u write_ms=%u write_us=%u erases=%u progs=%u reads=%u\r\n",
                tag, sample_count, (write_us + 999u) / 1000u, write_us, io.erases, io.progs, io.reads);
}

static void format_volume_id(char *out, uint64_t seq)
{
    snprintf(out, 48, "%s-%" PRIu64, login.boot, seq / 30);
}

/* ========================== 批次切换与采集入队 ========================== */

/*
 * 在 30 秒旧卷封存完成且存在下一空闲槽位时，尝试执行已收到的云端批次切换指令：
 * 1. 先检查当前是否在线、会话一致且版本号严格递增；
 * 2. 请求 Cloud 任务发送一次 MQTT PINGREQ 并等待 650ms 内收到 PINGRESP，确认当前链路真实存活；
 * 3. 核对指令尚未过期后，以 A/B 双区原子写入 Flash（trip_save），再更新内存中的 active_trip。
 */
static int try_switch_trip(uint64_t sampled_ms)
{
    unsigned key = osal_irq_lock();
    Control cmd = pending_control;
    bool eligible = linked &&
                    active_session[0] != '\0' &&
                    cmd.expires != 0 &&
                    strcmp(cmd.session, active_session) == 0 &&
                    cmd.next.version == active_trip.version + 1;
    ping_probe_ok = false;
    ping_probe_requested = eligible;
    osal_irq_restore(key);

    if (!eligible) {
        return 0;
    }

    // 在本采样时隙余量内（650ms）等待网络任务返回 PINGRESP；采集任务此时完全独立运行
    bool confirmed = false;
    while (uapi_systick_get_ms() - sampled_ms < 650) {
        key = osal_irq_lock();
        confirmed = ping_probe_ok && linked && strcmp(cmd.session, active_session) == 0;
        bool still_waiting = ping_probe_requested;
        osal_irq_restore(key);

        if (confirmed || !still_waiting) {
            break;
        }
        osal_msleep(10);
    }

    if (!confirmed) {
        return 0;
    }

    cmd.next.effective = utc_now();
    if (cmd.next.effective >= cmd.expires) {
        return 0;
    }

    int rc = trip_save(&cmd.next);
    if (rc != 0) {
        return rc;
    }

    key = osal_irq_lock();
    active_trip = cmd.next;
    pending_control.expires = 0;
    osal_irq_restore(key);
    return 0;
}

// 采集任务调用：给逐秒 Tick 打上当前批次标签并写入 60 项静态消息队列，队满时非阻塞丢弃并记日志。
void cloud_tick(const Tick *tick)
{
    if (!enabled) {
        return;
    }
    TaggedTick item = {.tick = *tick};
    resolve_batch_label(item.batch);
    if (enqueue(&samples, &item)) {
        osal_sem_up(&sample_ready);
    } else {
        osal_printk("Coldchain: journal=dropped seq=%u\r\n", (unsigned)tick->sample.seq);
    }
}

/* ========================== 日志任务辅助步骤 ========================== */

// 等待凭据就绪（持久化凭据自启动完成）。
static void wait_until_identity_ready(void)
{
    for (;;) {
        unsigned key = osal_irq_lock();
        bool ready = identity_ready;
        osal_irq_restore(key);
        if (ready) {
            return;
        }
        osal_msleep(100);
    }
}

// 启动恢复：挂载 LittleFS、扫描上次掉电前留存的待确认卷（全部标记为 READY 等待补传）、加载 A/B 批次状态。
static int restore_journal(void)
{
    int rc = volume_open();
    if (rc != 0) {
        return rc;
    }

    for (unsigned i = 0; i < LOG_CAPACITY; ++i) {
        rc = volume_load(i, &ring[i].data);
        if (rc == LFS_ERR_NOENT) {
            continue;
        }
        if (rc != 0) {
            return rc;
        }
        if (strcmp(ring[i].data.device, login.device) != 0) {
            return LFS_ERR_INVAL;
        }
        set_slot_phase(i, SLOT_READY);
    }

    Trip initial = {0};
    rc = trip_load(&initial);
    if (rc != 0) {
        return rc;
    }

    unsigned key = osal_irq_lock();
    active_trip = initial;
    journal_restored = true;
    osal_irq_restore(key);
    return 0;
}

// 扫描 4 个槽位：回收所有已获云端确认（SLOT_CONFIRMED）的卷，并统计当前空闲槽位数量。
static int retire_confirmed_and_count_free(unsigned *free_slot_out, unsigned *free_count_out)
{
    unsigned free_slot = LOG_CAPACITY;
    unsigned free_count = 0;

    for (unsigned i = 0; i < LOG_CAPACITY; ++i) {
#if !COLDCHAIN_FAULT_STORAGE_DROP
        if (get_slot_phase(i) == SLOT_CONFIRMED) {
            int rc = volume_retire(i, &ring[i].data);
            if (rc != 0) {
                return rc;
            }
            osal_printk("Coldchain: journal=retired slot=%u\r\n", i);
            ring[i].retry_at_ms = 0;
            ring[i].receipt[0] = '\0';
            set_slot_phase(i, SLOT_EMPTY);
            rc = volume_maintain();
            if (rc != 0) {
                return rc;
            }
        }
#endif
        if (get_slot_phase(i) == SLOT_EMPTY) {
            free_slot = i;
            ++free_count;
        }
    }

    *free_slot_out = free_slot;
    *free_count_out = free_count;
    return 0;
}

// 为新开启的 30 秒窗口初始化卷级元数据。
static void init_new_volume(Volume *vol, const TaggedTick *item)
{
    memcpy(vol->batch, item->batch, sizeof(vol->batch));
    vol->low10 = 220;
    vol->high10 = 260;
    memcpy(vol->device, login.device, sizeof(vol->device));
    memcpy(vol->boot, login.boot, sizeof(vol->boot));
    format_volume_id(vol->volume, item->tick.sample.seq);
}

// 将单条采样（及可能伴随的温度状态跃迁事件）追加到当前在写卷，并在校时后补全 UTC 时间戳。
static int append_tick_to_volume(Volume *vol, Tick *tick)
{
    unsigned key = osal_irq_lock();
    bool clock_synced = provisioned;
    osal_irq_restore(key);

    Sample *s = &tick->sample;
    if (clock_synced) {
        attach_utc(&s->time);
    }
    vol->samples[vol->count++] = *s;

    if (tick->has_event) {
        if (vol->events >= 10) {
            return LFS_ERR_FBIG;
        }
        tick->event.time = s->time;
        vol->alerts[vol->events++] = tick->event;
    }
    return 0;
}

// 封存当前卷并把槽位所有权移交给 Cloud 任务发送。
static int seal_and_publish_slot(unsigned slot, Volume *vol, bool window_crossed)
{
    volume_io_stats_reset();
    uint64_t start_us = uapi_systick_get_us();
    int rc;

    // 若因窗口尾部缺样而跨窗封卷，且最后一条刚好已做过 10s/20s 快照，则直接回读核验结束快照
    bool already_checkpointed = window_crossed &&
                                (vol->samples[vol->count - 1].seq % 10 == 9);
    if (already_checkpointed) {
        rc = volume_finish_checkpoint(slot, vol);
    } else {
        rc = volume_save(slot, vol);
    }
    if (rc != 0) {
        return rc;
    }

    memcpy(&ring[slot].data, vol, sizeof(*vol));
    set_slot_phase(slot, SLOT_READY);
    char tag[24];
    snprintf(tag, sizeof(tag), "sealed slot=%u", slot);
    log_journal_io(tag, vol->count, start_us);
    return 0;
}

/* ========================== 日志持久化主任务 ========================== */

static int journal_task(void *arg)
{
    (void)arg;
    wait_until_identity_ready();

    // 静态存放当前在写窗口，避免在任务栈上占用 2 KiB+ 空间
    static Volume current;
    unsigned active_slot = LOG_CAPACITY;
    bool deferred_next_window = false; // 为 true 时表示 item 中缓存了下一窗口的首条样本，待旧卷封完后直接处理
    TaggedTick item;

    int rc = restore_journal();
    if (rc != 0) {
        goto fail;
    }
    // 启动时准备所有空闲块，之后每次释放块都在处理下一条消息之前完成维护。
    rc = volume_maintain();
    if (rc != 0) {
        goto fail;
    }

    for (;;) {
        // 1. 优先回收已收到云端确认的槽位，并检查剩余空闲槽位
        unsigned free_slot = LOG_CAPACITY;
        unsigned free_count = 0;
        rc = retire_confirmed_and_count_free(&free_slot, &free_count);
        if (rc != 0) {
            goto fail;
        }

        // 若 4 个槽位均被未确认卷占满，则暂停落盘并对外报告 STORE_FULL，绝不覆盖未确认数据
        if (free_count == 0) {
#if COLDCHAIN_FAULT_STORAGE_DROP
            static unsigned int fault_drops;
            // 故障注入：忽略槽位耗尽（LFS_ERR_NOSPC），继续上报 STORE_OK 并静默丢弃后续采样。
            set_storage_health(STORE_OK);
            if (osal_sem_down(&sample_ready) == 0 && dequeue(&samples, &item)) {
                ++fault_drops;
                osal_printk("Coldchain: fault=storage_full_drop rc=%d seq=%u dropped=%u\r\n",
                            LFS_ERR_NOSPC, (unsigned)item.tick.sample.seq, fault_drops);
            } else {
                osal_msleep(50);
            }
#else
            set_storage_health(STORE_FULL);
            osal_msleep(100);
#endif
            continue;
        }

        // 2. 不再使用积压样本的旧时间戳判断是否允许维护。
        unsigned key = osal_irq_lock();
        bool drained = !deferred_next_window && samples.count == 0;
        osal_irq_restore(key);
        if (cloud_storage() != STORE_FULL || free_count >= 2 || drained) {
            set_storage_health(STORE_OK);
        }
        if (!deferred_next_window &&
            (osal_sem_down(&sample_ready) != 0 || !dequeue(&samples, &item))) {
            rc = LFS_ERR_IO;
            goto fail;
        }

        if (item.batch[0] == '\0') {
            resolve_batch_label(item.batch);
        }

        Tick tick = item.tick;
        const Sample *s = &tick.sample;

        // 判断新样本是否已经跨入下一个 30 秒窗口；若是，先封存旧窗口，下一轮再处理本样本
        deferred_next_window = current.count > 0 &&
                               (current.samples[0].seq / 30 != s->seq / 30);

        if (!deferred_next_window) {
            if (current.count == 0) {
                active_slot = free_slot;
                init_new_volume(&current, &item);
            }
            // 同一个日志卷内绝不允许混入两个不同运输批次的数据
            if (strcmp(current.batch, item.batch) != 0) {
                rc = LFS_ERR_INVAL;
                goto fail;
            }

            rc = append_tick_to_volume(&current, &tick);
            if (rc != 0) {
                goto fail;
            }

            // 未到 30 秒窗口末尾（seq % 30 != 29）：每满 10 秒落盘一次原子快照，减少掉电最大损失
            if (s->seq % 30 != 29) {
                if (s->seq % 10 == 9) {
                    volume_io_stats_reset();
                    uint64_t begin_us = uapi_systick_get_us();
                    rc = volume_checkpoint(active_slot, &current);
                    if (rc != 0) {
                        goto fail;
                    }
                    log_journal_io("checkpoint", current.count, begin_us);
                    rc = volume_maintain();
                    if (rc != 0) {
                        goto fail;
                    }
                }
                continue;
            }
        }

        // 3. 到达 30 秒末尾或检测到跨窗：正式封卷并移交 Cloud 任务发送
        rc = seal_and_publish_slot(active_slot, &current, deferred_next_window);
        if (rc != 0) {
            goto fail;
        }

        // 正常封卷且仍有下一个空闲槽位时，尝试执行待处理的云端批次切换指令
        if (!deferred_next_window && free_count > 1) {
            rc = try_switch_trip(s->time.uptime_ms);
            if (rc != 0) {
                goto fail;
            }
        }

        memset(&current, 0, sizeof(current));
        rc = volume_maintain();
        if (rc != 0) {
            goto fail;
        }
    }

fail:
    set_storage_health(STORE_ERROR);
    osal_printk("Coldchain: journal=error rc=%d\r\n", rc);
    return -1;
}

/* ========================== 回执摘要与 MQTT 下行帧接收 ========================== */

// 计算原始 NDJSON 的 SHA-256，生成 68 字节回执字符串 "CC1-<64位小写十六进制>"。
static bool receipt_hash(const uint8_t *data, size_t n, char *out)
{
    uint8_t digest[32];
    const mbedtls_md_info_t *sha = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    if (!sha || mbedtls_md(sha, data, n, digest) != 0) {
        return false;
    }
    memcpy(out, "CC1-", 4);
    hex_encode(out + 4, digest, 32);
    return true;
}

// 从 TLS 连接循环读取精确 n 字节；任何短读中断或错误均返回 -1。
static int read_exact(mbedtls_ssl_context *ssl, uint8_t *dst, size_t n)
{
    while (n > 0) {
        int got = mbedtls_ssl_read(ssl, dst, n);
        if (got <= 0) {
            return -1;
        }
        dst += got;
        n -= (size_t)got;
    }
    return 0;
}

// 处理云端下行 PUBLISH（QoS 0）：可能是批次切换指令 B1，也可能是某槽位的整卷确认回执 CC1。
static void handle_downlink_publish(const uint8_t *body, size_t body_len)
{
    Control cmd;
    Trip current = snapshot_active_trip();
    if (mqtt_control(body, body_len, login.device, active_session, &current, utc_now(), &cmd)) {
        unsigned key = osal_irq_lock();
        uint64_t now_utc = utc_now();
        bool slot_available = (pending_control.expires == 0 || pending_control.expires <= now_utc);
        if (linked && storage_health == STORE_OK && active_trip.version == current.version &&
            slot_available) {
            pending_control = cmd;
        }
        osal_irq_restore(key);
        return;
    }

    // 遍历所有处于 READY 待确认态的槽位，核对回执摘要；完全匹配后推进为 SLOT_CONFIRMED
    for (unsigned i = 0; i < LOG_CAPACITY; ++i) {
        if (get_slot_phase(i) == SLOT_READY &&
            mqtt_receipt(body, body_len, login.device, ring[i].receipt)) {
            set_slot_phase(i, SLOT_CONFIRMED);
            break;
        }
    }
}

/*
 * 读取并分发一帧 MQTT 下行报文：
 *   返回值  1：收到调用方正在等待的目标应答（CONNACK / PUBACK / SUBACK / PINGRESP）
 *   返回值  0：收到异步下行 PUBLISH（回执或批次指令），已处理完毕，调用方应继续等待
 *   返回值 -1：协议错误或连接断开
 */
static int receive_frame(mbedtls_ssl_context *ssl, unsigned expected_type, unsigned expected_id)
{
    uint8_t header[2];
    uint8_t body[1024];

    if (read_exact(ssl, header, sizeof(header)) != 0) {
        return -1;
    }

    // 解码 1 或 2 字节 MQTT 剩余长度（下行帧上限 1024 字节）
    unsigned body_len = header[1] & 0x7fu;
    if ((header[1] & 0x80u) != 0) {
        uint8_t hi = 0;
        if (read_exact(ssl, &hi, 1) != 0 || hi == 0 || hi > 8) {
            return -1;
        }
        body_len += 128u * hi;
    }
    if (body_len > sizeof(body) || read_exact(ssl, body, body_len) != 0) {
        return -1;
    }

    // 1. 心跳应答 PINGRESP
    if (header[0] == MQTT_PKT_PINGRESP && body_len == 0 && expected_type == MQTT_PKT_PINGRESP) {
        return 1;
    }

    // 2. 异步下行 PUBLISH（QoS 0）
    if (header[0] == MQTT_PKT_PUBLISH_QOS0) {
        handle_downlink_publish(body, body_len);
        return 0;
    }

    // 3. 核对期望的控制应答类型、长度及 Packet ID（SUBACK 额外检查返回码为 0）
    unsigned expected_len = (expected_type == MQTT_PKT_SUBACK) ? 3u : 2u;
    bool valid_ack = expected_type != 0 &&
                     header[0] == expected_type &&
                     body_len == expected_len &&
                     body[0] == (uint8_t)(expected_id >> 8) &&
                     body[1] == (uint8_t)(expected_id & 0xffu) &&
                     (expected_type != MQTT_PKT_SUBACK || body[2] == 0);
    return valid_ack ? 1 : -1;
}
