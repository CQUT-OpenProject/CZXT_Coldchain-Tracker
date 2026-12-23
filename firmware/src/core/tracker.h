#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * 冷链采集核心领域模型：
 * 枚举值顺序与二进制日志卷编码及 JSON 字符串映射表保持一一对应，不可随意调整。
 */
typedef enum { DOOR_ERROR, DOOR_OPEN, DOOR_CLOSED } Door;
typedef enum { TEMP_NOT_DUE, TEMP_FAILED, TEMP_VALID } Reading;
typedef enum { ALARM_UNKNOWN, ALARM_NORMAL, ALARM_LOW, ALARM_HIGH } Alarm;
typedef enum { STORE_OK, STORE_FULL, STORE_ERROR } Storage;
typedef enum { TOO_LOW, TOO_HIGH, RECOVERED, DISK_FULL, DISK_RECOVERED } EventKind;

// 双时钟时间戳：单调开机毫秒用于本地精确排程，UTC 毫秒用于云端追溯（未校时为 -1）
typedef struct {
    uint64_t uptime_ms;
    int64_t utc_ms;
} Stamp;

// 采集器运行配置（字符串指针需在全部相关记录完成编码前保持有效）
typedef struct {
    const char *device, *batch, *boot, *volume;
    int low10, high10;    // 温度合规上下限，单位为 0.1 ℃（如 20 表示 2.0 ℃）
    int open_level;       // 光耦表示“箱门打开”的 GPIO 电平（0 或 1）
    unsigned debounce_ms; // 光耦门磁去抖持续时间（毫秒）
} Config;

// 逐秒采样记录
typedef struct {
    Stamp time;
    uint64_t seq;         // 自初始化起点算起的秒级时隙序号（0, 1, 2, ...）
    Reading reading;      // 温度读取状态：未到周期 / 读取失败 / 有效读数
    int temp10;           // 有效温度值（0.1 ℃），仅当 reading == TEMP_VALID 时有效
    Alarm alarm;          // 当前温控告警判定（读取失败不覆盖上次有效判定）
    Door door;            // 去抖后的箱门开关状态
    Storage storage;      // 当前本地存储健康状态
} Sample;

// 状态跃迁即时事件（温度超限/恢复、存储写满/恢复）
typedef struct {
    Stamp time;
    uint64_t seq, sample_seq;
    EventKind kind;
    int temp10;
} Event;

// 采集与状态机上下文（仅由单一采集任务独占持有）
typedef struct {
    Config config;
    uint64_t origin_ms;     // 统一单调时基起点
    uint64_t next_seq;      // 下一个期望生成的秒序号
    uint64_t next_read_ms;  // 下一次允许读取 DHT11 的最早单调时间
    uint64_t event_seq;     // 本次启动内单调递增的事件序号
    uint64_t candidate_ms;  // 光耦候选状态首次出现的时间
    Door candidate, door;   // 光耦候选状态与已稳定确认的门状态
    Storage storage;        // 当前存储状态
    bool full;              // 是否处于已上报过 DISK_FULL 的状态（用于防重复告警）
    Sample latest, last_valid;
} Tracker;

// 核心状态机初始化、光耦去抖与 DHT11 校验解码接口
bool tracker_init(Tracker *t, Config config, uint64_t origin_ms);
void tracker_opto(Tracker *t, uint64_t now_ms, int level);
bool dht11_decode(const uint8_t frame[5], int *temp10);

// 板级外设驱动抽象（具体 GPIO 引脚与时序实现集中在 board/board_inputs.c）
bool board_inputs_init(void);
bool board_read_dht11(void *context, uint8_t frame[5]);
int board_read_opto(void);

// 每次 1 秒时隙推进的输出结果（一条采样 + 最多一条伴随温度事件）
typedef bool (*ReadFrame)(void *context, uint8_t frame[5]);
typedef struct {
    Sample sample;
    bool has_event;
    Event event;
} Tick;

bool tracker_tick(Tracker *t, Stamp now, ReadFrame read, void *context, Tick *out);
bool tracker_storage(Tracker *t, Stamp now, Storage state, Event *out);

// 定长缓冲安全 JSON 序列化接口：空间足够返回写入字节数（不含 '\0'），空间不足返回 0
size_t sample_json(const Config *config, const Sample *sample, char *dst, size_t size);
size_t event_json(const Config *config, const Event *event, char *dst, size_t size);
