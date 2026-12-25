#pragma once

#include "tracker.h"

#define LOG_CAPACITY 4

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

/*
 * 底层 Flash I/O 统计（单次写入前重置，写后读取，用于串口遥测与主机端回归断言）。
 */
typedef struct {
    unsigned erases;
    unsigned progs;
    unsigned reads;
    unsigned cache_hits;
} VolumeIoStats;

void volume_io_stats_reset(void);
VolumeIoStats volume_io_stats(void);

// 持久化日志卷生命周期管理接口（打开 -> 快照/封卷 -> 读出 -> 确认后回收 -> 空闲维护 -> 关闭）
int volume_open(void);
int volume_load(unsigned slot, Volume *out);
int volume_checkpoint(unsigned slot, Volume *data);
int volume_save(unsigned slot, Volume *data);
int volume_finish_checkpoint(unsigned slot, Volume *data);
int volume_retire(unsigned slot, const Volume *expected);
int volume_maintain(void);
int volume_close(void);
