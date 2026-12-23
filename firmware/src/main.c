/*
 * BearPi-Pico H3863 医药冷链温控追溯终端——固件入口与采集主任务。
 *
 * 系统多任务分工与静态资源概览（OpenHarmony 轻量系统 LiteOS）：
 *   +------------+--------+------------------+----------------------------------------------+
 *   | 任务名     | 栈大小 | 调度节奏         | 职责与跨任务通信方式                         |
 *   +------------+--------+------------------+----------------------------------------------+
 *   | Coldchain  | 12 KiB | 20ms 轮询光耦 /  | 统一单调时基（uapi_systick_get_ms），每秒产生 |
 *   | (采集任务) |        | 1s 时隙 / 3s 测温 | 采样并经消息队列非阻塞投递，绝不被存储/网络阻塞|
 *   +------------+--------+------------------+----------------------------------------------+
 *   | Journal    | 12 KiB | 10s 检查点快照 / | 持久化模式独占 LittleFS：原子写卷、A/B 批次   |
 *   | (日志任务) |        | 30s 封卷与回收   | 切换与收到云端确认后回收槽位                 |
 *   +------------+--------+------------------+----------------------------------------------+
 *   | Cloud      | 16 KiB | 10s 状态心跳 /   | NTP 校时、TLS/MQTT 建链、上传封存卷与即时告警、|
 *   | (网络任务) |        | 30s 补传与下行监听| 接收 CC1 整卷确认回执与 B1 批次控制指令      |
 *   +------------+--------+------------------+----------------------------------------------+
 *   | ColdWifi   |  8 KiB | 串口配网 /       | UART0 配网握手、NV 凭据恢复、AP 扫描与断线    |
 *   | (联网任务) |        | 指数退避重连     | 自动重连（1s..16s）                          |
 *   +------------+--------+------------------+----------------------------------------------+
 *   | LogWriter  | 12 KiB | 10s 异步双缓冲   | 仅诊断循环日志模式（COLDCHAIN_LOG_BATCHES=1） |
 *   | (诊断写盘) |        | 落盘轮转         | 使用，双缓冲切换写 4 批循环日志               |
 *   +------------+--------+------------------+----------------------------------------------+
 */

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

// 仅用于台架本地诊断，禁止将这些本地标识直接作为正式云端设备数据发布。
static const Config bench_config = {
    .device = "bench",
    .batch = "offline",
    .boot = "local",
    .volume = "bench",
    .low10 = 20,      // 医药冷链温度下限：2.0 ℃
    .high10 = 80,     // 医药冷链温度上限：8.0 ℃
    .open_level = OPTO_OPEN_LEVEL,
    .debounce_ms = 30 // 门磁光耦软件去抖时间：30 ms
};

static BenchReport base_storage_report;
static int base_storage_rc;
static const char *base_storage_op = "disabled";

static void print_storage_summary(void)
{
    osal_printk("Coldchain: storage=%s rc=%d bytes=%u crc=0x%x\r\n",
                base_storage_op, base_storage_rc,
                base_storage_report.bytes, (unsigned)base_storage_report.crc);
}

/* ========================== 诊断循环日志异步双缓冲模块 ========================== */

#if COLDCHAIN_LOG_BATCHES
#include "lfs.h"

static unsigned long log_req_queue;
static unsigned long log_rep_queue;
static Window log_buffers[2]; // 静态双缓冲：采集任务写 active，写盘任务读 1 - active
static unsigned active_buf_idx;
static bool writer_busy;
static bool diag_logging_active;
static BatchLog diag_saved_log;

typedef struct {
    int rc;
    BatchLog log;
} LogCompletion;

static void print_diag_log_summary(void)
{
    osal_printk("Coldchain: batches=%u free_blocks=%u\r\n",
                diag_saved_log.count, diag_saved_log.free_blocks);
    for (unsigned i = 0; i < diag_saved_log.count; ++i) {
        osal_printk("Coldchain: batch=%u bytes=%u crc=0x%x\r\n", i + 1,
                    diag_saved_log.files[i].bytes, (unsigned)diag_saved_log.files[i].crc);
    }
}

// 诊断写盘独立任务：阻塞等待采集任务投递的满窗缓冲区索引，完成 LittleFS 轮转落盘后回传结果。
static int diag_log_writer_task(void *data)
{
    (void)data;
    LogCompletion done = {.log = diag_saved_log};
    char boot_label[] = "run1";
    boot_label[3] = (char)(boot_label[3] + done.log.count);
    Config cfg = bench_config;
    cfg.boot = boot_label;

    for (;;) {
        unsigned buf_idx = 0;
        unsigned msg_size = sizeof(buf_idx);
        if (osal_msg_queue_read_copy(log_req_queue, &buf_idx, &msg_size, OSAL_WAIT_FOREVER) != 0) {
            return -1;
        }
        done.rc = bench_batches(&done.log, &cfg, &log_buffers[buf_idx]);
        if (osal_msg_queue_write_copy(log_rep_queue, &done, sizeof(done), OSAL_WAIT_FOREVER) != 0) {
            return -1;
        }
        // 写入出现异常时停止写盘任务并保留 Flash 现场，绝不自动格式化
        if (done.rc != 0) {
            return 0;
        }
    }
}

