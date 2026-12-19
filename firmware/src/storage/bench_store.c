#include "bench_store.h"
#include "flash_probe.h"
#include "tracker_log.h"
#include "sfc.h"
#include "osal_debug.h"
#include <string.h>

#define BLOCK_SIZE 4096u
#define BLOCK_COUNT (USER_SIZE / BLOCK_SIZE)
#define FILE_NAME "bench.ndjson"

static bool valid(lfs_block_t block, lfs_off_t off, lfs_size_t n)
{
    return block < BLOCK_COUNT && off < BLOCK_SIZE && n && n <= BLOCK_SIZE - off;
}

static int io_result(errcode_t rc, unsigned addr)
{
    if (rc == ERRCODE_SUCC)
        return 0;
    osal_printk("Coldchain: flash_io offset=0x%x rc=0x%x\r\n", addr, (unsigned)rc);
    return LFS_ERR_IO;
}

static int read_block(const struct lfs_config *c, lfs_block_t block, lfs_off_t off, void *buf,
                      lfs_size_t n)
{
    (void)c;
    if (!valid(block, off, n))
        return LFS_ERR_INVAL;
    unsigned addr = USER_OFFSET + block * BLOCK_SIZE + off;
    return io_result(uapi_sfc_reg_read(addr, buf, n), addr);
}

static int program(const struct lfs_config *c, lfs_block_t block, lfs_off_t off, const void *buf,
                   lfs_size_t n)
{
    if (!c->context || !valid(block, off, n))
        return LFS_ERR_INVAL;
    unsigned addr = USER_OFFSET + block * BLOCK_SIZE + off;
    return io_result(uapi_sfc_reg_write(addr, (uint8_t *)buf, n), addr);
}

static int erase(const struct lfs_config *c, lfs_block_t block)
{
    if (!c->context || block >= BLOCK_COUNT)
        return LFS_ERR_INVAL;
    unsigned addr = USER_OFFSET + block * BLOCK_SIZE;
    return io_result(uapi_sfc_reg_erase(addr, BLOCK_SIZE), addr);
}

static int sync_flash(const struct lfs_config *c)
{
    (void)c;
    return 0; // SFC 寄存器操作同步完成。
}

static int create_batch(lfs_t *fs, const char *name, const Config *config, const Window *w,
                        uint32_t generation)
{
    char line[768];
    uint32_t crc = UINT32_MAX;
    size_t bytes = 0;
    for (size_t i = 0; i < w->count; ++i) {
        size_t n = sample_json(config, &w->ticks[i].sample, line, sizeof(line));
        if (!n)
            return LFS_ERR_INVAL;
        line[n] = '\n';
        bytes += n + 1;
        if (bytes > BLOCK_SIZE)
            return LFS_ERR_FBIG;
        crc = lfs_crc(crc, line, n + 1);
    }
    // 将预期校验值与文件数据一并原子提交。
    struct lfs_attr attrs[] = {{.type = 1, .buffer = &crc, .size = sizeof(crc)},
                               {.type = 2, .buffer = &generation, .size = sizeof(generation)}};
    struct lfs_file_config fc = {.attrs = attrs, .attr_count = 2};
    lfs_file_t file;
    int rc = lfs_file_opencfg(fs, &file, name, LFS_O_WRONLY | LFS_O_CREAT | LFS_O_EXCL, &fc);
    if (rc)
        return rc;
    rc = log_window(fs, &file, config, w, line, sizeof(line));
    int close_rc = lfs_file_close(fs, &file);
    return rc ? rc : close_rc;
}

static int verify_batch(lfs_t *fs, const char *name, BenchReport *report)
{
    uint32_t expected = 0;
    int rc = lfs_getattr(fs, name, 1, &expected, sizeof(expected));
    if (rc < 0)
        return rc;
    if (rc != sizeof(expected))
        return LFS_ERR_CORRUPT;
    lfs_file_t file;
    rc = lfs_file_open(fs, &file, name, LFS_O_RDONLY);
    if (rc)
        return rc;
    unsigned lines = 0;
    BenchReport result = {.crc = UINT32_MAX};
    for (;;) {
        uint8_t buf[256];
        rc = lfs_file_read(fs, &file, buf, sizeof(buf));
        if (rc <= 0)
            break;
        result.crc = lfs_crc(result.crc, buf, rc);
        result.bytes += rc;
        for (int i = 0; i < rc; ++i)
            lines += buf[i] == '\n';
    }
    int close_rc = lfs_file_close(fs, &file);
    if (rc < 0)
        return rc;
    if (close_rc)
        return close_rc;
    if (lines != 10 || result.crc != expected)
        return LFS_ERR_CORRUPT;
    *report = result;
    return 0;
}

