#include "flash_probe.h"
#include "sfc.h"
#include "bench_store.h"
#include "lfs.h"
#include <assert.h>
#include <string.h>

static enum {
    BLANK,
    NONBLANK,
    READ_ERROR,
    WRONG_OFFSET,
    WRONG_SIZE,
    MISSING,
    PATH,
    DEVICE
} scenario;
static uint32_t bytes, mutations;
static uint8_t flash[0x8000];
static bool fail_program;
static unsigned fail_at = UINT32_MAX;

static uint8_t *region(uint32_t addr, uint32_t size)
{
    assert(addr >= 0x3f3000 && addr < 0x3fb000 && size && size <= 0x3fb000 - addr);
    return flash + (addr - 0x3f3000);
}

errcode_t uapi_sfc_reg_write(uint32_t addr, uint8_t *data, uint32_t size)
{
    uint8_t *dst = region(addr, size);
    if (fail_program || mutations >= fail_at)
        return 1;
    ++mutations;
    for (uint32_t i = 0; i < size; ++i)
        dst[i] &= data[i];
    return ERRCODE_SUCC;
}

errcode_t uapi_sfc_reg_erase(uint32_t addr, uint32_t size)
{
    assert(addr % 4096 == 0 && size == 4096);
    memset(region(addr, size), 0xff, size);
    ++mutations;
    return ERRCODE_SUCC;
}

errcode_t uapi_partition_get_info(partition_ids_t id, partition_information_t *info)
{
    static const uint32_t table[][2] = {[0x20] = {0x30000, 0x240000},
                                        [0x21] = {0x270000, 0x183000},
                                        [0x30] = {0x3f3000, 0x8000},
                                        [0x11] = {0x3fb000, 0x1000},
                                        [0x10] = {0x3fc000, 0x4000}};
    assert(id <= 0x30 && table[id][1]);
    info->type = PARTITION_BY_ADDRESS;
    info->part_info.addr_info.addr = table[id][0];
    info->part_info.addr_info.size = table[id][1];
    if (scenario == WRONG_OFFSET && id == 0x30)
        info->part_info.addr_info.addr = 0x270000;
    if (scenario == WRONG_SIZE && id == 0x21)
        info->part_info.addr_info.size += 4096;
    if (scenario == PATH && id == 0x11)
        info->type = PARTITION_BY_PATH;
    return scenario == MISSING && id == 0x10;
}

errcode_t uapi_sfc_reg_read(uint32_t addr, uint8_t *dst, uint32_t size)
{
    if (scenario == DEVICE) {
        memcpy(dst, region(addr, size), size);
        return ERRCODE_SUCC;
    }
    assert(addr == 0x3f3000 + bytes && size && size <= 0x8000 - bytes);
    bytes += size;
    if (scenario == READ_ERROR)
        return 1;
    memset(dst, 0xff, size);
    if (scenario == NONBLANK && bytes == 0x8000)
        dst[size - 1] = 0;
    return ERRCODE_SUCC;
}

// 损坏 1 字节载荷，保持 LittleFS 元数据完整。
static size_t flip_payload(const char *marker)
{
    const size_t size = strlen(marker);
    for (size_t i = 0; i + size <= sizeof(flash); ++i) {
        if (memcmp(flash + i, marker, size) == 0) {
            flash[i] ^= 1;
            return i;
        }
    }
    assert(false);
    return 0;
}

