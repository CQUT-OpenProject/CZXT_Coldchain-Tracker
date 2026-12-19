#include "tracker.h"
#include "windows.h"
#include "tracker_log.h"
#include "bd/lfs_rambd.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static const Config config = {"test-01", "trip", "boot", "vol", 20, 80, 0, 30};

static bool read_frame(void *ctx, uint8_t frame[5])
{
    int temp = *(int *)ctx;
    if (temp < 0) {
        return false;
    }
    frame[0] = 50;
    frame[1] = 0;
    frame[2] = temp / 10;
    frame[3] = temp % 10;
    frame[4] = frame[0] + frame[2] + frame[3];
    return true;
}

static void disconnected_cycle(void)
{
    Tracker t;
    int missing = -1;
    assert(tracker_init(&t, config, 417));
    t.storage = STORE_ERROR;
    for (unsigned ms = 0; ms < 30000; ms += 20) {
        Stamp now = {417 + ms, -1};
        tracker_opto(&t, now.uptime_ms, -1);
        Tick tick;
        bool due = tracker_tick(&t, now, read_frame, &missing, &tick);
        assert(due == (ms % 9000 == 0));
        if (due) {
            assert(tick.sample.seq == ms / 9000 * 9);
            assert(tick.sample.reading == TEMP_FAILED);
            assert(tick.sample.door == DOOR_ERROR && tick.sample.storage == STORE_ERROR);
            assert(tick.sample.alarm == ALARM_UNKNOWN && !tick.has_event);
        }
    }
    assert(t.next_seq == 36 && t.last_valid.reading != TEMP_VALID);
}

static void inputs(void)
{
    Tracker t;
    Config bad = config;
    bad.boot = "invalid\"";
    assert(!tracker_init(&t, bad, 0));
    bad = config;
    bad.high10 = bad.low10;
    assert(!tracker_init(&t, bad, 0));
    assert(tracker_init(&t, config, 100));
    tracker_opto(&t, 0, 1);
    tracker_opto(&t, 30, 1);
    assert(t.door == DOOR_CLOSED);
    tracker_opto(&t, 40, 0);
    tracker_opto(&t, 45, 1);
    tracker_opto(&t, 60, 0);
    tracker_opto(&t, 89, 0);
    assert(t.door == DOOR_CLOSED);
    tracker_opto(&t, 90, 0);
    assert(t.door == DOOR_OPEN);
    tracker_opto(&t, 95, -1);
    assert(t.door == DOOR_ERROR);

    int temp = 65;
    uint8_t frame[5];
    assert(read_frame(&temp, frame));
    frame[4]++;
    assert(!dht11_decode(frame, &temp));
    Tick tick;
    assert(tracker_tick(&t, (Stamp){100, -1}, read_frame, &temp, &tick));
    assert(!tick.has_event && tick.sample.alarm == ALARM_NORMAL);
    assert(!tracker_tick(&t, (Stamp){1099, -1}, read_frame, &temp, &tick));
    assert(tracker_tick(&t, (Stamp){9100, -1}, read_frame, &temp, &tick));
    assert(tick.sample.seq == 9 && tick.sample.reading == TEMP_VALID);
    assert(tracker_tick(&t, (Stamp){18100, -1}, read_frame, &temp, &tick));
    assert(tick.sample.seq == 18 && tick.sample.reading == TEMP_VALID);
    assert(tracker_tick(&t, (Stamp){36100, -1}, read_frame, &temp, &tick));
    assert(tick.sample.seq == 36 && tick.sample.reading == TEMP_VALID);
    Window missing = {0};
    assert(window_push(&missing, 10, &tick));
    assert(window_due(&missing, 10, 40000) && missing.count == 1);
    assert(tracker_tick(&t, (Stamp){45100, -1}, read_frame, &temp, &tick));
    assert(!window_push(&missing, 10, &tick));
    assert(missing.ticks[0].sample.seq == 36);
}

static char scratch[1024];
static Window upload;
static FILE *records;

static void emit_event(const Event *event)
{
    assert(event_json(&config, event, scratch, sizeof scratch));
    fprintf(records, "%s\n", scratch);
}