static const struct lfs_config geometry = {.read = read_block,
                                           .prog = program,
                                           .erase = erase,
                                           .sync = sync_flash,
                                           .read_size = 16,
                                           .prog_size = 16,
                                           .block_size = BLOCK_SIZE,
                                           .block_count = BLOCK_COUNT,
                                           .cache_size = 256,
                                           .lookahead_size = 8,
                                           .block_cycles = 100};

int bench_store(const Config *config, const Window *window, BenchReport *report)
{
    struct lfs_config cfg = geometry;
    lfs_t fs;
    const char *state = flash_probe();
    if (window) {
        if (strcmp(state, "blank") != 0 || window->count != 10)
            return LFS_ERR_INVAL;
        for (size_t i = 0; i < 10; ++i) {
            if (window->ticks[i].sample.seq != i * TRACKER_SAMPLE_SECONDS ||
                window->ticks[i].has_event)
                return LFS_ERR_INVAL;
        }
        cfg.context = &fs; // 仅在首次初始化空白分区时允许写入。
        int rc = lfs_format(&fs, &cfg);
        if (rc)
            return rc;
        rc = lfs_mount(&fs, &cfg);
        if (rc)
            return rc;
        rc = create_batch(&fs, FILE_NAME, config, window, 0);
        int unmount_rc = lfs_unmount(&fs);
        if (rc)
            return rc;
        if (unmount_rc)
            return unmount_rc;
        cfg.context = NULL;
    } else if (strcmp(state, "nonblank") != 0) {
        return LFS_ERR_INVAL;
    }
    int rc = lfs_mount(&fs, &cfg);
    if (rc)
        return rc;
    rc = verify_batch(&fs, FILE_NAME, report);
    int unmount_rc = lfs_unmount(&fs);
    return rc ? rc : unmount_rc;
}

static const char *const names[LOG_CAPACITY] = {"batch1.ndjson", "batch2.ndjson", "batch3.ndjson",
                                                "batch4.ndjson"};

static int scan(lfs_t *fs, BatchLog *log)
{
    BenchReport original;
    int rc = verify_batch(fs, FILE_NAME, &original);
    if (rc)
        return rc;
    *log = (BatchLog){0};
    uint32_t oldest = UINT32_MAX;
    for (unsigned i = 0; i < LOG_CAPACITY; ++i) {
        struct lfs_info info;
        rc = lfs_stat(fs, names[i], &info);
        if (rc == LFS_ERR_NOENT)
            continue;
        if (rc)
            return rc;
        if (log->count != i || info.type != LFS_TYPE_REG)
            return LFS_ERR_CORRUPT;
        rc = verify_batch(fs, names[i], &log->files[i]);
        if (rc)
            return rc;
        uint32_t gen;
        rc = lfs_getattr(fs, names[i], 2, &gen, sizeof(gen));
        if (rc < 0)
            return rc;
        if (rc != sizeof(gen))
            return LFS_ERR_CORRUPT;
        if (!gen || (gen - 1) % LOG_CAPACITY != i)
            return LFS_ERR_CORRUPT;
        if (gen > log->generation)
            log->generation = gen;
        if (gen < oldest)
            oldest = gen;
        ++log->count;
    }
    if (log->count &&
        (log->generation - oldest != log->count - 1 || (log->count < LOG_CAPACITY && oldest != 1)))
        return LFS_ERR_CORRUPT;
    lfs_ssize_t used = lfs_fs_size(fs);
    if (used < 0)
        return used;
    if ((unsigned)used > BLOCK_COUNT)
        return LFS_ERR_CORRUPT;
    log->free_blocks = BLOCK_COUNT - (unsigned)used;
    return 0;
}