static void stop_diag_logging(Tracker *t, Stamp now, int rc)
{
    diag_logging_active = false;
    Event event;
    Storage state = (rc == LFS_ERR_NOSPC) ? STORE_FULL : STORE_ERROR;
    if (tracker_storage(t, now, state, &event)) {
#if COLDCHAIN_MQTT
        cloud_event(&event);
#endif
        osal_printk("Coldchain: storage_full event=%u\r\n", (unsigned)event.seq);
    }
    osal_printk("Coldchain: log_stopped rc=%d\r\n", rc);
}

static void start_diag_logging(Tracker *t, Stamp now)
{
    int rc = bench_batches(&diag_saved_log, NULL, NULL);
    if (rc != 0) {
        stop_diag_logging(t, now, rc);
        return;
    }
    print_diag_log_summary();

    if (osal_msg_queue_create("log_in", 1, &log_req_queue, 0, sizeof(unsigned)) != 0) {
        stop_diag_logging(t, now, LFS_ERR_NOMEM);
        return;
    }
    if (osal_msg_queue_create("log_out", 1, &log_rep_queue, 0, sizeof(LogCompletion)) != 0) {
        osal_msg_queue_delete(log_req_queue);
        stop_diag_logging(t, now, LFS_ERR_NOMEM);
        return;
    }
    if (!osal_kthread_create(diag_log_writer_task, NULL, "LogWriter", 12288)) {
        osal_msg_queue_delete(log_req_queue);
        osal_msg_queue_delete(log_rep_queue);
        stop_diag_logging(t, now, LFS_ERR_NOMEM);
        return;
    }
    diag_logging_active = true;
}

// 非阻塞轮询写盘任务是否完成上一批次落盘，更新代号并释放双缓冲占用标记。
static void poll_diag_writer(Tracker *t, Stamp now)
{
    if (!writer_busy) {
        return;
    }
    LogCompletion done;
    unsigned msg_size = sizeof(done);
    if (osal_msg_queue_read_copy(log_rep_queue, &done, &msg_size, 0) != 0) {
        return;
    }
    writer_busy = false;
    if (done.rc != 0) {
        stop_diag_logging(t, now, done.rc);
        return;
    }
    diag_saved_log = done.log;
    print_diag_log_summary();
    osal_printk("Coldchain: log_generation=%u\r\n", (unsigned)diag_saved_log.generation);
}

// 将当前采样压入活动 10 秒窗口；到达窗口边界时切换双缓冲并异步投递给写盘任务。
static void enqueue_diag_tick(Tracker *t, const Tick *tick)
{
    if (!diag_logging_active) {
        return;
    }
    Stamp now = tick->sample.time;
    if (window_due(&log_buffers[active_buf_idx], 10, now.uptime_ms - t->origin_ms)) {
        // 已投递的缓冲区归写盘任务独占，直到收到完成回执前严禁覆写
        if (writer_busy ||
            osal_msg_queue_write_copy(log_req_queue, &active_buf_idx, sizeof(active_buf_idx), 0) != 0) {
            stop_diag_logging(t, now, LFS_ERR_IO);
            return;
        }
        writer_busy = true;
        active_buf_idx ^= 1u;
        log_buffers[active_buf_idx].count = 0;
    }
    if (!window_push(&log_buffers[active_buf_idx], 10, tick)) {
        stop_diag_logging(t, now, LFS_ERR_INVAL);
    }
}
#endif

/* ========================== 采集主任务（Coldchain） ========================== */

static void print_sample_line(const Sample *s, uint64_t elapsed_ms, int opto_level)
{
    const char *temp_str = (s->reading == TEMP_VALID)    ? "valid"
                           : (s->reading == TEMP_FAILED) ? "failed"
                                                         : "not_due";
    const char *door_str = (s->door == DOOR_OPEN)     ? "open"
                           : (s->door == DOOR_CLOSED) ? "closed"
                                                      : "error";

    osal_printk("Coldchain: seq=%u elapsed_ms=%u temp=%s value10=%d door=%s opto=%d\r\n",
                (unsigned int)s->seq, (unsigned int)elapsed_ms,
                temp_str, s->reading == TEMP_VALID ? s->temp10 : 0,
                door_str, opto_level);
}

