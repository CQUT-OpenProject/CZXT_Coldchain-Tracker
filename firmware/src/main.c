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
 */

#include "app_init.h"
#include "cloud.h"
#include "soc_osal.h"
#include "systick.h"
#include "tracker.h"
#include "flash_probe.h"

#define COLDCHAIN_FAULT_BUSY_LOOP 1

#if COLDCHAIN_FAULT_BUSY_LOOP
// 应用层最高优先级（严格高于 Coldchain(16)/Journal(18)/Cloud(20)/ColdWifi(22)/Idle(31)，
// 低于 WS63 SDK Wi-Fi/lwIP 系统任务(12)），配合 6000ms 忙等 + 400ms 让出（93.75% CPU 占用），
// 既持续饿死日志与上报任务产生明显周期抖动与曲线断点，又避免跨过 15s Idle 看门狗复位阈值。
#define COLDCHAIN_FAULT_PRIO_ACQ 13u
#define FAULT_BUSY_TRIGGER_MS    65000ULL
#define FAULT_BUSY_SPIN_MS       6000ULL
#define FAULT_BUSY_YIELD_MS      400ULL

static osal_task *fault_acquisition_task;
static bool fault_busy_mode;
static unsigned int fault_busy_rounds;
#endif

// 应用任务优先级分层（LiteOS 数值越小优先级越高，均低于 Wi-Fi/lwIP 系统任务）：
// Coldchain(16) > Journal(18) > Cloud(20) > ColdWifi(22)
#define COLDCHAIN_PRIO_ACQ  16u
#define COLDCHAIN_PRIO_WIFI 22u

#if defined(__has_include) && __has_include("board.local.h")
#include "board.local.h"
#endif
#ifndef OPTO_OPEN_LEVEL
#define OPTO_OPEN_LEVEL 0
#endif

