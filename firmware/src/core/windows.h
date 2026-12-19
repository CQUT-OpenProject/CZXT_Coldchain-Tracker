#pragma once
#include "tracker.h"

typedef struct {
    uint64_t first_seq;
    Tick ticks[30];
    size_t count;
} Window;
