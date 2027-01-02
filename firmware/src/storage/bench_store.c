/*
 * 板载 Flash 用户保留区（0x30，32 KiB）上的 LittleFS 掉电安全存储实现。
 *
 * 空间几何布局（共 8 个 4 KiB 擦除块）：
 *   +-----------+-----------+-------------------+--------------------------+---------------+
 *   | 块 0 ~ 1  |   块 2    |     块 3 ~ 6      |           块 7           |               |
 *   | 根目录元  | 基准文件  | 4 个日志卷槽位    | 写时复制临时块           | (由 LittleFS  |
 *   | 数据双块  | bench     | pending0~3        |                          |  分配空闲块  )|
 *   |           | .ndjson   |                   |                          |               |
 *   +-----------+-----------+-------------------+--------------------------+---------------+
 *
 * 掉电一致性核心保障：
 * 1. 只读挂载防误写：cfg.context 为 NULL 时，底层 program/erase 直接拒绝任何写入或擦除。
 * 2. 挂载失败绝不自动格式化：避免异常掉电或分区错配时静默清空历史追溯数据。
 * 3. Write-Through 块缓存 + 临时卷校验后原子替换 + 物理直读校验：
 *    所有写入与擦除均 100% 同步落盘真实 SPI NOR Flash，仅读路径命中 RAM 镜像以消除 16B
 *    读风暴；临时卷关闭后绕过缓存直读物理 Flash
 *    逐字节比对；后台空闲态预擦除空闲块并经 lfs_fs_gc 预压缩元数据，将 22~23ms 擦除移出写路径。
 * 4. A/B 双区交替存储：关键运输状态 Trip 交替写入根目录属性 10（A 区）与 11（B 区），
 *    带单调版本号和 CRC32，重启恢复时选取校验通过且版本号更高的一区。
 * 5. 两阶段确认回收：收到云端整卷确认后，先读盘逐字节比对规范编码，再原子重命名为
 *    墓碑文件 "confirmed"，最后删除墓碑文件；重启时会继续清理残留墓碑与旧版临时文件。
 */

#include "journal_codec.h"
#include "bench_store.h"
#include "flash_probe.h"
#include "lfs.h"
#include "sfc.h"
#include "osal_debug.h"
#include <string.h>

#define COLDCHAIN_FAULT_POWER_CUT 1

#if COLDCHAIN_FAULT_POWER_CUT
#include "hal_reboot.h"
#include "systick.h"
#endif

#define BLOCK_SIZE            4096u
#define BLOCK_COUNT           (USER_SIZE / BLOCK_SIZE)
#define METADATA_COMPACT_THRESH 2048u

// LittleFS 文件名常量
#define BENCH_BASE_FILE       "bench.ndjson"
#define VOLUME_TEMP_FILE      "seal.tmp"
#define VOLUME_TOMBSTONE_FILE "confirmed"

// LittleFS 自定义扩展属性编号（用于将元数据和文件原子提交）
#define ATTR_BATCH_CRC        1u   // NDJSON 批次文件内容 CRC32
#define ATTR_TRIP_ZONE_BASE   10u  // A/B 双区起始编号：10 对应偶数版本（A 区），11 对应奇数版本（B 区）
#define ATTR_COMPACT_PAD      20u  // 兼容清理可能残留的临时根属性编号

/* ========================== Write-Through 块缓存与预擦除状态 ========================== */

// 32 KiB 写穿透块高速缓存（仅在 journal_mounted 期间启用；所有写/擦除均同步落盘物理 Flash）
static uint8_t flash_cache[BLOCK_COUNT][BLOCK_SIZE];
static uint8_t cache_valid_mask;
static uint8_t erased_blocks_mask;
static bool cache_enabled;
static bool bypass_cache_read;
static VolumeIoStats io_stats;

static void invalidate_flash_cache(void)
{
    cache_valid_mask = 0;
    erased_blocks_mask = 0;
    cache_enabled = false;
    bypass_cache_read = false;
}

void volume_io_stats_reset(void)
{
    io_stats = (VolumeIoStats){0};
}

VolumeIoStats volume_io_stats(void)
{
    return io_stats;
}

/* ========================== 底层 SFC Flash 块设备适配 ========================== */

// 校验块号、块内偏移与长度是否严格落在用户保留区 8 个块边界内。
static bool block_range_valid(lfs_block_t block, lfs_off_t off, lfs_size_t n)
{
    return block < BLOCK_COUNT && off < BLOCK_SIZE && n > 0 && n <= BLOCK_SIZE - off;
}