// 采样状态机使用本地标识，持久化卷由 Journal 填入真实设备身份。
static const Config sensor_config = {
    .device = "bench",
    .batch = "offline",
    .boot = "local",
    .volume = "bench",
    .low10 = 220,     // 答辩演示正常温度下限：22.0 ℃
    .high10 = 260,    // 答辩演示正常温度上限：26.0 ℃
    .open_level = OPTO_OPEN_LEVEL,
    .debounce_ms = 30 // 门磁光耦软件去抖时间：30 ms
};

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

    // 3. 以当前单调毫秒时钟为统一时基起点初始化采样状态机
    Tracker tracker;
    if (!tracker_init(&tracker, sensor_config, uapi_systick_get_ms())) {
        osal_printk("Coldchain: invalid sensor config\r\n");
        return -1;
    }

    unsigned int slots_in_period = 0;
    unsigned int read_attempts_in_period = 0;
    uint64_t current_period = 0;

    // 4. 固定 20ms 轮询循环：高频采样光耦满足 30ms 去抖，按 1s 时隙产出记录并定时让出 CPU
    for (;;) {
        Stamp now = {.uptime_ms = uapi_systick_get_ms(), .utc_ms = -1};

        // 将 Journal 任务反馈的存储健康状态（正常/写满/错误）同步到状态机，边沿变化立即告警
        Event storage_transition;
        if (tracker_storage(&tracker, now, cloud_storage(), &storage_transition)) {
            storage_transition.sample_seq = tracker.latest.seq;
            cloud_event(&storage_transition);
        }

        // 每 20ms 读取一次光耦电平并推进软件去抖状态机
        int opto_level = board_read_opto();
        tracker_opto(&tracker, now.uptime_ms, opto_level);

        // 到达下一个 1 秒整数时隙时生成一条样本（每 3 秒尝试一次 DHT11 测温）
        Tick tick;
        if (tracker_tick(&tracker, now, board_read_dht11, NULL, &tick)) {
            const Sample *s = &tick.sample;

            // 非阻塞投递给云端/持久化队列
            if (tick.has_event) {
                cloud_event(&tick.event);
            }
            cloud_tick(&tick);

            // 每跨入下一个 30 秒统计周期，打印上一周期的时隙数、测温尝试数
            if (s->seq / 30 != current_period) {
                osal_printk("Coldchain: period=%u slots=%u attempts=%u\r\n",
                            (unsigned int)current_period, slots_in_period, read_attempts_in_period);
                osal_printk("Coldchain: flash_probe=%s\r\n", flash_state);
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

#if COLDCHAIN_FAULT_BUSY_LOOP
        if (!fault_busy_mode &&
            now.uptime_ms - tracker.origin_ms >= FAULT_BUSY_TRIGGER_MS) {
            fault_busy_mode = true;
            osal_printk("Coldchain: fault=busy_loop_start trigger_ms=%u uptime_ms=%u priority=%u spin_ms=%u yield_ms=%u\r\n",
                        (unsigned int)FAULT_BUSY_TRIGGER_MS,
                        (unsigned int)(now.uptime_ms - tracker.origin_ms),
                        (unsigned int)COLDCHAIN_FAULT_PRIO_ACQ,
                        (unsigned int)FAULT_BUSY_SPIN_MS,
                        (unsigned int)FAULT_BUSY_YIELD_MS);
            if (fault_acquisition_task == NULL ||
                osal_kthread_set_priority(fault_acquisition_task,
                                          COLDCHAIN_FAULT_PRIO_ACQ) != OSAL_SUCCESS) {
                osal_printk("Coldchain: fault=busy_loop priority_set_error\r\n");
            }
        }

        if (fault_busy_mode) {
            uint64_t spin_start = uapi_systick_get_ms();
            volatile unsigned int fault_spin = 0;
            while (uapi_systick_get_ms() - spin_start < FAULT_BUSY_SPIN_MS) {
                ++fault_spin;
            }
            (void)fault_spin;
            ++fault_busy_rounds;
            uint64_t spin_end = uapi_systick_get_ms();
            osal_printk("Coldchain: fault=busy_loop_burst round=%u elapsed_ms=%u spin_ms=%u\r\n",
                        fault_busy_rounds,
                        (unsigned int)(spin_end - tracker.origin_ms),
                        (unsigned int)(spin_end - spin_start));
            // 仅释放极短窗口供低优先级任务推进与 Idle 喂狗，避免 15s 看门狗硬复位掩盖调度抖动。
            osal_msleep((unsigned int)FAULT_BUSY_YIELD_MS);
            continue;
        }
#endif

        // 主动休眠 20ms 让出处理器时间片，保证网络、日志与协议栈任务均可及时调度
        osal_msleep(20);
    }
}

int coldchain_wifi(void *arg);

static bool spawn_task(osal_kthread_handler fn, const char *name, unsigned stack, unsigned prio,
                       osal_task **handle_out)
{
    osal_kthread_lock();
    osal_task *t = osal_kthread_create(fn, NULL, name, stack);
    if (t) {
        if (handle_out != NULL) {
            *handle_out = t;
        }
        osal_kthread_set_priority(t, prio);
    }
    osal_kthread_unlock();
    return t != NULL;
}

static void coldchain_entry(void)
{
    osal_printk("Coldchain Tracker: boot (DHT11 GPIO12, optocoupler GPIO11)\r\n");
    cloud_init();
    if (!spawn_task(coldchain_wifi, "ColdWifi", 8192, COLDCHAIN_PRIO_WIFI, NULL)) {
        osal_printk("Coldchain: wifi=task_error\r\n");
    }
#if COLDCHAIN_FAULT_BUSY_LOOP
    if (!spawn_task(acquisition_task, "Coldchain", 12288, COLDCHAIN_PRIO_ACQ, &fault_acquisition_task)) {
#else
    if (!spawn_task(acquisition_task, "Coldchain", 12288, COLDCHAIN_PRIO_ACQ, NULL)) {
#endif
        osal_printk("Coldchain: task creation failed\r\n");
    }
}

app_run(coldchain_entry);