static void run_cycle(lfs_t *fs)
{
    Tracker t;
    assert(tracker_init(&t, config, 0));
    tracker_opto(&t, 0, 1);
    lfs_file_t file;
    assert(!lfs_file_open(fs, &file, "vol", LFS_O_WRONLY | LFS_O_CREAT | LFS_O_EXCL));
    int values[] = {81, 90, -1, 80, 20, 19, 19, 20, 30, 50};
    unsigned reads = 0, events = 0;
    Window log_windows = {0};
    upload = (Window){0};
    for (unsigned second = 0; second < 270; ++second) {
        Stamp stamp = {second * 1000ULL,
                       second ? 1797465600000LL + second * 1000LL : -1};
        tracker_opto(&t, stamp.uptime_ms, 1);
        Tick tick = {0};
        if (!tracker_tick(&t, stamp, read_frame, &values[upload.count / 3], &tick))
            continue;
        unsigned i = upload.count;
        assert(tick.sample.seq == i * 9);
        assert(tick.sample.reading != TEMP_NOT_DUE);
        reads += tick.sample.reading != TEMP_NOT_DUE;
        if (i == 6) {
            assert(tick.sample.reading == TEMP_FAILED && t.last_valid.seq == 45);
            assert(tick.sample.alarm == ALARM_HIGH);
        }
        if (tick.has_event) {
            const unsigned slots[] = {0, 9, 15, 21};
            const EventKind kinds[] = {TOO_HIGH, RECOVERED, TOO_LOW, RECOVERED};
            assert(events < 4 && slots[events] == i && kinds[events] == tick.event.kind);
            assert(tick.event.seq == events++);
            emit_event(&tick.event);
        }
        upload.ticks[upload.count++] = tick;
        if (window_due(&log_windows, 10, stamp.uptime_ms)) {
            assert(!log_window(fs, &file, &config, &log_windows, scratch, sizeof scratch));
            log_windows.count = 0;
        }
        assert(window_push(&log_windows, 10, &tick));
    }
    if (log_windows.count)
        assert(!log_window(fs, &file, &config, &log_windows, scratch, sizeof scratch));
    upload.first_seq = 0;
    assert(reads == 30 && events == 4 && upload.count == 30);
    assert(!window_due(&upload, 30, 29999) && window_due(&upload, 30, 30000));
    assert(!window_push(&upload, 30, &upload.ticks[0]));
    assert(!lfs_file_close(fs, &file));

    const Sample *sample = &upload.ticks[0].sample;
    size_t n = sample_json(&config, sample, scratch, sizeof scratch);
    assert(n > 0 && !sample_json(&config, sample, scratch, n));
    assert(sample_json(&config, sample, scratch, n + 1) == n);
    assert(!event_json(&config, &upload.ticks[0].event, scratch, 8));

    assert(!lfs_file_open(fs, &file, "fill", LFS_O_WRONLY | LFS_O_CREAT));
    int err = 0;
    for (int i = 0; i < 5 && !err; ++i) {
        err = log_window(fs, &file, &config, &upload, scratch, sizeof scratch);
    }
    assert(err == LFS_ERR_NOSPC);
    int close_err = lfs_file_close(fs, &file);
    assert(!close_err || close_err == LFS_ERR_NOSPC);
    Event event;
    Stamp now = {270000, -1};
    assert(tracker_storage(&t, now, STORE_FULL, &event));
    assert(event.seq == 4 && event.kind == DISK_FULL);
    emit_event(&event);
    assert(!tracker_storage(&t, now, STORE_FULL, &event));
    assert(!tracker_storage(&t, now, STORE_ERROR, &event));
    assert(!lfs_remove(fs, "fill"));
    assert(tracker_storage(&t, now, STORE_OK, &event));
    assert(event.seq == 5 && event.kind == DISK_RECOVERED);
    emit_event(&event);
}