int bench_batches(BatchLog *log, const Config *config, const Window *window)
{
    if (strcmp(flash_probe(), "nonblank") != 0)
        return LFS_ERR_INVAL;
    struct lfs_config cfg = geometry;
    lfs_t fs;
    int rc = lfs_mount(&fs, &cfg);
    if (rc)
        return rc;
    BatchLog current;
    rc = scan(&fs, &current);
    if (!rc && window) {
        if (current.generation == UINT32_MAX || current.generation != log->generation ||
            current.count != log->count || window->count != 10 ||
            window->first_seq % (10 * TRACKER_SAMPLE_SECONDS) != 0)
            rc = LFS_ERR_INVAL;
        for (size_t i = 0; !rc && i < 10; ++i) {
            if (window->ticks[i].sample.seq !=
                    window->first_seq + i * TRACKER_SAMPLE_SECONDS ||
                window->ticks[i].has_event)
                rc = LFS_ERR_INVAL;
        }
        if (!rc) {
            unsigned index = current.generation % LOG_CAPACITY;
            Config batch = *config;
            char volume[] = "batch1";
            volume[5] += index;
            batch.volume = volume;
            cfg.context = &fs;
            // 若在重命名前复位，旧循环日志保持完整。
            const char *temp = "bench-next.tmp";
            rc = lfs_remove(&fs, temp);
            if (rc == LFS_ERR_NOENT)
                rc = 0;
            if (!rc)
                rc = create_batch(&fs, temp, &batch, window, current.generation + 1);
            BenchReport check;
            if (!rc)
                rc = verify_batch(&fs, temp, &check);
            if (!rc)
                rc = lfs_rename(&fs, temp, names[index]);
            cfg.context = NULL;
        }
    }
    int end = lfs_unmount(&fs);
    if (rc)
        return rc;
    if (end)
        return end;
    if (window) {
        uint32_t expected = current.generation + 1;
        rc = lfs_mount(&fs, &cfg);
        if (rc)
            return rc;
        rc = scan(&fs, &current);
        end = lfs_unmount(&fs);
        if (rc)
            return rc;
        if (end)
            return end;
        if (current.generation != expected)
            return LFS_ERR_CORRUPT;
    }
    *log = current;
    return 0;
}

_Static_assert(sizeof(Volume) <= BLOCK_SIZE, "volume exceeds flash block");
static lfs_t journal;
static struct lfs_config journal_cfg;
static bool mounted;
static int writing = -1;
static const char *const slots[] = {"pending0", "pending1", "pending2", "pending3"};

int volume_close(void)
{
    if (!mounted)
        return LFS_ERR_INVAL;
    mounted = false;
    return lfs_unmount(&journal);
}

int volume_open(void)
{
    if (mounted || strcmp(flash_probe(), "nonblank"))
        return LFS_ERR_INVAL;
    journal_cfg = geometry;
    int rc = lfs_mount(&journal, &journal_cfg);
    if (rc)
        return rc;
    mounted = true;
    writing = -1;
    BenchReport original;
    rc = verify_batch(&journal, FILE_NAME, &original);
    if (!rc) {
        journal_cfg.context = &journal;
        // 仅在收到已校验的整卷确认后才允许将待确认文件重命名为此墓碑文件。
        rc = lfs_remove(&journal, "confirmed");
        if (rc == LFS_ERR_NOENT)
            rc = 0;
    }
    if (rc)
        volume_close();
    return rc;
}

// V1 固定小端布局，不使用编译器结构体对齐或枚举宽度。
static uint8_t wire[2048];
static Volume check_volume;
static uint64_t number(uint8_t **cursor, unsigned width, bool write, uint64_t value)
{
    uint64_t result = 0;
    for (unsigned i = 0; i < width; ++i) {
        if (write)
            **cursor = (uint8_t)(value >> (8 * i));
        result |= (uint64_t)**cursor << (8 * i);
        ++*cursor;
    }
    return result;
}

static void bytes(uint8_t **cursor, char *s, size_t size, bool write)
{
    if (write)
        memcpy(*cursor, s, size);
    else
        memcpy(s, *cursor, size);
    *cursor += size;
}

