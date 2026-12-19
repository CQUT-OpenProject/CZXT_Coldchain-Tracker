#include "tracker.h"

bool dht11_decode(const uint8_t frame[5], int *temp10)
{
    uint8_t sum = (uint8_t)(frame[0] + frame[1] + frame[2] + frame[3]);
    if (sum != frame[4] || frame[0] > 100 || frame[3] > 9 ||
        frame[2] * 10 + frame[3] > 500) {
        return false;
    }
    *temp10 = frame[2] * 10 + frame[3];
    return true;
}

// 轮询频率高于去抖间隔；I/O 故障时取消未决边沿。
void tracker_opto(Tracker *t, uint64_t now_ms, int level)
{
    if (level != 0 && level != 1) {
        t->candidate = t->door = DOOR_ERROR;
        return;
    }
    Door state = level == t->config.open_level ? DOOR_OPEN : DOOR_CLOSED;
    if (state != t->candidate || now_ms < t->candidate_ms) {
        t->candidate_ms = now_ms;
        t->candidate = state;
    }
    if (now_ms - t->candidate_ms >= t->config.debounce_ms) {
        t->door = state;
    }
}
