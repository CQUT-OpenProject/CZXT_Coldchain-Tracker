#include "app_init.h"
#if COLDCHAIN_MQTT
#include "cloud.h"
#endif
#include "soc_osal.h"
#include "systick.h"
#include "tracker.h"
#include "flash_probe.h"
#include "bench_store.h"
#include <string.h>

#ifndef COLDCHAIN_INIT_BLANK
#define COLDCHAIN_INIT_BLANK 0
#endif

#if defined(__has_include) && __has_include("board.local.h")
#include "board.local.h"
#endif
#ifndef OPTO_OPEN_LEVEL
#define OPTO_OPEN_LEVEL 0
#endif

// 仅用于台架诊断，禁止对外发布这些本地标识。
static const Config bench = {
    .device = "bench", .batch = "offline", .boot = "local", .volume = "bench",
    .low10 = 20, .high10 = 80, .open_level = OPTO_OPEN_LEVEL, .debounce_ms = 30
};

static BenchReport report;
static int storage_rc;
static const char *operation = "disabled";

static void print_storage(void)
{
    osal_printk("Coldchain: storage=%s rc=%d bytes=%u crc=0x%x\r\n",
                operation, storage_rc, report.bytes, (unsigned)report.crc);
}

#if COLDCHAIN_LOG_BATCHES
#include "lfs.h"

static unsigned long requests, replies;
static Window buffers[2];
static unsigned active;
static bool pending, logging;
static BatchLog saved;

typedef struct {
    int rc;
    BatchLog log;
} Completion;

static void print_log(void)
{
    osal_printk("Coldchain: batches=%u free_blocks=%u\r\n", saved.count, saved.free_blocks);
    for (unsigned i = 0; i < saved.count; ++i) {
        osal_printk("Coldchain: batch=%u bytes=%u crc=0x%x\r\n", i + 1,
                    saved.files[i].bytes, (unsigned)saved.files[i].crc);
    }
}

static int writer(void *data)
{
    (void)data;
    Completion done = { .log = saved };
    char boot[] = "run1";
    boot[3] += done.log.count;
    Config config = bench;
    config.boot = boot;
    for (;;) {
        unsigned index;
        unsigned size = sizeof(index);
        if (osal_msg_queue_read_copy(requests, &index, &size, OSAL_WAIT_FOREVER) != 0) return -1;
        done.rc = bench_batches(&done.log, &config, &buffers[index]);
        if (osal_msg_queue_write_copy(replies, &done, sizeof(done), OSAL_WAIT_FOREVER) != 0)
            return -1;
        if (done.rc) return 0;
    }
}

static void stop_log(Tracker *t, Stamp now, int rc)
{
    logging = false;
    Event event;
    Storage state = rc == LFS_ERR_NOSPC ? STORE_FULL : STORE_ERROR;
    if (tracker_storage(t, now, state, &event)) {
#if COLDCHAIN_MQTT
        cloud_event(&event);
#endif
        osal_printk("Coldchain: storage_full event=%u\r\n", (unsigned)event.seq);
    }
    osal_printk("Coldchain: log_stopped rc=%d\r\n", rc);
}

static void start_log(Tracker *t, Stamp now)
{
    int rc = bench_batches(&saved, NULL, NULL);
    if (rc) {
        stop_log(t, now, rc);
        return;
    }
    print_log();
    if (osal_msg_queue_create("log_in", 1, &requests, 0, sizeof(unsigned)) != 0) {
        stop_log(t, now, LFS_ERR_NOMEM);
        return;
    }
    if (osal_msg_queue_create("log_out", 1, &replies, 0, sizeof(Completion)) != 0) {
        osal_msg_queue_delete(requests);
        stop_log(t, now, LFS_ERR_NOMEM);
        return;
    }
    if (!osal_kthread_create(writer, NULL, "LogWriter", 12288)) {
        osal_msg_queue_delete(requests);
        osal_msg_queue_delete(replies);
        stop_log(t, now, LFS_ERR_NOMEM);
        return;
    }
    logging = true;
}

static void poll_writer(Tracker *t, Stamp now)
{
    if (!pending) return;
    Completion done;
    unsigned size = sizeof(done);
    if (osal_msg_queue_read_copy(replies, &done, &size, 0) != 0) return;
    pending = false;
    if (done.rc) {
        stop_log(t, now, done.rc);
        return;
    }
    saved = done.log;
    print_log();
    osal_printk("Coldchain: log_generation=%u\r\n", (unsigned)saved.generation);
}

static void enqueue_tick(Tracker *t, const Tick *tick)
{
    if (!logging) return;
    Stamp now = tick->sample.time;
    if (window_due(&buffers[active], 10, now.uptime_ms - t->origin_ms)) {
        // 已入队的缓冲区归写入任务所有，直到收到完成通知。
        if (pending || osal_msg_queue_write_copy(requests, &active, sizeof(active), 0) != 0) {
            stop_log(t, now, LFS_ERR_IO);
            return;
        }
        pending = true;
        active ^= 1;
        buffers[active].count = 0;
    }
    if (!window_push(&buffers[active], 10, tick)) stop_log(t, now, LFS_ERR_INVAL);
}
#endif