static size_t codec(Volume *v, bool write)
{
    uint8_t *p = wire + 6;
    bytes(&p, v->device, 65, write);
    bytes(&p, v->boot, 17, write);
    bytes(&p, v->volume, 48, write);
    bytes(&p, v->batch, 25, write);
#define FIELD(x, n)                                                                                \
    do {                                                                                           \
        uint64_t raw = number(&p, n, write, (uint64_t)(x));                                        \
        if (!write)                                                                                \
            (x) = raw;                                                                             \
    } while (0)
    FIELD(v->low10, 4);
    FIELD(v->high10, 4);
    FIELD(v->count, 1);
    FIELD(v->events, 1);
    if (!v->count || v->count > 30 || v->events > 10 || v->device[64] || v->boot[16] ||
        v->volume[47] || v->batch[24] || !v->batch[0] || v->low10 >= v->high10)
        return 0;
    for (unsigned i = 0; i < v->count; i++) {
        Sample *s = &v->samples[i];
        FIELD(s->time.uptime_ms, 8);
        FIELD(s->time.utc_ms, 8);
        FIELD(s->seq, 8);
        FIELD(s->reading, 1);
        FIELD(s->temp10, 4);
        FIELD(s->alarm, 1);
        FIELD(s->door, 1);
        FIELD(s->storage, 1);
        if (s->reading > TEMP_VALID || s->alarm > ALARM_HIGH || s->door > DOOR_CLOSED ||
            s->storage > STORE_ERROR)
            return 0;
    }
    for (unsigned i = 0; i < v->events; i++) {
        Event *e = &v->alerts[i];
        FIELD(e->time.uptime_ms, 8);
        FIELD(e->time.utc_ms, 8);
        FIELD(e->seq, 8);
        FIELD(e->sample_seq, 8);
        FIELD(e->kind, 1);
        FIELD(e->temp10, 4);
        if (e->kind > DISK_RECOVERED)
            return 0;
    }
#undef FIELD
    return (size_t)(p - wire) + 4;
}
_Static_assert(171 + 30 * 32 + 10 * 37 + 4 <= sizeof(wire), "wire capacity");

static bool envelope(size_t n, bool write)
{
    if (n < 10 || n > sizeof(wire))
        return false;
    uint8_t *p = wire;
    if (number(&p, 4, write, 0x01314343) != 0x01314343 || number(&p, 2, write, n) != n)
        return false;
    uint32_t crc = lfs_crc(UINT32_MAX, wire, n - 4);
    p = wire + n - 4;
    return number(&p, 4, write, crc) == crc;
}

int volume_load(unsigned slot, Volume *out)
{
    if (!mounted || slot >= LOG_CAPACITY)
        return LFS_ERR_INVAL;
    lfs_file_t f;
    int rc = lfs_file_open(&journal, &f, slots[slot], LFS_O_RDONLY);
    if (rc)
        return rc;
    lfs_ssize_t n = lfs_file_read(&journal, &f, wire, sizeof(wire));
    lfs_soff_t size = lfs_file_size(&journal, &f);
    rc = lfs_file_close(&journal, &f);
    if (rc)
        return rc;
    if (n < 0)
        return n;
    memset(out, 0, sizeof(*out));
    if (n != size || !envelope(n, false) || codec(out, false) != (size_t)n)
        return LFS_ERR_CORRUPT;
    return 0;
}

// 只有本次挂载中由日志任务自己写下的快照才允许扩展。重启后一律视为已封卷。

static int save(unsigned slot, Volume *data, bool seal)
{
    int rc = volume_load(slot, &check_volume);
    if (rc && rc != LFS_ERR_NOENT)
        return rc;
    if (!rc &&
        (writing != (int)slot || check_volume.count >= data->count ||
         strcmp(data->volume, check_volume.volume) || strcmp(data->batch, check_volume.batch) ||
         strcmp(data->boot, check_volume.boot) || strcmp(data->device, check_volume.device)))
        return LFS_ERR_EXIST;
    size_t length = codec(data, true);
    if (!envelope(length, true))
        return LFS_ERR_INVAL;
    uint32_t expected = lfs_crc(UINT32_MAX, wire, length - 4);
    // 写入运输快照前释放同槽位的诊断缓存，保留 bench.ndjson 基准记录。
    struct lfs_info info;
    rc = lfs_stat(&journal, names[slot], &info);
    if (!rc) {
        BenchReport old;
        rc = verify_batch(&journal, names[slot], &old);
        if (!rc)
            rc = lfs_remove(&journal, names[slot]);
    }
    if (rc && rc != LFS_ERR_NOENT)
        return rc;

    lfs_file_t f;
    rc = lfs_file_open(&journal, &f, "seal.tmp", LFS_O_WRONLY | LFS_O_CREAT | LFS_O_TRUNC);
    if (rc)
        return rc;
    lfs_ssize_t n = lfs_file_write(&journal, &f, wire, length);
    rc = lfs_file_close(&journal, &f);
    if (rc)
        return rc;
    if (n < 0)
        return n;
    if ((size_t)n != length)
        return LFS_ERR_IO;
    rc = lfs_rename(&journal, "seal.tmp", slots[slot]);
    if (!rc)
        rc = volume_load(slot, &check_volume);
    if (!rc && lfs_crc(UINT32_MAX, wire, length - 4) != expected)
        return LFS_ERR_CORRUPT;
    if (!rc)
        writing = seal ? -1 : (int)slot;
    return rc;
}

