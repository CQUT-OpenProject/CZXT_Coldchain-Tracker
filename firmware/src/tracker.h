#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum { DOOR_ERROR, DOOR_OPEN, DOOR_CLOSED } Door;
typedef enum { TEMP_NOT_DUE, TEMP_FAILED, TEMP_VALID } Reading;
typedef enum { ALARM_UNKNOWN, ALARM_NORMAL, ALARM_LOW, ALARM_HIGH } Alarm;
typedef enum { STORE_OK, STORE_FULL, STORE_ERROR } Storage;
typedef enum { TOO_LOW, TOO_HIGH, RECOVERED, DISK_FULL, DISK_RECOVERED } EventKind;

typedef struct {
    uint64_t uptime_ms;
    int64_t utc_ms;  // -1 until synchronized
} Stamp;

typedef struct {
    const char *device, *batch, *boot, *volume;
    int low10, high10;  // tenths of a degree Celsius
    int open_level;
    unsigned debounce_ms;
} Config;

typedef struct {
    Stamp time;
    uint64_t seq;
    Reading reading;
    int temp10;
    Alarm alarm;
    Door door;
    Storage storage;
    int lat_e6, lon_e6;
} Sample;

typedef struct {
    Stamp time;
    uint64_t seq, sample_seq;
    EventKind kind;
    int temp10;
} Event;

typedef struct {
    Config config;
    uint64_t origin_ms, next_seq, next_read_ms, event_seq;
    uint64_t candidate_ms;
    Door candidate, door;
    Storage storage;
    bool full;
    Sample latest, last_valid;
} Tracker;

// Single owner. Keep configuration strings unchanged until all records are encoded.
bool tracker_init(Tracker *t, Config config, uint64_t origin_ms);
void tracker_opto(Tracker *t, uint64_t now_ms, int level);
bool dht11_decode(const uint8_t frame[5], int *temp10);
void route_position(uint64_t elapsed_ms, int *lat_e6, int *lon_e6);

// Board input adapter. GPIO assignment and polarity live in board_inputs.c.
bool board_inputs_init(void);
bool board_read_dht11(void *context, uint8_t frame[5]);
int board_read_opto(void);

typedef bool (*ReadFrame)(void *context, uint8_t frame[5]);
typedef struct {
    Sample sample;
    bool has_event;
    Event event;
} Tick;

bool tracker_tick(Tracker *t, Stamp now, ReadFrame read, void *context, Tick *out);
bool tracker_storage(Tracker *t, Stamp now, Storage state, Event *out);

// A complete sample/event is returned or zero on insufficient space.
size_t sample_json(const Config *config, const Sample *sample, char *dst, size_t size);
size_t event_json(const Config *config, const Event *event, char *dst, size_t size);