// 统一转换底层 SFC 驱动错误码，并输出出错的 Flash 相对偏移地址便于排查。
static int map_flash_result(errcode_t rc, unsigned addr)
{
    if (rc == ERRCODE_SUCC) {
        return 0;
    }
    osal_printk("Coldchain: flash_io offset=0x%x rc=0x%x\r\n", addr, (unsigned)rc);
    return LFS_ERR_IO;
}

static int flash_read_block(const struct lfs_config *c, lfs_block_t block, lfs_off_t off,
                            void *buf, lfs_size_t n)
{
    (void)c;
    if (!block_range_valid(block, off, n)) {
        return LFS_ERR_INVAL;
    }

    // 启用块缓存且未要求物理直读时，首次按 4 KiB 整块加载，后续 16B 扫描全走内存 memcpy
    bool use_cache = cache_enabled && !bypass_cache_read;
    uint8_t bit = (uint8_t)(1u << block);
    if (use_cache && (cache_valid_mask & bit) != 0) {
        memcpy(buf, &flash_cache[block][off], n);
        ++io_stats.cache_hits;
        return 0;
    }

    unsigned addr = USER_OFFSET + block * BLOCK_SIZE + (use_cache ? 0u : off);
    errcode_t rc = uapi_sfc_reg_read(addr, use_cache ? flash_cache[block] : buf,
                                     use_cache ? BLOCK_SIZE : n);
    ++io_stats.reads;
    if (rc != ERRCODE_SUCC) {
        return map_flash_result(rc, addr);
    }
    if (use_cache) {
        cache_valid_mask |= bit;
        memcpy(buf, &flash_cache[block][off], n);
    }
    return 0;
}

static int flash_prog_block(const struct lfs_config *c, lfs_block_t block, lfs_off_t off,
                            const void *buf, lfs_size_t n)
{
    // 写保护守卫：只有显式设置 c->context 授权写模式后，才允许编程 Flash。
    if (!c->context || !block_range_valid(block, off, n)) {
        return LFS_ERR_INVAL;
    }

    uint8_t bit = (uint8_t)(1u << block);
    // 编程前立即清除预擦除标记，即使本次物理写入中途失败也不再视为全 0xFF 空闲块
    erased_blocks_mask &= (uint8_t)~bit;

    unsigned addr = USER_OFFSET + block * BLOCK_SIZE + off;
    errcode_t rc = uapi_sfc_reg_write(addr, (uint8_t *)buf, n);
    ++io_stats.progs;
    if (rc != ERRCODE_SUCC) {
        cache_valid_mask &= (uint8_t)~bit;
        return map_flash_result(rc, addr);
    }

    // Write-Through 同步更新 RAM 镜像（遵循 SPI NOR Flash 按位与 1->0 语义）
    if (cache_enabled && (cache_valid_mask & bit) != 0) {
        const uint8_t *src = buf;
        uint8_t *dst = &flash_cache[block][off];
        for (lfs_size_t i = 0; i < n; ++i) {
            dst[i] &= src[i];
        }
    }
    return 0;
}

static int flash_erase_block(const struct lfs_config *c, lfs_block_t block)
{
    // 擦除保护守卫：只读挂载下绝不允许擦除任何 Flash 块。
    if (!c->context || block >= BLOCK_COUNT) {
        return LFS_ERR_INVAL;
    }

    uint8_t bit = (uint8_t)(1u << block);
    // 命中后台预擦除位图：该块已物理擦除为全 0xFF 且此后未写入，0 ms 返回
    if (cache_enabled && (erased_blocks_mask & bit) != 0) {
        return 0;
    }

    unsigned addr = USER_OFFSET + block * BLOCK_SIZE;
    errcode_t rc = uapi_sfc_reg_erase(addr, BLOCK_SIZE);
    ++io_stats.erases;
    if (rc != ERRCODE_SUCC) {
        erased_blocks_mask &= (uint8_t)~bit;
        cache_valid_mask &= (uint8_t)~bit;
        return map_flash_result(rc, addr);
    }

    if (cache_enabled) {
        memset(flash_cache[block], 0xff, BLOCK_SIZE);
        cache_valid_mask |= bit;
        erased_blocks_mask |= bit;
    }
    return 0;
}

static int flash_sync(const struct lfs_config *c)
{
    (void)c;
    // H3863 的 SFC 寄存器读写接口本身是同步完成的，无需额外刷新缓存。
    return 0;
}

