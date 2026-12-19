#pragma once
#include "tracker.h"

typedef struct {
    uint64_t first_seq;
    Tick ticks[30];
    size_t count;
} Window;

// One instance per consumer. A nonempty closed window stays intact until accepted.
bool window_due(const Window *w, unsigned seconds, uint64_t elapsed_ms);
bool window_push(Window *w, unsigned seconds, const Tick *tick);

// Encodes whole ticks as an array of records. Cursor advances only on success.
// A retry uses the original cursor and the same payload capacity.
size_t window_fragment(const Window *w, const Config *config, size_t *cursor,
                       char *dst, size_t capacity);
