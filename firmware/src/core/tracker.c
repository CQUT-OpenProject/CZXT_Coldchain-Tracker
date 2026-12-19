#include "tracker.h"

static bool valid_id(const char *id)
{
    if (!id || !*id) {
        return false;
    }
    for (size_t i = 0; id[i]; ++i) {
        char c = id[i];
        if (i >= 128 || !((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') ||
                          (c >= 'A' && c <= 'Z') || c == '-' || c == '_')) {
            return false;
        }
    }
    return true;
}

bool tracker_init(Tracker *t, Config config, uint64_t origin_ms)
{
    if (!valid_id(config.device) || !valid_id(config.batch) || !valid_id(config.boot) ||
        !valid_id(config.volume) || config.low10 >= config.high10 ||
        (config.open_level != 0 && config.open_level != 1)) {
        return false;
    }
    *t = (Tracker){ .config = config, .origin_ms = origin_ms, .next_read_ms = origin_ms };
    return true;
}

static Alarm classify(const Config *config, int temp10)
{
    if (temp10 < config->low10) {
        return ALARM_LOW;
    }
    return temp10 > config->high10 ? ALARM_HIGH : ALARM_NORMAL;
}

bool tracker_tick(Tracker *t, Stamp now, ReadFrame read, void *context, Tick *out)
{
    if (now.uptime_ms < t->origin_ms) {
        return false;
    }
    uint64_t elapsed = now.uptime_ms - t->origin_ms;
    uint64_t seq = elapsed / 1000 / TRACKER_SAMPLE_SECONDS * TRACKER_SAMPLE_SECONDS;
    if (seq < t->next_seq) {
        return false;
    }
    // 跳过的时隙保持缺失，不得背靠背补采。
    t->next_seq = seq + TRACKER_SAMPLE_SECONDS;
    Alarm previous = t->latest.alarm;
    Sample s = { .time = now, .seq = seq, .door = t->door, .storage = t->storage,
                 .alarm = previous };
    *out = (Tick){0};
    if (now.uptime_ms >= t->next_read_ms) {
        uint8_t frame[5];
        // 采集与上报保持同一节奏，延迟时不留背靠背补采。
        uint64_t period = TRACKER_SAMPLE_SECONDS * 1000ULL;
        t->next_read_ms = t->origin_ms + (elapsed / period + 1) * period;
        if (t->next_read_ms - now.uptime_ms <= 2000) {
            t->next_read_ms += period;
        }
        s.reading = TEMP_FAILED;
        if (read(context, frame) && dht11_decode(frame, &s.temp10)) {
            s.reading = TEMP_VALID;
            s.alarm = classify(&t->config, s.temp10);
            t->last_valid = s;
            if (s.alarm != previous && !(previous == ALARM_UNKNOWN && s.alarm == ALARM_NORMAL)) {
                EventKind kind = s.alarm == ALARM_LOW ? TOO_LOW :
                                 s.alarm == ALARM_HIGH ? TOO_HIGH : RECOVERED;
                out->event = (Event){ now, t->event_seq++, seq, kind, s.temp10 };
                out->has_event = true;
            }
        }
    }
    t->latest = out->sample = s;
    return true;
}

// 由持有者在存储操作完成时调用，独立于下一次采样。
bool tracker_storage(Tracker *t, Stamp now, Storage state, Event *out)
{
    t->storage = state;
    if (state == STORE_ERROR || t->full == (state == STORE_FULL)) {
        return false;
    }
    t->full = state == STORE_FULL;
    *out = (Event){ .time = now, .seq = t->event_seq++,
                    .kind = t->full ? DISK_FULL : DISK_RECOVERED };
    return true;
}
