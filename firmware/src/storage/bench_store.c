/*
 * 板载 Flash 用户保留区（0x30，32 KiB）上的 LittleFS 掉电安全存储实现。
 *
 * 空间几何布局（共 8 个 4 KiB 擦除块）：
 *   +-----------+-----------+-------------------+--------------------------+---------------+
 *   | 块 0 ~ 1  |   块 2    |     块 3 ~ 6      |           块 7           |               |
 *   | 根目录元  | 基准文件  | 4 个日志卷槽位    | 写时复制临时块           | (由 LittleFS  |
 *   | 数据双块  | bench     | pending0~3 或     | seal.tmp /               |  动态磨损均衡)|
 *   |           | .ndjson   | batch1~4.ndjson   | bench-next.tmp           |               |
 *   +-----------+-----------+-------------------+--------------------------+---------------+
 *
 * 掉电一致性核心保障：
 * 1. 只读挂载防误写：cfg.context 为 NULL 时，底层 program/erase 直接拒绝任何写入或擦除。
 * 2. 挂载失败绝不自动格式化：避免异常掉电或分区错配时静默清空历史追溯数据。
 * 3. 写临时文件 + CRC 校验 + 原子重命名：日志卷先完整写入临时文件并关闭同步，再用
 *    lfs_rename 原子替换目标槽位；重命名之前任意时刻断电，旧文件仍保持完整可读。
 * 4. A/B 双区交替存储：关键运输状态 Trip 交替写入根目录属性 10（A 区）与 11（B 区），
 *    带单调版本号和 CRC32，重启恢复时选取校验通过且版本号更高的一区。
 * 5. 两阶段确认回收：收到云端整卷确认后，先读盘逐字节比对规范编码，再原子重命名为
 *    墓碑文件 "confirmed"，最后删除墓碑文件；重启时会继续清理残留墓碑。
 */

#include "journal_codec.h"
#include "bench_store.h"
#include "flash_probe.h"
#include "tracker_log.h"
#include "sfc.h"
#include "osal_debug.h"
#include <string.h>

#define BLOCK_SIZE            4096u
#define BLOCK_COUNT           (USER_SIZE / BLOCK_SIZE)

// LittleFS 文件名常量
#define BENCH_BASE_FILE       "bench.ndjson"
#define BATCH_TEMP_FILE       "bench-next.tmp"
#define VOLUME_TEMP_FILE      "seal.tmp"
#define VOLUME_TOMBSTONE_FILE "confirmed"

// LittleFS 自定义扩展属性编号（用于将元数据和文件原子提交）
#define ATTR_BATCH_CRC        1u   // NDJSON 批次文件内容 CRC32
#define ATTR_BATCH_GENERATION 2u   // 诊断循环日志单调递增代号
#define ATTR_TRIP_ZONE_BASE   10u  // A/B 双区起始编号：10 对应偶数版本（A 区），11 对应奇数版本（B 区）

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
    unsigned addr = USER_OFFSET + block * BLOCK_SIZE + off;
    return map_flash_result(uapi_sfc_reg_read(addr, buf, n), addr);
}

static int flash_prog_block(const struct lfs_config *c, lfs_block_t block, lfs_off_t off,
                            const void *buf, lfs_size_t n)
{
    // 写保护守卫：只有显式设置 c->context 授权写模式后，才允许编程 Flash。
    if (!c->context || !block_range_valid(block, off, n)) {
        return LFS_ERR_INVAL;
    }
    unsigned addr = USER_OFFSET + block * BLOCK_SIZE + off;
    return map_flash_result(uapi_sfc_reg_write(addr, (uint8_t *)buf, n), addr);
}

static int flash_erase_block(const struct lfs_config *c, lfs_block_t block)
{
    // 擦除保护守卫：只读挂载下绝不允许擦除任何 Flash 块。
    if (!c->context || block >= BLOCK_COUNT) {
        return LFS_ERR_INVAL;
    }
    unsigned addr = USER_OFFSET + block * BLOCK_SIZE;
    return map_flash_result(uapi_sfc_reg_erase(addr, BLOCK_SIZE), addr);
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
    .block_cycles = 100
};

/* ========================== 诊断 NDJSON 批次文件读写与校验 ========================== */