static void storage(void)
{
    const Config config = {"bench", "offline", "local", "bench", 20, 80, 0, 30};
    Window w = {.count = 10};
    for (unsigned i = 0; i < 10; ++i) {
        w.ticks[i].sample = (Sample){
            .seq = i * TRACKER_SAMPLE_SECONDS,
            .time = {i * TRACKER_SAMPLE_SECONDS * 1000ULL, -1},
            .reading = TEMP_FAILED};
    }
    BenchReport first = {0}, next = {0};
    scenario = WRONG_OFFSET;
    bytes = 0;
    assert(bench_store(&config, &w, &first) < 0);
    scenario = DEVICE;
    memset(flash, 0xff, sizeof(flash));
    assert(bench_store(&config, NULL, &first) < 0);
    flash[sizeof(flash) - 1] = 0;
    assert(bench_store(&config, &w, &first) < 0);
    assert(bench_store(&config, NULL, &first) < 0);
    assert(!mutations);
    memset(flash, 0xff, sizeof(flash));
    fail_program = true;
    assert(bench_store(&config, &w, &first) == LFS_ERR_IO);
    fail_program = false;
    assert(!bench_store(&config, &w, &first) && first.bytes > 0);
    unsigned writes = mutations;
    assert(writes && !bench_store(&config, NULL, &next));
    assert(first.bytes == next.bytes && first.crc == next.crc);
    assert(bench_store(&config, &w, &next) < 0);
    BatchLog log = {0};
    assert(!bench_batches(&log, NULL, NULL));
    assert(log.count == 0 && log.free_blocks == 5 && mutations == writes);
    w.count = 9;
    assert(bench_batches(&log, &config, &w) == LFS_ERR_INVAL && mutations == writes);
    w.count = 10;
    BatchLog stale = log;
    for (unsigned batch = 0; batch < LOG_CAPACITY; ++batch) {
        w.first_seq = 10 * TRACKER_SAMPLE_SECONDS * batch;
        for (unsigned i = 0; i < 10; ++i) {
            w.ticks[i].sample.seq = w.first_seq + i * TRACKER_SAMPLE_SECONDS;
            w.ticks[i].sample.time.uptime_ms =
                (w.first_seq + i * TRACKER_SAMPLE_SECONDS) * 1000ULL;
        }
        assert(!bench_batches(&log, &config, &w));
        assert(log.count == batch + 1 && log.free_blocks == 4 - batch);
        writes = mutations;
        BatchLog recovered;
        assert(!bench_batches(&recovered, NULL, NULL));
        assert(recovered.count == log.count && recovered.free_blocks == log.free_blocks);
        for (unsigned i = 0; i < log.count; ++i) {
            assert(recovered.files[i].crc == log.files[i].crc);
            assert(recovered.files[i].bytes == log.files[i].bytes);
        }
        if (batch == 0) {
            size_t pos = flip_payload("\"volumeId\":\"batch1\"");
            assert(bench_batches(&log, &config, &w) == LFS_ERR_CORRUPT);
            assert(mutations == writes);
            flash[pos] ^= 1;
        }
        assert(bench_batches(&stale, &config, &w) < 0 && mutations == writes);
    }
    for (unsigned batch = LOG_CAPACITY; batch < 20; ++batch) {
        w.first_seq = 10 * TRACKER_SAMPLE_SECONDS * batch;
        for (unsigned i = 0; i < 10; ++i)
            w.ticks[i].sample.seq = w.first_seq + i * TRACKER_SAMPLE_SECONDS;
        BatchLog before = log;
        if (batch == LOG_CAPACITY) {
            // 模拟临时文件创建后、数据提交前的写入失败。
            fail_at = mutations + 3;
            assert(bench_batches(&log, &config, &w) == LFS_ERR_IO);
            fail_at = UINT32_MAX;
            assert(!bench_batches(&log, NULL, NULL));
            assert(log.generation == before.generation);
            for (unsigned i = 0; i < LOG_CAPACITY; ++i)
                assert(before.files[i].crc == log.files[i].crc);
        }
        assert(!bench_batches(&log, &config, &w));
        assert(log.count == LOG_CAPACITY && log.free_blocks == 1);
        assert(log.generation == batch + 1);
        for (unsigned i = 0; i < LOG_CAPACITY; ++i)
            assert((before.files[i].crc != log.files[i].crc) == (i == batch % LOG_CAPACITY));
        assert(!bench_batches(&log, NULL, NULL));
        assert(bench_batches(&before, &config, &w) == LFS_ERR_INVAL);
    }
    writes = mutations;
    assert(!bench_store(&config, NULL, &next) && next.crc == first.crc);
    assert(mutations == writes);
    Volume v = {.batch = "A", .low10 = 20, .high10 = 80, .count = 30}, loaded;
    assert(!volume_open());
    for (unsigned i = 0; i < LOG_CAPACITY; ++i) {
        v.samples[0].seq = i;
        assert(!volume_checkpoint(i, &v));
        assert(!volume_finish_checkpoint(i, &v));
        assert(volume_checkpoint(i, &v) == LFS_ERR_EXIST);
    }
    assert(!volume_close() && !volume_open());
    assert(!volume_load(0, &loaded) && loaded.samples[0].seq == 0);
    assert(volume_retire(0, &v) == LFS_ERR_INVAL);
    Volume old_volume = loaded;
    fail_at = mutations;
    assert(volume_retire(0, &loaded) == LFS_ERR_IO);
    fail_at = UINT32_MAX;
    assert(!volume_close() && !volume_open());
    assert(!volume_load(0, &loaded) && !memcmp(&loaded, &old_volume, sizeof(old_volume)));
    assert(!volume_retire(0, &loaded));
    assert(volume_load(0, &loaded) == LFS_ERR_NOENT);
    assert(!volume_close());
    Trip current = {0},
         a = {.version = 1, .batch = "A", .operation = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"},
         b = {.version = 2, .batch = "B", .operation = "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"};
    assert(!volume_open() && !trip_load(&current) && !current.version);
    assert(!trip_save(&a) && trip_save(&a) == LFS_ERR_INVAL);
    assert(!volume_close());
    uint8_t baseline[sizeof(flash)];
    memcpy(baseline, flash, sizeof(flash));
    for (unsigned cut = 0; cut < 20; cut++) {
        memcpy(flash, baseline, sizeof(flash));
        assert(!volume_open());
        fail_at = mutations + cut;
        int rc = trip_save(&b);
        fail_at = UINT32_MAX;
        assert(!volume_close() && !volume_open() && !trip_load(&current));
        assert(current.version == 2 || (rc && current.version == 1));
        assert(!volume_close());
    }
    memcpy(flash, baseline, sizeof(flash));
    assert(!volume_open() && !trip_save(&b));
    assert(!volume_close());
    memcpy(baseline, flash, sizeof(flash));
    for (unsigned cut = 0; cut < 20; ++cut) {
        memcpy(flash, baseline, sizeof(flash));
        assert(!volume_open());
        fail_at = mutations + cut;
        int saved = volume_checkpoint(0, &v);
        if (!saved)
            saved = volume_finish_checkpoint(0, &v);
        fail_at = UINT32_MAX;
        assert(!volume_close() && !volume_open());
        for (unsigned i = 1; i < LOG_CAPACITY; ++i)
            assert(!volume_load(i, &loaded) && loaded.samples[0].seq == i);
        int read = volume_load(0, &loaded);
        if (!saved)
            assert(!read);
        if (!read)
            assert(!memcmp(&v, &loaded, sizeof(v)));
        else
            assert(read == LFS_ERR_NOENT);
        assert(!volume_close());
    }
    memcpy(flash, baseline, sizeof(flash));
    assert(!volume_open());
    v.samples[0].seq = 123;
    v.count = 10;
    assert(!volume_checkpoint(0, &v));
    // 保持其他三个槽位待确认，在写第四卷的 20 秒快照时逐次中断。
    assert(!volume_close());
    memcpy(baseline, flash, sizeof(flash));
    for (unsigned cut = 0; cut < 20; cut++) {
        memcpy(flash, baseline, sizeof(flash));
        assert(!volume_open());
        assert(!volume_load(0, &loaded) && loaded.count == 10);
        assert(!volume_retire(0, &loaded));
        assert(!volume_checkpoint(0, &v));
        fail_at = mutations + cut;
        v.count = 20;
        int rc = volume_checkpoint(0, &v);
        fail_at = UINT32_MAX;
        assert(!volume_close() && !volume_open());
        assert(!volume_load(0, &loaded));
        assert(loaded.count == 20 || (rc && loaded.count == 10));
        for (unsigned i = 1; i < LOG_CAPACITY; i++)
            assert(!volume_load(i, &loaded) && loaded.samples[0].seq == i);
        assert(!volume_close());
        v.count = 10;
    }
    memcpy(flash, baseline, sizeof(flash));
    assert(!volume_open() && !volume_load(0, &loaded) && !volume_retire(0, &loaded));
    assert(!volume_checkpoint(0, &v));
    v.count = 20;
    assert(!volume_checkpoint(0, &v));
    assert(!volume_close() && !volume_open());
    assert(!trip_load(&current) && current.version == 2);
    assert(!volume_load(0, &loaded) && loaded.count == 20 && loaded.samples[0].seq == 123);
    assert(volume_checkpoint(0, &v) == LFS_ERR_EXIST);
    assert(!volume_retire(0, &loaded));
    v.count = 10;
    assert(!volume_checkpoint(0, &v));
    v.count = 20;
    assert(!volume_checkpoint(0, &v));
    v.count = 30;
    assert(!volume_checkpoint(0, &v));
    assert(!volume_finish_checkpoint(0, &v));
    assert(volume_retire(0, &old_volume) == LFS_ERR_INVAL);
    assert(!volume_load(0, &loaded) && loaded.samples[0].seq == 123);
    // 模拟原子确认重命名完成后、删除前的失败。
    fail_at = mutations + 1;
    assert(volume_retire(0, &v) == LFS_ERR_IO);
    fail_at = UINT32_MAX;
    assert(!volume_close() && !volume_open());
    assert(volume_load(0, &loaded) == LFS_ERR_NOENT);
    assert(!volume_load(1, &loaded) && loaded.samples[0].seq == 1);
    assert(!volume_close());
    writes = mutations;
    flip_payload("\"volumeId\":\"bench\"");
    assert(bench_batches(&log, NULL, NULL) == LFS_ERR_CORRUPT);
    assert(bench_store(&config, NULL, &next) == LFS_ERR_CORRUPT);
    assert(mutations == writes);
}

int main(void)
{
    static const char *const expected[] = {"blank",           "nonblank",        "read_error",
                                           "layout_mismatch", "layout_mismatch", "partition_error",
                                           "partition_error"};
    for (scenario = BLANK; scenario <= PATH; ++scenario) {
        bytes = 0;
        assert(strcmp(flash_probe(), expected[scenario]) == 0);
        if (scenario >= WRONG_OFFSET)
            assert(bytes == 0);
        if (scenario <= NONBLANK)
            assert(bytes == 0x8000);
    }
    storage();
    return 0;
}