int volume_checkpoint(unsigned slot, Volume *v) { return save(slot, v, false); }
int volume_save(unsigned slot, Volume *v) { return save(slot, v, true); }

int volume_finish_checkpoint(unsigned slot, Volume *data)
{
    if (writing != (int)slot)
        return LFS_ERR_INVAL;
    int rc = volume_load(slot, &check_volume);
    if (rc)
        return rc;
    if (check_volume.count != data->count || strcmp(check_volume.volume, data->volume))
        return LFS_ERR_CORRUPT;
    *data = check_volume;
    writing = -1;
    return 0;
}

int volume_retire(unsigned slot, const Volume *expected)
{
    int rc = volume_load(slot, &check_volume);
    if (rc)
        return rc;
    // 回收前逐字节比较规范编码，不能仅比较 CRC。
    static uint8_t disk[sizeof(wire)];
    size_t n = codec(&check_volume, true);
    memcpy(disk, wire, n - 4);
    check_volume = *expected;
    if (writing == (int)slot || codec(&check_volume, true) != n || memcmp(disk, wire, n - 4))
        return LFS_ERR_INVAL;
    rc = lfs_rename(&journal, slots[slot], "confirmed");
    return rc ? rc : lfs_remove(&journal, "confirmed");
}

// 根目录属性 A/B 与卷独立提交，不占用数据块。
enum { TRIP_BYTES = 6 + 8 + 4 + 25 + 33 + 4 };
static int read_trip(unsigned side, Trip *out)
{
    int n = lfs_getattr(&journal, "/", 10 + side, wire, TRIP_BYTES);
    if (n < 0)
        return n;
    if (n != TRIP_BYTES || !envelope(n, false))
        return LFS_ERR_CORRUPT;
    uint8_t *p = wire + 6;
    out->effective = number(&p, 8, false, 0);
    out->version = number(&p, 4, false, 0);
    bytes(&p, out->batch, 25, false);
    bytes(&p, out->operation, 33, false);
    return !out->version || (out->version & 1) != side || out->batch[24] || out->operation[32]
               ? LFS_ERR_CORRUPT
               : 0;
}

int trip_load(Trip *out)
{
    if (!mounted)
        return LFS_ERR_INVAL;
    Trip a = {0}, b = {0};
    int x = read_trip(0, &a), y = read_trip(1, &b);
    if (x && x != LFS_ERR_NOATTR && x != LFS_ERR_CORRUPT)
        return x;
    if (y && y != LFS_ERR_NOATTR && y != LFS_ERR_CORRUPT)
        return y;
    if (x && y && (x != LFS_ERR_NOATTR || y != LFS_ERR_NOATTR))
        return LFS_ERR_CORRUPT;
    *out = !x && (y || a.version > b.version) ? a : !y ? b : (Trip){0};
    return 0;
}

int trip_save(const Trip *next)
{
    Trip old;
    int rc = trip_load(&old);
    if (rc)
        return rc;
    if (!next->version || next->version != old.version + 1 || next->batch[24] ||
        next->operation[32])
        return LFS_ERR_INVAL;
    Trip copy = *next;
    uint8_t *p = wire + 6;
    number(&p, 8, true, next->effective);
    number(&p, 4, true, next->version);
    bytes(&p, copy.batch, 25, true);
    bytes(&p, copy.operation, 33, true);
    envelope(TRIP_BYTES, true);
    rc = lfs_setattr(&journal, "/", 10 + (next->version & 1), wire, TRIP_BYTES);
    if (!rc)
        rc = trip_load(&old);
    if (rc)
        return rc;
    return old.version == next->version && old.effective == next->effective &&
                   !strcmp(old.operation, next->operation) && !strcmp(old.batch, next->batch)
               ? 0
               : LFS_ERR_CORRUPT;
}
