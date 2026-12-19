#pragma once
#include "windows.h"

typedef struct {
    unsigned bytes;
    uint32_t crc;
} BenchReport;

// window 为 NULL 时仅做只读校验；传入完整的首个窗口时仅允许初始化空白分区。
int bench_store(const Config *config, const Window *window, BenchReport *report);

// 共 8 个块：扣除 2 个元数据块、1 个初始 bench 文件和 1 个空闲暂存块。
#define LOG_CAPACITY 4
typedef struct {
    BenchReport files[LOG_CAPACITY];
    uint32_t generation;
    unsigned count;
    unsigned free_blocks;
} BatchLog;

// window 为 NULL 时校验现有文件，否则写入一个完整批次。
// 仅限单一存储任务调用，仅轮转 4 个诊断文件。
int bench_batches(BatchLog *log, const Config *config, const Window *window);

// 固定大小的封存卷可放入单个 4 KiB 块；仅存储任务操作 LittleFS。
typedef struct {
    char device[65], boot[17], volume[48], batch[25];
    int low10, high10;
    unsigned count, events;
    Sample samples[30];
    Event alerts[10];
} Volume;

typedef struct {
    uint64_t effective;
    uint32_t version;
    char batch[25], operation[33];
} Trip;

int trip_load(Trip *out);
int trip_save(const Trip *next);
int volume_checkpoint(unsigned slot, Volume *data);

int volume_open(void);
int volume_load(unsigned slot, Volume *out);
int volume_save(unsigned slot, Volume *data);
int volume_retire(unsigned slot, const Volume *expected);
int volume_close(void);
int volume_finish_checkpoint(unsigned slot, Volume *data);