// LittleFS 固定几何参数（绑定到用户保留区 0x30 的 8 个 4 KiB 块）
static const struct lfs_config flash_geometry = {
    .read = flash_read_block,
    .prog = flash_prog_block,
    .erase = flash_erase_block,
    .sync = flash_sync,
    .read_size = 16,
    .prog_size = 16,
    .block_size = BLOCK_SIZE,
    .block_count = BLOCK_COUNT,
    .cache_size = 256,
    .lookahead_size = 8,
    // 8 块布局没有多余的元数据对。禁止根目录磨损迁移永久占用两个日志块。
    .block_cycles = -1
};

// 逐块读回 NDJSON 文件，核对总行数（固定 10 行）和 CRC32 属性是否完全一致。
static int verify_ndjson_batch(lfs_t *fs, const char *name)
{
    uint32_t expected_crc = 0;
    int rc = lfs_getattr(fs, name, ATTR_BATCH_CRC, &expected_crc, sizeof(expected_crc));
    if (rc < 0) {
        return rc;
    }
    if (rc != (int)sizeof(expected_crc)) {
        return LFS_ERR_CORRUPT;
    }

    uint8_t file_buf[256];
    struct lfs_file_config file_cfg = {.buffer = file_buf};
    lfs_file_t file;
    rc = lfs_file_opencfg(fs, &file, name, LFS_O_RDONLY, &file_cfg);
    if (rc != 0) {
        return rc;
    }

    unsigned line_count = 0;
    uint32_t crc = UINT32_MAX;
    for (;;) {
        uint8_t chunk[256];
        rc = lfs_file_read(fs, &file, chunk, sizeof(chunk));
        if (rc <= 0) {
            break;
        }
        crc = lfs_crc(crc, chunk, (size_t)rc);
        for (int i = 0; i < rc; ++i) {
            if (chunk[i] == '\n') {
                ++line_count;
            }
        }
    }

    int close_rc = lfs_file_close(fs, &file);
    if (rc < 0) {
        return rc;
    }
    if (close_rc != 0) {
        return close_rc;
    }
    if (line_count != 10 || crc != expected_crc) {
        return LFS_ERR_CORRUPT;
    }

    return 0;
}

static const char *const diag_batch_names[LOG_CAPACITY] = {
    "batch1.ndjson", "batch2.ndjson", "batch3.ndjson", "batch4.ndjson"
};

/* ========================== 持久化日志卷（pending0 ~ pending3） ========================== */

_Static_assert(sizeof(Volume) <= BLOCK_SIZE, "Volume 结构体体积不应超过单个 Flash 块");

static lfs_t journal_fs;
static struct lfs_config journal_cfg;
static bool journal_mounted;

// LittleFS 静态缓冲池：彻底消除挂载、读写和开关文件过程中的 lfs_malloc / lfs_free
static uint8_t lfs_read_buf[256];
static uint8_t lfs_prog_buf[256];
static uint8_t lfs_lookahead_buf[8];
static uint8_t lfs_file_buf[256];

// 记录当前挂载周期内“正在进行 10s/20s 快照增量写入”的槽位号；-1 表示无在写槽位。
// 重启重新挂载后恒为 -1，确保重启前未封卷的快照一律被视为已完成短卷，不会被续写污染。
static int active_checkpoint_slot = -1;

// 内存态槽位索引（volume_open 一次性扫描缓存，异常时自动失效并回退盘面重检）
typedef struct {
    char device[65];
    char boot[17];
    char volume[48];
    char batch[25];
    unsigned count;
} CheckpointMeta;

static uint8_t slot_occupied_mask;
static uint8_t diag_cache_mask;
static bool slot_meta_valid;
static CheckpointMeta active_checkpoint_meta;

static const char *const volume_slot_names[LOG_CAPACITY] = {
    "pending0", "pending1", "pending2", "pending3"
};

// 静态复用的编解码缓冲区与回读校验结构体，避免在任务栈上分配数 KiB 大对象
static uint8_t wire_buf[JOURNAL_CAPACITY];
static Volume verify_buf;

static void reset_mount_state(void)
{
    active_checkpoint_slot = -1;
    slot_meta_valid = false;
    slot_occupied_mask = 0;
    diag_cache_mask = 0;
}

static int remove_if_exists(const char *name)
{
    int rc = lfs_remove(&journal_fs, name);
    return rc == LFS_ERR_NOENT ? 0 : rc;
}

int volume_close(void)
{
    if (!journal_mounted) {
        return LFS_ERR_INVAL;
    }
    journal_mounted = false;
    reset_mount_state();
    int rc = lfs_unmount(&journal_fs);
    invalidate_flash_cache();
    return rc;
}