// 将一个 10 秒窗口序列化为 NDJSON 文件，并把内容 CRC 与代号作为文件属性一并原子提交。
static int create_ndjson_batch(lfs_t *fs, const char *name, const Config *config,
                               const Window *w, uint32_t generation)
{
    char line[768];
    uint32_t crc = UINT32_MAX;
    size_t total_bytes = 0;

    // 预扫描计算总字节数和预期 CRC，提前拒绝超过单块 4 KiB 的异常窗口
    for (size_t i = 0; i < w->count; ++i) {
        size_t len = sample_json(config, &w->ticks[i].sample, line, sizeof(line));
        if (len == 0) {
            return LFS_ERR_INVAL;
        }
        line[len] = '\n';
        total_bytes += len + 1;
        if (total_bytes > BLOCK_SIZE) {
            return LFS_ERR_FBIG;
        }
        crc = lfs_crc(crc, line, len + 1);
    }

    // 通过 lfs_file_opencfg 绑定扩展属性：关闭文件时，数据与 CRC/代号属性一次性原子提交
    struct lfs_attr attrs[] = {
        {.type = ATTR_BATCH_CRC, .buffer = &crc, .size = sizeof(crc)},
        {.type = ATTR_BATCH_GENERATION, .buffer = &generation, .size = sizeof(generation)}
    };
    struct lfs_file_config file_cfg = {.attrs = attrs, .attr_count = 2};

    lfs_file_t file;
    int rc = lfs_file_opencfg(fs, &file, name, LFS_O_WRONLY | LFS_O_CREAT | LFS_O_EXCL, &file_cfg);
    if (rc != 0) {
        return rc;
    }

    rc = log_window(fs, &file, config, w, line, sizeof(line));
    int close_rc = lfs_file_close(fs, &file);
    return rc != 0 ? rc : close_rc;
}

