/*
 * 冷链采集统一时基状态机（Tracker）。
 *
 * 核心调度与状态管理原则：
 * 1. 统一单调时基：以初始化时刻 origin_ms 为零点，通过 elapsed / 1000 计算秒序号 seq，
 *    从根源消除“每次 sleep(1000) 累积漂移”问题。
 * 2. 缺口如实保留：若某段时期因异常延迟跳过若干秒，直接跳到当前 seq，绝不背靠背补采假数据。
 * 3. 遵守 DHT11 物理规格：仅在 3 秒对齐网格尝试测温，且保证两次测温间隔严格大于 2 秒；
 *    非测温时隙标记为 TEMP_NOT_DUE，读取失败标记为 TEMP_FAILED，绝不用旧值冒充新读数。
 * 4. 边沿触发事件：仅当温度告警级别或存储写满状态发生实质跃迁时才生成即时事件，避免告警风暴。
 */

#include "tracker.h"

#define SLOT_PERIOD_MS       1000ULL // 逐秒采样时隙周期：1000 ms
#define DHT11_GRID_PERIOD_MS 3000ULL // DHT11 标称测温网格周期：3000 ms
#define DHT11_MIN_GAP_MS     2000ULL // DHT11 手册要求的两次读取最小冷却间隔：> 2000 ms

// 校验标识字符串是否属于无需 JSON 转义的安全 ASCII 字符集（1..128 字节）。
static bool is_valid_identifier(const char *id)
{
    if (!id || id[0] == '\0') {
        return false;
    }
    for (size_t i = 0; id[i] != '\0'; ++i) {
        char ch = id[i];
        bool allowed = (ch >= '0' && ch <= '9') ||
                       (ch >= 'a' && ch <= 'z') ||
                       (ch >= 'A' && ch <= 'Z') ||
                       ch == '-' || ch == '_';
        if (i >= 128 || !allowed) {
            return false;
        }
    }
    return true;
}

bool tracker_init(Tracker *t, Config config, uint64_t origin_ms)
{
    bool ids_ok = is_valid_identifier(config.device) &&
                  is_valid_identifier(config.batch) &&
                  is_valid_identifier(config.boot) &&
                  is_valid_identifier(config.volume);
    bool limits_ok = config.low10 < config.high10;
    bool level_ok = (config.open_level == 0 || config.open_level == 1);

    if (!ids_ok || !limits_ok || !level_ok) {
        return false;
    }

    *t = (Tracker){
        .config = config,
        .origin_ms = origin_ms,
        .next_read_ms = origin_ms
    };
    return true;
}

// 依据配置的上下限（含边界为正常）判定温度告警级别。
static Alarm classify_temperature(const Config *config, int temp10)
{
    if (temp10 < config->low10) {
        return ALARM_LOW;
    }
    if (temp10 > config->high10) {
        return ALARM_HIGH;
    }
    return ALARM_NORMAL;
}

bool tracker_tick(Tracker *t, Stamp now, ReadFrame read, void *context, Tick *out)
{
    // 拒绝单调时钟回退
    if (now.uptime_ms < t->origin_ms) {
        return false;
    }

    uint64_t elapsed_ms = now.uptime_ms - t->origin_ms;
    uint64_t slot_seq = elapsed_ms / SLOT_PERIOD_MS;
    if (slot_seq < t->next_seq) {
        return false; // 尚未进入下一个 1 秒时隙
    }

    // 直接推进到 slot_seq + 1；中间若因阻塞跳过时隙则保留序号缺口，不背靠背补采
    t->next_seq = slot_seq + 1;

    Alarm prev_alarm = t->latest.alarm;
    Sample sample = {
        .time = now,
        .seq = slot_seq,
        .reading = TEMP_NOT_DUE,
        .temp10 = 0,
        .alarm = prev_alarm, // 默认沿用上次有效判定，未测温或失败不改变告警状态
        .door = t->door,
        .storage = t->storage
    };
    *out = (Tick){0};

    // 仅在到达 3 秒测温网格时才触发 DHT11 读取
    if (now.uptime_ms >= t->next_read_ms) {
        // 计算下一个 3 秒对齐时刻；若距本次读取不足或等于 2 秒，则顺延一格以保护传感器恢复时间
        t->next_read_ms = t->origin_ms + (elapsed_ms / DHT11_GRID_PERIOD_MS + 1) * DHT11_GRID_PERIOD_MS;
        if (t->next_read_ms - now.uptime_ms <= DHT11_MIN_GAP_MS) {
            t->next_read_ms += DHT11_GRID_PERIOD_MS;
        }

        uint8_t frame[5];
        sample.reading = TEMP_FAILED;
        if (read(context, frame) && dht11_decode(frame, &sample.temp10)) {
            sample.reading = TEMP_VALID;
            sample.alarm = classify_temperature(&t->config, sample.temp10);
            t->last_valid = sample;

            // 状态跃迁检测：首次由 UNKNOWN 进入 NORMAL 属于冷启动常态，不发“恢复”事件
            bool changed = (sample.alarm != prev_alarm);
            bool initial_normal = (prev_alarm == ALARM_UNKNOWN && sample.alarm == ALARM_NORMAL);
            if (changed && !initial_normal) {
                EventKind kind = (sample.alarm == ALARM_LOW)  ? TOO_LOW
                                 : (sample.alarm == ALARM_HIGH) ? TOO_HIGH
                                                                : RECOVERED;
                out->event = (Event){
                    .time = now,
                    .seq = t->event_seq++,
                    .sample_seq = slot_seq,
                    .kind = kind,
                    .temp10 = sample.temp10
                };
                out->has_event = true;
            }
        }
    }

    t->latest = sample;
    out->sample = sample;
    return true;
}

// 更新存储健康状态；仅在“正常 <-> 空间已满”边沿切换时生成即时事件（普通 I/O 错误不误报为写满）。
bool tracker_storage(Tracker *t, Stamp now, Storage state, Event *out)
{
    t->storage = state;
    bool now_full = (state == STORE_FULL);
    if (state == STORE_ERROR || t->full == now_full) {
        return false;
    }

    t->full = now_full;
    *out = (Event){
        .time = now,
        .seq = t->event_seq++,
        .sample_seq = 0,
        .kind = t->full ? DISK_FULL : DISK_RECOVERED,
        .temp10 = 0
    };
    return true;
}