int volume_open(void)
{
    // 持久化模式只挂载已验证初始化过的非空分区，绝不自动格式化
    if (journal_mounted || strcmp(flash_probe(), "nonblank") != 0) {
        return LFS_ERR_INVAL;
    }

    invalidate_flash_cache();
    reset_mount_state();

    journal_cfg = flash_geometry;
    journal_cfg.read_buffer = lfs_read_buf;
    journal_cfg.prog_buffer = lfs_prog_buf;
    journal_cfg.lookahead_buffer = lfs_lookahead_buf;
    journal_cfg.compact_thresh = METADATA_COMPACT_THRESH;
    journal_cfg.inline_max = (lfs_size_t)-1;

    cache_enabled = true;
    int rc = lfs_mount(&journal_fs, &journal_cfg);
    if (rc != 0) {
        invalidate_flash_cache();
        return rc;
    }
    journal_mounted = true;

    // 校验基准文件完整性，确认文件系统未损坏
    rc = verify_ndjson_batch(&journal_fs, BENCH_BASE_FILE);
    if (rc == 0) {
        journal_cfg.context = &journal_fs;
        // 清理上次回收阶段掉电遗留的 "confirmed" 墓碑文件与未提交的 "seal.tmp"
        rc = remove_if_exists(VOLUME_TOMBSTONE_FILE);
    }
    if (rc == 0) {
        rc = remove_if_exists(VOLUME_TEMP_FILE);
    }
    if (rc == 0) {
        // 仅在检测到残留的临时根属性时才执行删除，避免每次正常启动额外写 Flash
        int attr_rc = lfs_getattr(&journal_fs, "/", ATTR_COMPACT_PAD, NULL, 0);
        if (attr_rc >= 0) {
            rc = lfs_removeattr(&journal_fs, "/", ATTR_COMPACT_PAD);
        } else if (attr_rc != LFS_ERR_NOATTR) {
            rc = attr_rc;
        }
    }
    if (rc == 0) {
        // 一次性扫描 4 个槽位与旧诊断缓存占用状态，使后续前台写入前实现 0 Flash 读校验；
        // 若新建空槽位时在 lfs_file_opencfg(O_CREAT) 与 lfs_file_close() 之间掉电，会遗留 0 字节
        // 未提交占位项（合法 Volume 帧至少 207 字节），启动恢复时清理为干净空槽。
        for (unsigned i = 0; i < LOG_CAPACITY; ++i) {
            struct lfs_info info;
            int st = lfs_stat(&journal_fs, volume_slot_names[i], &info);
            if (st == 0) {
                if (info.type == LFS_TYPE_REG && info.size == 0) {
                    rc = lfs_remove(&journal_fs, volume_slot_names[i]);
                    if (rc != 0) {
                        break;
                    }
                } else {
                    slot_occupied_mask |= (uint8_t)(1u << i);
                }
            } else if (st != LFS_ERR_NOENT) {
                rc = st;
                break;
            }
            st = lfs_stat(&journal_fs, diag_batch_names[i], &info);
            if (st == 0) {
                diag_cache_mask |= (uint8_t)(1u << i);
            } else if (st != LFS_ERR_NOENT) {
                rc = st;
                break;
            }
        }
        if (rc == 0) {
            slot_meta_valid = true;
        }
    }
    if (rc != 0) {
        volume_close();
    }
    return rc;
}

int volume_load(unsigned slot, Volume *out)
{
    if (!journal_mounted || slot >= LOG_CAPACITY) {
        return LFS_ERR_INVAL;
    }

    lfs_file_t file;
    struct lfs_file_config file_cfg = {.buffer = lfs_file_buf};
    int rc = lfs_file_opencfg(&journal_fs, &file, volume_slot_names[slot], LFS_O_RDONLY, &file_cfg);
    if (rc != 0) {
        return rc;
    }

    lfs_ssize_t bytes_read = lfs_file_read(&journal_fs, &file, wire_buf, sizeof(wire_buf));
    lfs_soff_t file_size = lfs_file_size(&journal_fs, &file);
    rc = lfs_file_close(&journal_fs, &file);
    if (rc != 0) {
        return rc;
    }
    if (bytes_read < 0) {
        return (int)bytes_read;
    }
    if (bytes_read != file_size || !decode_volume(wire_buf, (size_t)bytes_read, out)) {
#if COLDCHAIN_FAULT_POWER_CUT
        osal_printk("Coldchain: fault=power_cut_recovery slot=%u file_bytes=%d action=remove\r\n",
                    slot, (int)file_size);
        (void)lfs_remove(&journal_fs, volume_slot_names[slot]);
        slot_occupied_mask &= (uint8_t)~(1u << slot);
        return LFS_ERR_NOENT;
#else
        return LFS_ERR_CORRUPT;
#endif
    }
    return 0;
}

