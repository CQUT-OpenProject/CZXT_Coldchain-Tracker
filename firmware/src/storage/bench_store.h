#pragma once

#include "windows.h"

/*
 * 台架基准文件校验结果（用于启动与周期自检输出字节数与 CRC）。
 */
typedef struct {
    unsigned bytes;
    uint32_t crc;
} BenchReport;

// window 为 NULL 时仅做只读校验；传入完整的首个 10 秒窗口时仅允许初始化空白分区。
int bench_store(const Config *config, const Window *window, BenchReport *report);

/*
 * Flash 用户保留区（0x30，32 KiB）共 8 个 4 KiB 块：
 *   - 2 块：LittleFS 根目录元数据对
 *   - 1 块：初始基准文件 bench.ndjson
 *   - 4 块：日志卷槽位（诊断循环日志 batch1~4.ndjson 或持久化待确认卷 pending0~3）
 *   - 1 块：原子写入时的临时暂存块（bench-next.tmp / seal.tmp）
 */
#define LOG_CAPACITY 4

typedef struct {
    BenchReport files[LOG_CAPACITY];
    uint32_t generation;
    unsigned count;
    unsigned free_blocks;
} BatchLog;

// window 为 NULL 时校验现有诊断批次文件，否则原子写入并轮转一个完整批次。
// 仅限单一存储任务调用，仅轮转 4 个诊断文件。
int bench_batches(BatchLog *log, const Config *config, const Window *window);

/*
 * 持久化模式下的单个封存卷（最多 30 条逐秒采样 + 10 条温度告警事件）。
 * 编码后可装入单个 4 KiB Flash 块；仅日志任务操作 LittleFS。
 */
typedef struct {
    char device[65], boot[17], volume[48], batch[25];
    int low10, high10;
    unsigned count, events;
    Sample samples[30];
    Event alerts[10];
} Volume;

/*
 * 当前运输批次状态（以 A/B 双区扩展属性交替持久化在 LittleFS 根目录）。
 */
typedef struct {
    uint64_t effective;   // 批次生效的 UTC 毫秒时间戳
    uint32_t version;     // 单调递增版本号（0 表示尚未开启过运输批次）
    char batch[25];       // 当前批次编号（空串表示未在运输中）
    char operation[33];   // 最近一次生效的云端操作 ID（32 位十六进制）
} Trip;

// 运输批次 A/B 双区读写接口
int trip_load(Trip *out);
int trip_save(const Trip *next);

// 持久化日志卷生命周期管理接口（打开 -> 快照/封卷 -> 读出 -> 确认后回收 -> 关闭）
int volume_open(void);
int volume_load(unsigned slot, Volume *out);
int volume_checkpoint(unsigned slot, Volume *data);
int volume_save(unsigned slot, Volume *data);
int volume_finish_checkpoint(unsigned slot, Volume *data);
int volume_retire(unsigned slot, const Volume *expected);
int volume_close(void);
