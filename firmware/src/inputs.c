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

// Poll faster than the debounce interval. An I/O fault cancels pending edges.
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

// Synthetic out-and-back route, one minute per leg. Never infer position from a sensor.
void route_position(uint64_t elapsed_ms, int *lat_e6, int *lon_e6)
{
    int step = (int)((elapsed_ms / 1000) % 120);
    if (step > 60) {
        step = 120 - step;
    }
    *lat_e6 = 22300000 + step * 30;
    *lon_e6 = 114100000 + step * 60;
}