static CheckpointMeta volume_meta(const Volume *v)
{
    CheckpointMeta m;
    memcpy(m.device, v->device, sizeof(m.device));
    memcpy(m.boot, v->boot, sizeof(m.boot));
    memcpy(m.volume, v->volume, sizeof(m.volume));
    memcpy(m.batch, v->batch, sizeof(m.batch));
    m.count = v->count;
    return m;
}

// 检查待写入的新快照是否是同槽位已存在快照的合法增量扩展。
static bool can_extend_slot(unsigned slot, const CheckpointMeta *cur, const Volume *next)
{
    return active_checkpoint_slot == (int)slot &&
           cur->count < next->count &&
           strcmp(next->volume, cur->volume) == 0 &&
           strcmp(next->batch, cur->batch) == 0 &&
           strcmp(next->boot, cur->boot) == 0 &&
           strcmp(next->device, cur->device) == 0;
}

// 同时丢弃 LittleFS 读缓存和块镜像，元数据与有效载荷都从 Flash 重新读取。
static int volume_load_physical(unsigned slot, Volume *out)
{
    journal_fs.rcache.block = (lfs_block_t)-1;
    cache_valid_mask = 0;
    return volume_load(slot, out);
}

// 写入运输卷前，若同槽位还留有旧诊断缓存 batch{slot+1}.ndjson，先校验其完整性再删除腾出空间。
static int reclaim_diag_cache_slot(unsigned slot)
{
    struct lfs_info info;
    int rc = lfs_stat(&journal_fs, diag_batch_names[slot], &info);
    if (rc == LFS_ERR_NOENT) {
        return 0;
    }
    if (rc != 0) {
        return rc;
    }

    rc = verify_ndjson_batch(&journal_fs, diag_batch_names[slot]);
    if (rc != 0) {
        return rc;
    }
    return lfs_remove(&journal_fs, diag_batch_names[slot]);
}

// 显式绕过 Write-Through 块缓存，直接从物理 SPI NOR Flash 分块回读并与预期字节流逐字节比对。
static int verify_temp_volume(const uint8_t *expected, size_t expected_len)
{
    lfs_file_t file;
    struct lfs_file_config cfg = {.buffer = lfs_file_buf};
    int rc = lfs_file_opencfg(&journal_fs, &file, VOLUME_TEMP_FILE, LFS_O_RDONLY, &cfg);
    if (rc != 0) {
        return rc;
    }
    lfs_soff_t size = lfs_file_size(&journal_fs, &file);
    // 临时卷禁用内联，数据始终位于独立块。丢弃 LittleFS 自身的读缓存后直读。
    if (size < 0 || (size_t)size != expected_len || (file.flags & LFS_F_INLINE)) {
        lfs_file_close(&journal_fs, &file);
        return size < 0 ? (int)size : LFS_ERR_CORRUPT;
    }
    journal_fs.rcache.block = (lfs_block_t)-1;
    bypass_cache_read = true;
    uint8_t chunk[256];
    size_t offset = 0;
    bool mismatch = false;
    while (offset < expected_len) {
        size_t want = expected_len - offset;
        if (want > sizeof(chunk)) {
            want = sizeof(chunk);
        }
        lfs_ssize_t got = lfs_file_read(&journal_fs, &file, chunk, want);
        if (got < 0) {
            rc = (int)got;
            break;
        }
        if ((size_t)got != want || memcmp(chunk, expected + offset, want) != 0) {
            mismatch = true;
            break;
        }
        offset += want;
    }
    bypass_cache_read = false;

    int close_rc = lfs_file_close(&journal_fs, &file);
    if (rc != 0) {
        return rc;
    }
    if (close_rc != 0) {
        return close_rc;
    }
    return mismatch ? LFS_ERR_CORRUPT : 0;
}

