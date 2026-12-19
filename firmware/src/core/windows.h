#pragma once
#include "tracker.h"

typedef struct {
    uint64_t first_seq;
    Tick ticks[30];
    size_t count;
} Window;

bool window_due(const Window *window, unsigned seconds, uint64_t elapsed_ms);
bool window_push(Window *window, unsigned seconds, const Tick *tick);