static int acquisition_task(void *data)
{
    (void)data;

    // 1. 初始化传感器 GPIO（DHT11=GPIO12, 光耦=GPIO11）
    if (!board_inputs_init()) {
        osal_printk("Coldchain: sensor_gpio=init_error\r\n");
        return -1;
    }
    osal_printk("Coldchain: sensor_gpio=ready dht11=12 opto=11 open_level=%d\r\n", OPTO_OPEN_LEVEL);

    // 2. 启动只读核验 Flash 分区布局与用户保留区 0x30 状态
    const char *flash_state = flash_probe();
    osal_printk("Coldchain: flash_probe=%s\r\n", flash_state);

    static Window first_window;
    bool capture_blank_init = COLDCHAIN_INIT_BLANK && (strcmp(flash_state, "blank") == 0);
    if (strcmp(flash_state, "nonblank") == 0) {
        base_storage_op = "read";
        base_storage_rc = bench_store(&bench_config, NULL, &base_storage_report);
        print_storage_summary();
    }

    // 3. 以当前单调毫秒时钟为统一时基起点初始化采样状态机
    Tracker tracker;
    if (!tracker_init(&tracker, bench_config, uapi_systick_get_ms())) {
        osal_printk("Coldchain: invalid bench config\r\n");
        return -1;
    }
    tracker.storage = (capture_blank_init || base_storage_report.bytes > 0) ? STORE_OK : STORE_ERROR;

#if COLDCHAIN_LOG_BATCHES
    if (base_storage_rc == 0 && base_storage_report.bytes > 0) {
        start_diag_logging(&tracker, (Stamp){.uptime_ms = tracker.origin_ms, .utc_ms = -1});
    }
#endif

    unsigned int slots_in_period = 0;
    unsigned int read_attempts_in_period = 0;
    uint64_t current_period = 0;

    // 4. 固定 20ms 轮询循环：高频采样光耦满足 30ms 去抖，按 1s 时隙产出记录并定时让出 CPU
    for (;;) {
        Stamp now = {.uptime_ms = uapi_systick_get_ms(), .utc_ms = -1};

#if COLDCHAIN_LOG_BATCHES
        poll_diag_writer(&tracker, now);
#endif
#if COLDCHAIN_DURABLE
        // 将 Journal 任务反馈的存储健康状态（正常/写满/错误）同步到状态机，边沿变化立即告警
        Event storage_transition;
        if (tracker_storage(&tracker, now, cloud_storage(), &storage_transition)) {
            storage_transition.sample_seq = tracker.latest.seq;
            cloud_event(&storage_transition);
        }
#endif

        // 每 20ms 读取一次光耦电平并推进软件去抖状态机
        int opto_level = board_read_opto();
        tracker_opto(&tracker, now.uptime_ms, opto_level);

        // 到达下一个 1 秒整数时隙时生成一条样本（每 3 秒尝试一次 DHT11 测温）
        Tick tick;
        if (tracker_tick(&tracker, now, board_read_dht11, NULL, &tick)) {
            const Sample *s = &tick.sample;

            // A. 非阻塞投递给云端/持久化队列
#if COLDCHAIN_MQTT
#if COLDCHAIN_DURABLE
            if (tick.has_event) {
                cloud_event(&tick.event);
            }
            cloud_tick(&tick);
#else
            cloud_sample(s);
            if (tick.has_event) {
                cloud_event(&tick.event);
            }
#endif
#endif

            // B. 若启用诊断循环日志，将采样（不含事件）送入 10 秒双缓冲
#if COLDCHAIN_LOG_BATCHES
            tick.has_event = false;
            enqueue_diag_tick(&tracker, &tick);
#endif

            // C. 仅在空白分区初始化镜像下收集前 10 条样本并初始化 LittleFS 基准文件
            if (capture_blank_init) {
                if (s->seq < 10) {
                    if (!window_push(&first_window, 10, &tick)) {
                        capture_blank_init = false;
                        tracker.storage = STORE_ERROR;
                        osal_printk("Coldchain: incomplete window\r\n");
                    }
                } else {
                    capture_blank_init = false;
                    base_storage_op = "init";
                    base_storage_rc = bench_store(&bench_config, &first_window, &base_storage_report);
                    if (base_storage_rc != 0) {
                        tracker.storage = STORE_ERROR;
                    }
                    print_storage_summary();
                }
            }

            // D. 每跨入下一个 30 秒统计周期，打印上一周期的时隙数、测温尝试数与存储自检摘要
            if (s->seq / 30 != current_period) {
                osal_printk("Coldchain: period=%u slots=%u attempts=%u\r\n",
                            (unsigned int)current_period, slots_in_period, read_attempts_in_period);
                osal_printk("Coldchain: flash_probe=%s\r\n", flash_state);
                print_storage_summary();
#if COLDCHAIN_LOG_BATCHES
                print_diag_log_summary();
#endif
                current_period = s->seq / 30;
                slots_in_period = 0;
                read_attempts_in_period = 0;
            }

            ++slots_in_period;
            if (s->reading != TEMP_NOT_DUE) {
                ++read_attempts_in_period;
            }
            print_sample_line(s, now.uptime_ms - tracker.origin_ms, opto_level);
        }

        // 主动休眠 20ms 让出处理器时间片，保证网络、日志与协议栈任务均可及时调度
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
    if (!osal_kthread_create(acquisition_task, NULL, "Coldchain", 12288)) {
        osal_printk("Coldchain: task creation failed\r\n");
    }
}

app_run(coldchain_entry);