#if COLDCHAIN_FAULT_POWER_CUT
// 故障注入：不写临时文件、不做原子重命名，直接截断覆写已有目标槽位。
// 只同步写入半卷，等待 UART 排空后再触发芯片复位，模拟写日志中途突发断电。
static int fault_power_cut_write(unsigned slot, const Volume *data, size_t length)
{
    lfs_file_t file;
    struct lfs_file_config file_cfg = {.buffer = lfs_file_buf};
    int rc = lfs_file_opencfg(&journal_fs, &file, volume_slot_names[slot],
                              LFS_O_WRONLY | LFS_O_CREAT | LFS_O_TRUNC, &file_cfg);
    if (rc != 0) {
        return rc;
    }
    size_t partial = length / 2;
    lfs_ssize_t written = lfs_file_write(&journal_fs, &file, wire_buf, partial);
    if (written < 0) {
        (void)lfs_file_close(&journal_fs, &file);
        return (int)written;
    }
    rc = lfs_file_sync(&journal_fs, &file);
    if (rc != 0) {
        (void)lfs_file_close(&journal_fs, &file);
        return rc;
    }
    osal_printk("Coldchain: fault=power_cut_write slot=%u prev_samples=%u samples=%u total_bytes=%u written_bytes=%u\r\n",
                slot, active_checkpoint_meta.count, (unsigned)data->count,
                (unsigned)length, (unsigned)written);
    uapi_systick_delay_ms(30);
    hal_reboot_chip();
    for (;;) {
    }
}
#endif

/*
 * 原子写入日志卷（供 10s/20s 检查点快照与 30s 封卷共用）：
 *   步骤 1：依据内存态槽位缓存（异常时回退读盘）校验槽位占用与单调检查点扩展
 *   步骤 2：序列化为 V1 小端帧（内置魔数、长度与 CRC32）
 *   步骤 3：若存在同槽位旧诊断缓存则校验后释放块空间（保留基准文件 bench.ndjson）
 *   步骤 4：写入独立临时文件，保留旧快照
 *   步骤 5：物理回读校验成功后原子替换
 */
static int write_volume_atomic(unsigned slot, Volume *data, bool seal)
{
    if (!journal_mounted || slot >= LOG_CAPACITY) {
        return LFS_ERR_INVAL;
    }

    // 步骤 1：槽位占用与增量合法性守卫
    int rc = 0;
    uint8_t slot_bit = (uint8_t)(1u << slot);
    if (slot_meta_valid) {
        if ((slot_occupied_mask & slot_bit) != 0 &&
            !can_extend_slot(slot, &active_checkpoint_meta, data)) {
            return LFS_ERR_EXIST;
        }
    } else {
        rc = volume_load(slot, &verify_buf);
        if (rc != 0 && rc != LFS_ERR_NOENT) {
            return rc;
        }
        CheckpointMeta existing = volume_meta(&verify_buf);
        if (rc == 0 && !can_extend_slot(slot, &existing, data)) {
            return LFS_ERR_EXIST;
        }
    }

    // 步骤 2：编码为带魔数、长度和 CRC32 的规范小端帧
    size_t length = encode_volume(wire_buf, data);
    if (length == 0) {
        return LFS_ERR_INVAL;
    }

    // 步骤 3：仅在存在同槽位旧诊断缓存（或索引未就绪）时执行清理
    if (!slot_meta_valid || (diag_cache_mask & slot_bit) != 0) {
        rc = reclaim_diag_cache_slot(slot);
        if (rc != 0) {
            goto fail;
        }
        diag_cache_mask &= (uint8_t)~slot_bit;
    }

#if COLDCHAIN_FAULT_POWER_CUT
    // 第 10s 检查点先正常原子落盘，第 20s 增量覆写同一槽位时注入非原子就地半写 + 芯片复位，
    // 同时复现文件截断与“先前已提交的 10s 快照被连带毁坏”的现象。
    if (!seal && active_checkpoint_slot == (int)slot) {
        rc = fault_power_cut_write(slot, data, length);
        if (rc != 0) {
            goto fail;
        }
    }
#endif

    // 即使底层驱动误报成功，校验失败也只能污染临时文件。
    lfs_file_t file;
    struct lfs_file_config file_cfg = {.buffer = lfs_file_buf};
    rc = lfs_file_opencfg(&journal_fs, &file, VOLUME_TEMP_FILE,
                          LFS_O_WRONLY | LFS_O_CREAT | LFS_O_TRUNC, &file_cfg);
    if (rc != 0) {
        goto fail;
    }
    lfs_ssize_t written = lfs_file_write(&journal_fs, &file, wire_buf, length);
    rc = lfs_file_close(&journal_fs, &file);
    if (rc != 0) {
        goto fail;
    }
    if (written < 0) {
        rc = (int)written;
        goto fail;
    }
    if ((size_t)written != length) {
        rc = LFS_ERR_IO;
        goto fail;
    }

    // 步骤 5：绕过块缓存直读物理 Flash 并与 wire_buf 执行逐字节比对
    rc = verify_temp_volume(wire_buf, length);
    if (rc == 0) {
        rc = lfs_rename(&journal_fs, VOLUME_TEMP_FILE, volume_slot_names[slot]);
    }
    if (rc != 0) {
        goto fail;
    }

    // 封卷后清除在写标记；快照阶段保留该槽位与元数据快照允许继续追加后续 10 秒数据
    slot_occupied_mask |= slot_bit;
    if (seal) {
        active_checkpoint_slot = -1;
    } else {
        active_checkpoint_slot = (int)slot;
        active_checkpoint_meta = volume_meta(data);
    }
    return 0;

fail:
    slot_meta_valid = false;
    return rc;
}