static int acquisition(void *data)
{
    (void)data;
    if (!board_inputs_init()) {
        osal_printk("Coldchain: sensor_gpio=init_error\r\n");
        return -1;
    }
    osal_printk("Coldchain: sensor_gpio=ready dht11=12 opto=11 open_level=%d\r\n", OPTO_OPEN_LEVEL);
    const char *flash = flash_probe();
    osal_printk("Coldchain: flash_probe=%s\r\n", flash);
    static Window first;
    bool capture = COLDCHAIN_INIT_BLANK && strcmp(flash, "blank") == 0;
    if (strcmp(flash, "nonblank") == 0) {
        operation = "read";
        storage_rc = bench_store(&bench, NULL, &report);
        print_storage();
    }
    Tracker tracker;
    if (!tracker_init(&tracker, bench, uapi_systick_get_ms())) {
        osal_printk("Coldchain: invalid bench config\r\n");
        return -1;
    }
    tracker.storage = capture || report.bytes ? STORE_OK : STORE_ERROR;
#if COLDCHAIN_LOG_BATCHES
    if (!storage_rc && report.bytes) start_log(&tracker, (Stamp){tracker.origin_ms, -1});
#endif
    unsigned int slots = 0;
    unsigned int attempts = 0;
    uint64_t period = 0;
    for (;;) {
        Stamp now = { .uptime_ms = uapi_systick_get_ms(), .utc_ms = -1 };
#if COLDCHAIN_LOG_BATCHES
        poll_writer(&tracker, now);
#endif
#if COLDCHAIN_DURABLE
        Event transition;
        if (tracker_storage(&tracker, now, cloud_storage(), &transition)) {
            transition.sample_seq = tracker.latest.seq;
            cloud_event(&transition);
        }
#endif
        int opto_level = board_read_opto();
        tracker_opto(&tracker, now.uptime_ms, opto_level);
        Tick tick;
        if (tracker_tick(&tracker, now, board_read_dht11, NULL, &tick)) {
            const Sample *s = &tick.sample;
#if COLDCHAIN_MQTT
#if COLDCHAIN_DURABLE
            if (tick.has_event) cloud_event(&tick.event);
            cloud_tick(&tick);
#else
            cloud_sample(s);
            if (tick.has_event) cloud_event(&tick.event);
#endif
#endif
#if COLDCHAIN_LOG_BATCHES
            // 诊断循环日志仅保存采样，事件通过上方云端队列发送。
            tick.has_event = false;
            enqueue_tick(&tracker, &tick);
#endif
            if (capture) {
                if (s->seq < 10) {
                    if (!window_push(&first, 10, &tick)) {
                        capture = false;
                        tracker.storage = STORE_ERROR;
                        osal_printk("Coldchain: incomplete window\r\n");
                    }
                } else {
                    capture = false;
                    operation = "init";
                    storage_rc = bench_store(&bench, &first, &report);
                    if (storage_rc) tracker.storage = STORE_ERROR;
                    print_storage();
                }
            }
            if (s->seq / 30 != period) {
                osal_printk("Coldchain: period=%u slots=%u attempts=%u\r\n",
                            (unsigned int)period, slots, attempts);
                osal_printk("Coldchain: flash_probe=%s\r\n", flash);
                print_storage();
#if COLDCHAIN_LOG_BATCHES
                print_log();
#endif
                period = s->seq / 30;
                slots = attempts = 0;
            }
            ++slots;
            attempts += s->reading != TEMP_NOT_DUE;
            osal_printk("Coldchain: seq=%u elapsed_ms=%u temp=%s value10=%d door=%s opto=%d\r\n",
                        (unsigned int)s->seq, (unsigned int)(now.uptime_ms - tracker.origin_ms),
                        s->reading == TEMP_VALID ? "valid" :
                        s->reading == TEMP_FAILED ? "failed" : "not_due",
                        s->reading == TEMP_VALID ? s->temp10 : 0,
                        s->door == DOOR_OPEN ? "open" :
                        s->door == DOOR_CLOSED ? "closed" : "error",
                        opto_level);
        }
        osal_msleep(20);
    }
}

#if COLDCHAIN_WIFI
int coldchain_wifi(void *arg);
#endif

static void coldchain_entry(void)
{
    osal_printk("Coldchain Tracker: boot (DHT11 GPIO12, optocoupler GPIO11)\r\n");
#if COLDCHAIN_MQTT
    cloud_init();
#endif
#if COLDCHAIN_WIFI
    if (!osal_kthread_create(coldchain_wifi, NULL, "ColdWifi", 8192)) {
        osal_printk("Coldchain: wifi=task_error\r\n");
    }
#endif
    if (!osal_kthread_create(acquisition, NULL, "Coldchain", 12288)) {
        osal_printk("Coldchain: task creation failed\r\n");
    }
}

app_run(coldchain_entry);