// 逐块读回 NDJSON 文件，核对总行数（固定 10 行）和 CRC32 属性是否完全一致。
static int verify_ndjson_batch(lfs_t *fs, const char *name, BenchReport *report)
{
    uint32_t expected_crc = 0;
    int rc = lfs_getattr(fs, name, ATTR_BATCH_CRC, &expected_crc, sizeof(expected_crc));
    if (rc < 0) {
        return rc;
    }
    if (rc != (int)sizeof(expected_crc)) {
        return LFS_ERR_CORRUPT;
    }

    lfs_file_t file;
    rc = lfs_file_open(fs, &file, name, LFS_O_RDONLY);
    if (rc != 0) {
        return rc;
    }

    unsigned line_count = 0;
    BenchReport result = {.bytes = 0, .crc = UINT32_MAX};
    for (;;) {
        uint8_t chunk[256];
        rc = lfs_file_read(fs, &file, chunk, sizeof(chunk));
        if (rc <= 0) {
            break;
        }
        result.crc = lfs_crc(result.crc, chunk, (size_t)rc);
        result.bytes += (unsigned)rc;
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
    if (line_count != 10 || result.crc != expected_crc) {
        return LFS_ERR_CORRUPT;
    }

    *report = result;
    return 0;
}

int bench_store(const Config *config, const Window *window, BenchReport *report)
{
    struct lfs_config cfg = flash_geometry;
    lfs_t fs;
    const char *flash_state = flash_probe();

    if (window != NULL) {
        // 初始化路径：只允许在全新空白的用户区，用连续的 0..9 无事件采样建立文件系统
        if (strcmp(flash_state, "blank") != 0 || window->count != 10) {
            return LFS_ERR_INVAL;
        }
        for (size_t i = 0; i < 10; ++i) {
            if (window->ticks[i].sample.seq != i || window->ticks[i].has_event) {
                return LFS_ERR_INVAL;
            }
        }

        // 仅在首次初始化空白分区时临时开启写授权
        cfg.context = &fs;
        int rc = lfs_format(&fs, &cfg);
        if (rc != 0) {
            return rc;
        }
        rc = lfs_mount(&fs, &cfg);
        if (rc != 0) {
            return rc;
        }
        rc = create_ndjson_batch(&fs, BENCH_BASE_FILE, config, window, 0);
        int unmount_rc = lfs_unmount(&fs);
        if (rc != 0) {
            return rc;
        }
        if (unmount_rc != 0) {
            return unmount_rc;
        }

        // 关闭写授权，随后以严格只读方式重新挂载并回读校验
        cfg.context = NULL;
    } else if (strcmp(flash_state, "nonblank") != 0) {
        return LFS_ERR_INVAL;
    }

    int rc = lfs_mount(&fs, &cfg);
    if (rc != 0) {
        return rc;
    }
    rc = verify_ndjson_batch(&fs, BENCH_BASE_FILE, report);
    int unmount_rc = lfs_unmount(&fs);
    return rc != 0 ? rc : unmount_rc;
}

/* ========================== 诊断循环日志（4 槽位轮转） ========================== */

static const char *const diag_batch_names[LOG_CAPACITY] = {
    "batch1.ndjson", "batch2.ndjson", "batch3.ndjson", "batch4.ndjson"
};

// 扫描并校验基准文件与最多 4 个诊断批次文件，核对代号连续性以及剩余可用块数。
static int scan_diag_batches(lfs_t *fs, BatchLog *log)
{
    BenchReport base_report;
    int rc = verify_ndjson_batch(fs, BENCH_BASE_FILE, &base_report);
    if (rc != 0) {
        return rc;
    }

    *log = (BatchLog){0};
    uint32_t oldest_gen = UINT32_MAX;

    for (unsigned i = 0; i < LOG_CAPACITY; ++i) {
        struct lfs_info info;
        rc = lfs_stat(fs, diag_batch_names[i], &info);
        if (rc == LFS_ERR_NOENT) {
            continue;
        }
        if (rc != 0) {
            return rc;
        }
        // 批次文件必须按槽位 0..count-1 紧密排布，不允许中间缺失
        if (log->count != i || info.type != LFS_TYPE_REG) {
            return LFS_ERR_CORRUPT;
        }

        rc = verify_ndjson_batch(fs, diag_batch_names[i], &log->files[i]);
        if (rc != 0) {
            return rc;
        }

        uint32_t gen = 0;
        rc = lfs_getattr(fs, diag_batch_names[i], ATTR_BATCH_GENERATION, &gen, sizeof(gen));
        if (rc < 0) {
            return rc;
        }
        if (rc != (int)sizeof(gen)) {
            return LFS_ERR_CORRUPT;
        }
        // 第 gen 代必须严格落在槽位 (gen - 1) % LOG_CAPACITY
        if (gen == 0 || (gen - 1) % LOG_CAPACITY != i) {
            return LFS_ERR_CORRUPT;
        }

        if (gen > log->generation) {
            log->generation = gen;
        }
        if (gen < oldest_gen) {
            oldest_gen = gen;
        }
        ++log->count;
    }

    // 检查所有在盘批次的代号是否构成连续区间；未满 4 批时最旧代号必为 1
    if (log->count > 0) {
        bool contiguous = (log->generation - oldest_gen) == (log->count - 1);
        bool valid_start = (log->count == LOG_CAPACITY) || (oldest_gen == 1);
        if (!contiguous || !valid_start) {
            return LFS_ERR_CORRUPT;
        }
    }

    lfs_ssize_t used_blocks = lfs_fs_size(fs);
    if (used_blocks < 0) {
        return (int)used_blocks;
    }
    if ((unsigned)used_blocks > BLOCK_COUNT) {
        return LFS_ERR_CORRUPT;
    }
    log->free_blocks = BLOCK_COUNT - (unsigned)used_blocks;
    return 0;
}

// 校验待写入的诊断 10 秒窗口参数是否连续且对齐。
static bool valid_diag_window(const BatchLog *disk_state, const BatchLog *expected_state,
                              const Window *window)
{
    if (disk_state->generation == UINT32_MAX ||
        disk_state->generation != expected_state->generation ||
        disk_state->count != expected_state->count ||
        window->count != 10 ||
        window->first_seq % 10 != 0) {
        return false;
    }
    for (size_t i = 0; i < 10; ++i) {
        if (window->ticks[i].sample.seq != window->first_seq + i || window->ticks[i].has_event) {
            return false;
        }
    }
    return true;
}

int bench_batches(BatchLog *log, const Config *config, const Window *window)
{
    if (strcmp(flash_probe(), "nonblank") != 0) {
        return LFS_ERR_INVAL;
    }

    struct lfs_config cfg = flash_geometry;
    lfs_t fs;
    int rc = lfs_mount(&fs, &cfg);
    if (rc != 0) {
        return rc;
    }

    BatchLog current;
    rc = scan_diag_batches(&fs, &current);

    if (rc == 0 && window != NULL) {
        if (!valid_diag_window(&current, log, window)) {
            rc = LFS_ERR_INVAL;
        } else {
            // 按环形覆盖策略计算目标槽位（最旧批次将被原子替换）
            unsigned target_slot = current.generation % LOG_CAPACITY;
            Config batch_cfg = *config;
            char volume_name[] = "batch1";
            volume_name[5] = (char)('1' + target_slot);
            batch_cfg.volume = volume_name;

            cfg.context = &fs;

            // 先清理上次掉电可能残留的临时文件，再完整写入并校验临时文件，最后原子重命名
            rc = lfs_remove(&fs, BATCH_TEMP_FILE);
            if (rc == LFS_ERR_NOENT) {
                rc = 0;
            }
            if (rc == 0) {
                rc = create_ndjson_batch(&fs, BATCH_TEMP_FILE, &batch_cfg, window,
                                         current.generation + 1);
            }
            BenchReport verify_tmp;
            if (rc == 0) {
                rc = verify_ndjson_batch(&fs, BATCH_TEMP_FILE, &verify_tmp);
            }
            if (rc == 0) {
                rc = lfs_rename(&fs, BATCH_TEMP_FILE, diag_batch_names[target_slot]);
            }

            cfg.context = NULL;
        }
    }

    int unmount_rc = lfs_unmount(&fs);
    if (rc != 0) {
        return rc;
    }
    if (unmount_rc != 0) {
        return unmount_rc;
    }

    // 写入完成后，以只读模式重新挂载并全盘重扫，确认新代号已稳定落盘
    if (window != NULL) {
        uint32_t expected_gen = current.generation + 1;
        rc = lfs_mount(&fs, &cfg);
        if (rc != 0) {
            return rc;
        }
        rc = scan_diag_batches(&fs, &current);
        unmount_rc = lfs_unmount(&fs);
        if (rc != 0) {
            return rc;
        }
        if (unmount_rc != 0) {
            return unmount_rc;
        }
        if (current.generation != expected_gen) {
            return LFS_ERR_CORRUPT;
        }
    }

    *log = current;
    return 0;
}

/* ========================== 持久化日志卷（pending0 ~ pending3） ========================== */

_Static_assert(sizeof(Volume) <= BLOCK_SIZE, "Volume 结构体体积不应超过单个 Flash 块");

static lfs_t journal_fs;
static struct lfs_config journal_cfg;
static bool journal_mounted;

// 记录当前挂载周期内“正在进行 10s/20s 快照增量写入”的槽位号；-1 表示无在写槽位。
// 重启重新挂载后恒为 -1，确保重启前未封卷的快照一律被视为已完成短卷，不会被续写污染。
static int active_checkpoint_slot = -1;

static const char *const volume_slot_names[LOG_CAPACITY] = {
    "pending0", "pending1", "pending2", "pending3"
};

// 静态复用的编解码缓冲区与回读校验结构体，避免在任务栈上分配数 KiB 大对象
static uint8_t wire_buf[JOURNAL_CAPACITY];
static Volume verify_buf;

int volume_close(void)
{
    if (!journal_mounted) {
        return LFS_ERR_INVAL;
    }
    journal_mounted = false;
    return lfs_unmount(&journal_fs);
}

int volume_open(void)
{
    // 持久化模式只挂载已验证初始化过的非空分区，绝不自动格式化
    if (journal_mounted || strcmp(flash_probe(), "nonblank") != 0) {
        return LFS_ERR_INVAL;
    }

    journal_cfg = flash_geometry;
    int rc = lfs_mount(&journal_fs, &journal_cfg);
    if (rc != 0) {
        return rc;
    }
    journal_mounted = true;
    active_checkpoint_slot = -1;

    // 校验基准文件完整性，确认文件系统未损坏
    BenchReport base_report;
    rc = verify_ndjson_batch(&journal_fs, BENCH_BASE_FILE, &base_report);
    if (rc == 0) {
        journal_cfg.context = &journal_fs;
        // 清理上次回收阶段重命名成功但尚未删除即掉电遗留的 "confirmed" 墓碑文件
        rc = lfs_remove(&journal_fs, VOLUME_TOMBSTONE_FILE);
        if (rc == LFS_ERR_NOENT) {
            rc = 0;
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
    int rc = lfs_file_open(&journal_fs, &file, volume_slot_names[slot], LFS_O_RDONLY);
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
        return LFS_ERR_CORRUPT;
    }
    return 0;
}

// 检查待写入的新快照是否是同槽位已存在快照的合法增量扩展。
static bool can_extend_existing_slot(unsigned slot, const Volume *existing, const Volume *next)
{
    return active_checkpoint_slot == (int)slot &&
           existing->count < next->count &&
           strcmp(next->volume, existing->volume) == 0 &&
           strcmp(next->batch, existing->batch) == 0 &&
           strcmp(next->boot, existing->boot) == 0 &&
           strcmp(next->device, existing->device) == 0;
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

    BenchReport old_diag;
    rc = verify_ndjson_batch(&journal_fs, diag_batch_names[slot], &old_diag);
    if (rc != 0) {
        return rc;
    }
    return lfs_remove(&journal_fs, diag_batch_names[slot]);
}

/*
 * 原子写入日志卷（供 10s/20s 检查点快照与 30s 封卷共用）：
 *   步骤 1：检查目标槽位占用情况，防止覆盖未确认旧卷或跨重启错误续写
 *   步骤 2：序列化为 V1 小端帧并记录预期 CRC32
 *   步骤 3：如存在同槽位旧诊断缓存则校验后释放块空间（保留基准文件 bench.ndjson）
 *   步骤 4：完整写入临时文件 seal.tmp 并关闭同步落盘
 *   步骤 5：使用 lfs_rename 原子替换 pending{slot}（掉电一致性分界点）
 *   步骤 6：重新读盘解码并复核 CRC32，确认写入无误后更新在写槽位状态
 */
static int write_volume_atomic(unsigned slot, Volume *data, bool seal)
{
    // 步骤 1：槽位占用与增量合法性守卫
    int rc = volume_load(slot, &verify_buf);
    if (rc != 0 && rc != LFS_ERR_NOENT) {
        return rc;
    }
    if (rc == 0 && !can_extend_existing_slot(slot, &verify_buf, data)) {
        return LFS_ERR_EXIST;
    }

    // 步骤 2：编码并计算载荷 CRC32（用于落盘后回读校验）
    size_t length = encode_volume(wire_buf, data);
    if (length == 0) {
        return LFS_ERR_INVAL;
    }
    uint32_t expected_crc = lfs_crc(UINT32_MAX, wire_buf, length - 4);

    // 步骤 3：腾出同槽位的旧诊断缓存（若有）
    rc = reclaim_diag_cache_slot(slot);
    if (rc != 0) {
        return rc;
    }

    // 步骤 4：写入临时文件并关闭同步落盘
    lfs_file_t file;
    rc = lfs_file_open(&journal_fs, &file, VOLUME_TEMP_FILE,
                       LFS_O_WRONLY | LFS_O_CREAT | LFS_O_TRUNC);
    if (rc != 0) {
        return rc;
    }
    lfs_ssize_t written = lfs_file_write(&journal_fs, &file, wire_buf, length);
    rc = lfs_file_close(&journal_fs, &file);
    if (rc != 0) {
        return rc;
    }
    if (written < 0) {
        return (int)written;
    }
    if ((size_t)written != length) {
        return LFS_ERR_IO;
    }

    // 步骤 5：原子重命名到目标槽位
    rc = lfs_rename(&journal_fs, VOLUME_TEMP_FILE, volume_slot_names[slot]);
    if (rc != 0) {
        return rc;
    }

    // 步骤 6：回读解码并复核 CRC32
    rc = volume_load(slot, &verify_buf);
    if (rc != 0) {
        return rc;
    }
    if (lfs_crc(UINT32_MAX, wire_buf, length - 4) != expected_crc) {
        return LFS_ERR_CORRUPT;
    }

    // 封卷后清除在写标记；快照阶段保留该槽位允许继续追加后续 10 秒数据
    active_checkpoint_slot = seal ? -1 : (int)slot;
    return 0;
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
    int rc = volume_load(slot, &verify_buf);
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

    int rc = volume_load(slot, &verify_buf);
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
        return rc;
    }
    return lfs_remove(&journal_fs, VOLUME_TOMBSTONE_FILE);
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

    Trip zone_a = {0};
    Trip zone_b = {0};
    int rc_a = read_trip_zone(0, &zone_a);
    int rc_b = read_trip_zone(1, &zone_b);

    // 若出现硬件 I/O 等非预期错误，绝不掩盖，立即向上报告
    if (rc_a != 0 && rc_a != LFS_ERR_NOATTR && rc_a != LFS_ERR_CORRUPT) {
        return rc_a;
    }
    if (rc_b != 0 && rc_b != LFS_ERR_NOATTR && rc_b != LFS_ERR_CORRUPT) {
        return rc_b;
    }

    bool a_valid = (rc_a == 0);
    bool b_valid = (rc_b == 0);

    if (a_valid && b_valid) {
        *out = (zone_a.version > zone_b.version) ? zone_a : zone_b;
        return 0;
    }
    if (a_valid) {
        *out = zone_a;
        return 0;
    }
    if (b_valid) {
        *out = zone_b;
        return 0;
    }
    if (rc_a == LFS_ERR_NOATTR && rc_b == LFS_ERR_NOATTR) {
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