int volume_checkpoint(unsigned slot, Volume *data)
{
    return write_volume_atomic(slot, data, false);
}

int volume_save(unsigned slot, Volume *data)
{
    return write_volume_atomic(slot, data, true);
}

// 当窗口尾部缺样而上次 10s/20s 快照已是完整内容时，直接回读核验并结束在写状态，无需重复写盘。
int volume_finish_checkpoint(unsigned slot, Volume *data)
{
    if (active_checkpoint_slot != (int)slot) {
        return LFS_ERR_INVAL;
    }
    int rc = volume_load_physical(slot, &verify_buf);
    if (rc != 0) {
        return rc;
    }
    if (verify_buf.count != data->count || strcmp(verify_buf.volume, data->volume) != 0) {
        return LFS_ERR_CORRUPT;
    }
    *data = verify_buf;
    active_checkpoint_slot = -1;
    return 0;
}

// 收到云端整卷入库确认后执行回收：逐字节核对磁盘内容与预期卷完全一致，再经墓碑原子删除。
int volume_retire(unsigned slot, const Volume *expected)
{
    // 禁止回收正在增量写入中的未封卷槽位
    if (active_checkpoint_slot == (int)slot) {
        return LFS_ERR_INVAL;
    }

    int rc = volume_load_physical(slot, &verify_buf);
    if (rc != 0) {
        return rc;
    }

    // 将磁盘解码结果与内存预期卷分别重新规范编码，执行逐字节比对（比仅比对 CRC 更严格）
    static uint8_t disk_encoded[sizeof(wire_buf)];
    size_t disk_len = encode_volume(wire_buf, &verify_buf);
    if (disk_len == 0) {
        return LFS_ERR_CORRUPT;
    }
    memcpy(disk_encoded, wire_buf, disk_len);

    verify_buf = *expected;
    size_t expected_len = encode_volume(wire_buf, &verify_buf);
    if (expected_len != disk_len || memcmp(disk_encoded, wire_buf, disk_len) != 0) {
        return LFS_ERR_INVAL;
    }

    // 两阶段回收：先原子重命名为墓碑文件持久化“已确认回收”决定，再删除墓碑释放空间
    rc = lfs_rename(&journal_fs, volume_slot_names[slot], VOLUME_TOMBSTONE_FILE);
    if (rc != 0) {
        slot_meta_valid = false;
        return rc;
    }
    rc = lfs_remove(&journal_fs, VOLUME_TOMBSTONE_FILE);
    if (rc != 0) {
        slot_meta_valid = false;
        return rc;
    }
    slot_occupied_mask &= (uint8_t)~(1u << slot);
    return 0;
}

static int mark_used_block_cb(void *ctx, lfs_block_t block)
{
    uint8_t *used_mask = ctx;
    if (block < BLOCK_COUNT) {
        *used_mask |= (uint8_t)(1u << block);
    }
    return 0;
}

/*
 * 空闲态后台擦写分离维护：
 *   1. 调用 lfs_fs_gc() 在根元数据超过 METADATA_COMPACT_THRESH (2048 B) 时提前完成后台预压缩，
 *      同时填充 lookahead 空闲块位图，避免前台写入遇到 23 ms 压缩尖峰并压低元数据扫描上限；
 *   2. 通过公开 API lfs_fs_traverse() 精确枚举全部在用块，仅对绝对未被引用且尚未预擦除的
 *      空闲块逐块执行预擦除，写入 erased_blocks_mask 供下次前台写入 0 ms 命中。
 */