static void read_back(lfs_t *fs)
{
    lfs_file_t file;
    assert(!lfs_file_open(fs, &file, "vol", LFS_O_RDONLY));
    char line[1024];
    for (size_t i = 0; i < upload.count; ++i) {
        const Tick *tick = &upload.ticks[i];
        for (int j = 0; j <= (int)tick->has_event; ++j) {
            size_t n = j ? event_json(&config, &tick->event, scratch, sizeof scratch) :
                           sample_json(&config, &tick->sample, scratch, sizeof scratch);
            assert(n && n < sizeof line);
            assert(lfs_file_read(fs, &file, line, n + 1) == (lfs_ssize_t)n + 1);
            assert(!memcmp(scratch, line, n) && line[n] == '\n');
            assert(fwrite(line, 1, n + 1, records) == n + 1);
        }
    }
    assert(lfs_file_read(fs, &file, line, 1) == 0);
    printf("30 samples + 4 events: %d bytes\n", (int)lfs_file_size(fs, &file));
    assert(!lfs_file_close(fs, &file));
}

static void fragments(void)
{
    FILE *packets = fopen("fragments.ndjson", "wb");
    assert(packets);
    size_t cursor = 0;
    assert(!window_fragment(&upload, &config, &cursor, scratch, 64) && !cursor);
    // 测试单条采样及其关联事件附近的各种容量边界（含恰好容纳）。
    for (size_t cap = 0; cap < sizeof scratch; ++cap) {
        size_t end = 0;
        memset(scratch, '#', sizeof scratch);
        size_t length = window_fragment(&upload, &config, &end, scratch, cap);
        assert(scratch[cap] == '#');
        if (length) {
            assert(end && length < cap && scratch[length-1] == ']' && scratch[length] == 0);
        } else {
            assert(end == 0);
        }
    }
    while (cursor < upload.count) {
        size_t retry = cursor;
        size_t bytes = window_fragment(&upload, &config, &cursor, scratch, sizeof scratch);
        assert(bytes && cursor > retry && bytes == strlen(scratch));
        char copy[sizeof scratch];
        assert(window_fragment(&upload, &config, &retry, copy, bytes + 1) == bytes);
        assert(cursor == retry && !strcmp(copy, scratch));
        fprintf(packets, "%s\n", scratch);
    }
    assert(!fclose(packets));
}

static void virtual_day(void)
{
    Tracker tracker;
    Tick tick;
    int temp=50;
    unsigned reads=0;
    assert(tracker_init(&tracker,config,0));
    for(unsigned i=0;i<86400;i++){
        Stamp stamp={1000ULL*i+(i*7)%20,-1};
        bool due=tracker_tick(&tracker,stamp,read_frame,&temp,&tick);
        assert(due==(i%9==0));
        if (due) {
            assert(tick.sample.seq==i);
            reads+=tick.sample.reading==TEMP_VALID;
        }
        assert(!tracker_tick(&tracker,stamp,read_frame,&temp,&tick));
    }
    assert(reads==9600 && tracker.next_seq==86400);
}

int main(void)
{
    virtual_day();
    inputs();
    disconnected_cycle();
    records = fopen("records.ndjson", "wb");
    assert(records);
    lfs_rambd_t ram;
    const struct lfs_rambd_config geometry = {
        .read_size = 16, .prog_size = 16, .erase_size = 4096, .erase_count = 8
    };
    const struct lfs_config cfg = {
        .context = &ram, .read = lfs_rambd_read, .prog = lfs_rambd_prog,
        .erase = lfs_rambd_erase, .sync = lfs_rambd_sync,
        .read_size = 16, .prog_size = 16, .block_size = 4096, .block_count = 8,
        .cache_size = 256, .lookahead_size = 8, .block_cycles = 100
    };
    assert(!lfs_rambd_create(&cfg, &geometry));
    lfs_t first, second;
    // 仅允许格式化这个新建的测试 RAM 盘。
    assert(!lfs_format(&first, &cfg));
    assert(!lfs_mount(&first, &cfg));
    run_cycle(&first);
    assert(!lfs_unmount(&first));
    assert(!lfs_mount(&second, &cfg));
    read_back(&second);
    fragments();
    assert(!lfs_unmount(&second));
    assert(!lfs_rambd_destroy(&cfg));
    assert(!fclose(records));
    return 0;
}
