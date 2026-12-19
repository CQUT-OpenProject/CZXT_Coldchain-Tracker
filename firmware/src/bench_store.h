#pragma once
#include "windows.h"

typedef struct {
    unsigned bytes;
    uint32_t crc;
} BenchReport;

// NULL window only verifies. A complete first window requests blank-only setup.
int bench_store(const Config *config, const Window *window, BenchReport *report);

// 8 blocks minus 2 metadata blocks, the initial bench file and one spare.
#define LOG_CAPACITY 4
typedef struct {
    BenchReport files[LOG_CAPACITY];
    uint32_t generation;
    unsigned count;
    unsigned free_blocks;
} BatchLog;

// NULL window verifies the existing files, otherwise append one complete batch.
// Single storage task only. Rotates only the four diagnostic files.
int bench_batches(BatchLog *log, const Config *config, const Window *window);

// A fixed-size sealed volume fits one 4 KiB block. Only the storage task touches LittleFS.
typedef struct {
    char device[65], boot[17], volume[48];
    unsigned count, events;
    Sample samples[30];
    Event alerts[10];
    uint32_t crc;
} Volume;

int volume_open(void);
int volume_load(unsigned slot, Volume *out);
int volume_save(unsigned slot, Volume *data);
int volume_retire(unsigned slot, const Volume *expected);
int volume_close(void);