int volume_maintain(void)
{
    if (!journal_mounted || !journal_cfg.context) {
        return LFS_ERR_INVAL;
    }

    int rc = lfs_fs_gc(&journal_fs);
    if (rc != 0) {
        slot_meta_valid = false;
        return rc;
    }

    uint8_t used_mask = 0;
    rc = lfs_fs_traverse(&journal_fs, mark_used_block_cb, &used_mask);
    if (rc != 0) {
        return rc;
    }

    for (lfs_block_t b = 0; b < BLOCK_COUNT; ++b) {
        uint8_t bit = (uint8_t)(1u << b);
        if ((used_mask & bit) == 0 && (erased_blocks_mask & bit) == 0) {
            rc = flash_erase_block(&journal_cfg, b);
            if (rc != 0) {
                return rc;
            }
        }
    }
    return 0;
}

/* ========================== 运输批次状态 A/B 双区存储 ========================== */

// 读取 A 区（zone = 0，属性 10）或 B 区（zone = 1，属性 11）中的运输状态记录。
// 约定：偶数版本号写 A 区，奇数版本号写 B 区，因此校验时必须满足 (version & 1) == zone。
static int read_trip_zone(unsigned zone, Trip *out)
{
    int bytes_read = lfs_getattr(&journal_fs, "/", (uint8_t)(ATTR_TRIP_ZONE_BASE + zone),
                                 wire_buf, TRIP_BYTES);
    if (bytes_read < 0) {
        return bytes_read;
    }
    if (bytes_read != TRIP_BYTES || !decode_trip(wire_buf, out) || (out->version & 1u) != zone) {
        return LFS_ERR_CORRUPT;
    }
    return 0;
}

/*
 * 从 A/B 双区加载最新的有效运输状态：
 *   - 任一区发生底层 I/O 错误（非 NOATTR / CORRUPT） -> 直接返回底层错误
 *   - A、B 均有效     -> 选取 version 更大的较新记录
 *   - 仅 A 区有效     -> 选取 A 区（B 区可能尚未写入或写入途中掉电损坏）
 *   - 仅 B 区有效     -> 选取 B 区（A 区可能尚未写入或写入途中掉电损坏）
 *   - A、B 均不存在   -> 首次使用，返回全 0 初始空闲状态（version = 0）
 *   - 其余（双区均损坏，或一区损坏另一区缺失） -> 返回 LFS_ERR_CORRUPT
 */
int trip_load(Trip *out)
{
    if (!journal_mounted) {
        return LFS_ERR_INVAL;
    }

    Trip zones[2] = {0};
    int rcs[2];
    for (unsigned z = 0; z < 2; ++z) {
        rcs[z] = read_trip_zone(z, &zones[z]);
        // 若出现硬件 I/O 等非预期错误，绝不掩盖，立即向上报告
        if (rcs[z] != 0 && rcs[z] != LFS_ERR_NOATTR && rcs[z] != LFS_ERR_CORRUPT) {
            return rcs[z];
        }
    }

    bool valid0 = (rcs[0] == 0), valid1 = (rcs[1] == 0);
    if (valid0 || valid1) {
        *out = (valid0 && (!valid1 || zones[0].version > zones[1].version)) ? zones[0] : zones[1];
        return 0;
    }
    if (rcs[0] == LFS_ERR_NOATTR && rcs[1] == LFS_ERR_NOATTR) {
        *out = (Trip){0};
        return 0;
    }
    return LFS_ERR_CORRUPT;
}

// 交替写入下一版本号的运输状态到对应分区（version & 1），落盘后立即回读复核。
int trip_save(const Trip *next)
{
    Trip current;
    int rc = trip_load(&current);
    if (rc != 0) {
        return rc;
    }

    // 版本号必须严格按 +1 递增，且字符串末尾必须带 '\0'
    if (next->version == 0 || next->version != current.version + 1 ||
        next->batch[24] != '\0' || next->operation[32] != '\0') {
        return LFS_ERR_INVAL;
    }

    encode_trip(wire_buf, next);
    uint8_t target_attr = (uint8_t)(ATTR_TRIP_ZONE_BASE + (next->version & 1u));
    rc = lfs_setattr(&journal_fs, "/", target_attr, wire_buf, TRIP_BYTES);
    if (rc != 0) {
        return rc;
    }

    // 写入完成后立即经由 trip_load 回读，确认新版本已生效且内容一致
    Trip readback;
    rc = trip_load(&readback);
    if (rc != 0) {
        return rc;
    }
    bool matched = readback.version == next->version &&
                   readback.effective == next->effective &&
                   strcmp(readback.operation, next->operation) == 0 &&
                   strcmp(readback.batch, next->batch) == 0;
    return matched ? 0 : LFS_ERR_CORRUPT;
}
