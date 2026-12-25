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
static unsigned fail_at = UINT32_MAX;
static unsigned fail_erase_at = UINT32_MAX;
static bool tamper_next_prog;

static uint8_t *region(uint32_t addr, uint32_t size)
{
    assert(addr >= 0x3f3000 && addr < 0x3fb000 && size && size <= 0x3fb000 - addr);
    return flash + (addr - 0x3f3000);
}

errcode_t uapi_sfc_reg_write(uint32_t addr, uint8_t *data, uint32_t size)
{
    uint8_t *dst = region(addr, size);
    if (mutations >= fail_at)
        return 1;
    ++mutations;
    for (uint32_t i = 0; i < size; ++i)
        dst[i] &= data[i];
    if (tamper_next_prog && size >= 64) {
        // 模拟物理 Flash 落盘静默比特翻转（驱动返回成功，RAM 缓存仍以为写入正确）
        dst[size / 2] ^= 1u;
        tamper_next_prog = false;
    }
    return ERRCODE_SUCC;
}

errcode_t uapi_sfc_reg_erase(uint32_t addr, uint32_t size)
{
    assert(addr % 4096 == 0 && size == 4096);
    if (mutations >= fail_erase_at)
        return 1;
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

static int raw_lfs_read(const struct lfs_config *c, lfs_block_t block, lfs_off_t off,
                        void *buf, lfs_size_t n)
{
    (void)c;
    memcpy(buf, flash + block * 4096u + off, n);
    return 0;
}

static int raw_lfs_prog(const struct lfs_config *c, lfs_block_t block, lfs_off_t off,
                        const void *buf, lfs_size_t n)
{
    (void)c;
    uint8_t *dst = flash + block * 4096u + off;
    const uint8_t *src = buf;
    for (lfs_size_t i = 0; i < n; ++i)
        dst[i] &= src[i];
    return 0;
}

static int raw_lfs_erase(const struct lfs_config *c, lfs_block_t block)
{
    (void)c;
    memset(flash + block * 4096u, 0xff, 4096u);
    return 0;
}

static int raw_lfs_sync(const struct lfs_config *c)
{
    (void)c;
    return 0;
}

static const struct lfs_config raw_cfg = {
    .read = raw_lfs_read,
    .prog = raw_lfs_prog,
    .erase = raw_lfs_erase,
    .sync = raw_lfs_sync,
    .read_size = 16,
    .prog_size = 16,
    .block_size = 4096,
    .block_count = 8,
    .cache_size = 256,
    .lookahead_size = 8,
    .block_cycles = 100
};

static void reopen(void)
{
    assert(!volume_close() && !volume_open());
}

static void assert_preserved_slots(bool check_trip)
{
    Volume loaded = {0};
    for (unsigned i = 1; i < LOG_CAPACITY; ++i)
        assert(!volume_load(i, &loaded) && loaded.samples[0].seq == i);
    if (check_trip) {
        Trip current = {0};
        assert(!trip_load(&current) && current.version == 2);
    }
}

static void assert_maintain_cut(const uint8_t *base, unsigned *counter, unsigned cut)
{
    memcpy(flash, base, sizeof(flash));
    assert(!volume_open());
    *counter = mutations + cut;
    int rc = volume_maintain();
    *counter = UINT32_MAX;
    assert(rc == 0 || rc == LFS_ERR_IO);
    reopen();
    assert_preserved_slots(true);
    assert(!volume_close());
}

static void test_storage_optimizations(void)
{
    Volume v = {.batch = "A", .low10 = 20, .high10 = 80, .count = 30};
    Volume loaded = {0};
    // 1. 残留 seal.tmp 与 ATTR_COMPACT_PAD(20) 启动清理恢复测试
    {
        lfs_t raw_fs;
        assert(!lfs_mount(&raw_fs, &raw_cfg));
        lfs_file_t tmp;
        assert(!lfs_file_open(&raw_fs, &tmp, "seal.tmp", LFS_O_WRONLY | LFS_O_CREAT | LFS_O_TRUNC));
        const char junk[] = "stale-temp-payload";
        assert(lfs_file_write(&raw_fs, &tmp, junk, sizeof(junk)) == (lfs_ssize_t)sizeof(junk));
        assert(!lfs_file_close(&raw_fs, &tmp));
        const uint8_t pad[32] = {0x5a};
        assert(!lfs_setattr(&raw_fs, "/", 20u, pad, sizeof(pad)));
        assert(!lfs_unmount(&raw_fs));

        assert(!volume_open());
        assert_preserved_slots(true);
        assert(!volume_close());

        assert(!lfs_mount(&raw_fs, &raw_cfg));
        struct lfs_info info;
        assert(lfs_stat(&raw_fs, "seal.tmp", &info) == LFS_ERR_NOENT);
        assert(lfs_getattr(&raw_fs, "/", 20u, NULL, 0) == LFS_ERR_NOATTR);
        assert(!lfs_unmount(&raw_fs));
    }

    // 2. 50 轮连续写/回收周期：在 3 槽满载（最严苛仅剩 1 空闲块）下断言每次前台 erases == 0 且无读风暴
    assert(!volume_open() && !volume_maintain());

    for (unsigned round = 0; round < 50; ++round) {
        v.samples[0].seq = 1000u + round * 30u;
        for (unsigned n = 10; n <= 30; n += 10) {
            v.count = n;
            volume_io_stats_reset();
            assert(!(n == 30 ? volume_save(0, &v) : volume_checkpoint(0, &v)));
            VolumeIoStats io = volume_io_stats();
            assert(io.erases == 0 && io.reads <= 8 && io.cache_hits > 0);
            assert(!volume_maintain());
        }
        assert(!volume_load(0, &loaded) && loaded.count == 30 && loaded.samples[0].seq == v.samples[0].seq);
        assert(!volume_retire(0, &loaded) && !volume_maintain());
    }
    reopen();
    assert_preserved_slots(true);

    // 3. volume_maintain() 逐次写/擦除中断断电恢复测试（先积累足够提交确保触发元数据预压缩 + 空闲块预擦除）
    for (unsigned round = 0; round < 12; ++round) {
        v.samples[0].seq = 5000u + round * 30u;
        for (unsigned n = 10; n <= 30; n += 10) {
            v.count = n;
            assert(!(n == 30 ? volume_save(0, &v) : volume_checkpoint(0, &v)));
        }
        assert(!volume_retire(0, &v));
    }
    assert(!volume_close());

    uint8_t maintain_base[sizeof(flash)];
    memcpy(maintain_base, flash, sizeof(flash));
    for (unsigned cut = 0; cut < 20; ++cut) {
        // 3a. 中断写操作  3b. 中断擦除操作
        assert_maintain_cut(maintain_base, &fail_at, cut);
        assert_maintain_cut(maintain_base, &fail_erase_at, cut);
    }

    // 4. 已提交的 10 秒快照必须经得起下一次写入静默损坏，重挂后仍可读取。
    memcpy(flash, maintain_base, sizeof(flash));
    assert(!volume_open() && !volume_maintain());
    v.samples[0].seq = 9999u;
    v.count = 10;
    assert(!volume_checkpoint(0, &v) && !volume_maintain());
    v.count = 20;
    tamper_next_prog = true;
    assert(volume_checkpoint(0, &v) == LFS_ERR_CORRUPT && !tamper_next_prog);
    reopen();
    assert(!volume_load(0, &loaded) && loaded.count == 10 && loaded.samples[0].seq == 9999u);
    assert_preserved_slots(false);
    assert(!volume_load(0, &loaded) && !volume_retire(0, &loaded));

    // 5. 只破坏 Flash 上的已封存卷，保留 RAM 镜像。拒绝回收且不允许修改元数据。
    assert(!volume_maintain());
    strcpy(v.volume, "unique-retire-id");
    v.count = 30;
    assert(!volume_save(0, &v));
    assert(!volume_load(0, &loaded));
    size_t bad_byte = flip_payload(v.volume);
    unsigned before = mutations;
    volume_io_stats_reset();
    assert(volume_retire(0, &v) == LFS_ERR_CORRUPT);
    assert(volume_io_stats().reads > 0 && mutations == before);
    flash[bad_byte] ^= 1;
    assert(!volume_retire(0, &v));
    assert(!volume_close());
    memcpy(flash, maintain_base, sizeof(flash));
}

// 按 30 秒一卷连续写满虚拟一天。长时间低占用轮转后仍应保留全部四个槽位。
static void test_day_capacity(void)
{
    Volume v = {.batch = "day", .low10 = 20, .high10 = 80};
    assert(!volume_open() && !volume_maintain());
    for (unsigned round = 0; round < 86400u / 30u; ++round) {
        v.samples[0].seq = round * 30u;
        for (unsigned n = 10; n <= 30; n += 10) {
            v.count = n;
            v.events = n / 3;
            volume_io_stats_reset();
            int rc = n == 30 ? volume_save(0, &v) : volume_checkpoint(0, &v);
            assert(!rc && volume_io_stats().erases == 0);
            assert(!volume_maintain());
        }
        assert(!volume_retire(0, &v) && !volume_maintain());
    }
    assert(!volume_close());
    lfs_t fs;
    assert(!lfs_mount(&fs, &raw_cfg));
    assert(lfs_fs_size(&fs) == 3); // 根元数据两块，基准文件一块
    assert(!lfs_unmount(&fs));
}

static void storage(void)
{
    scenario = WRONG_OFFSET;
    assert(volume_open() < 0);
    scenario = DEVICE;
    memset(flash, 0xff, sizeof(flash));
    assert(volume_open() < 0);
    flash[sizeof(flash) - 1] = 0;
    assert(volume_open() < 0 && !mutations);

    // 仅在主机模拟设备中构造已有的基准文件，固件不提供格式化入口。
    lfs_t fs;
    lfs_file_t file;
    assert(!lfs_format(&fs, &raw_cfg));
    assert(!lfs_mount(&fs, &raw_cfg));
    assert(!lfs_file_open(&fs, &file, "bench.ndjson", LFS_O_CREAT | LFS_O_WRONLY));
    const char line[] = "{\"volumeId\":\"bench\",\"seq\":0}\n";
    uint32_t crc = UINT32_MAX;
    for (unsigned i = 0; i < 10; ++i) {
        assert(lfs_file_write(&fs, &file, line, sizeof(line) - 1) == (lfs_ssize_t)sizeof(line) - 1);
        crc = lfs_crc(crc, line, sizeof(line) - 1);
    }
    assert(!lfs_file_close(&fs, &file));
    assert(!lfs_setattr(&fs, "bench.ndjson", 1, &crc, sizeof(crc)));
    assert(!lfs_unmount(&fs));

    test_day_capacity();
    Volume v = {.batch = "A", .low10 = 20, .high10 = 80, .count = 30}, loaded;
    assert(!volume_open());
    for (unsigned i = 0; i < LOG_CAPACITY; ++i) {
        v.samples[0].seq = i;
        assert(!volume_save(i, &v));
        assert(volume_save(i, &v) == LFS_ERR_EXIST);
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
        int saved = volume_save(0, &v);
        fail_at = UINT32_MAX;
        reopen();
        assert_preserved_slots(false);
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
        reopen();
        assert(!volume_load(0, &loaded));
        assert(loaded.count == 20 || (rc && loaded.count == 10));
        assert_preserved_slots(false);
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
    assert(volume_save(0, &v) == LFS_ERR_EXIST);
    assert(!volume_retire(0, &loaded));
    v.count = 10;
    assert(!volume_checkpoint(0, &v));
    v.count = 20;
    assert(!volume_checkpoint(0, &v));
    v.count = 30;
    assert(!volume_save(0, &v));
    assert(volume_retire(0, &old_volume) == LFS_ERR_INVAL);
    assert(!volume_load(0, &loaded) && loaded.samples[0].seq == 123);
    // 模拟原子确认重命名完成后、删除前的失败。
    fail_at = mutations + 1;
    assert(volume_retire(0, &v) == LFS_ERR_IO);
    fail_at = UINT32_MAX;
    assert(!volume_close() && !volume_open());
    assert(volume_load(0, &loaded) == LFS_ERR_NOENT);
    assert(!volume_load(1, &loaded) && loaded.samples[0].seq == 1);
    // 验证丢失窗口尾部时可通过 volume_finish_checkpoint 直接封闭 10 秒快照并回收。
    v.count = 10;
    assert(!volume_checkpoint(0, &v));
    assert(volume_retire(0, &v) == LFS_ERR_INVAL);
    assert(!volume_finish_checkpoint(0, &v));
    assert(volume_checkpoint(0, &v) == LFS_ERR_EXIST);
    assert(!volume_retire(0, &v));
    assert(!volume_close());

    test_storage_optimizations();

    unsigned writes = mutations;
    flip_payload("\"volumeId\":\"bench\"");
    assert(volume_open() == LFS_ERR_CORRUPT);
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
