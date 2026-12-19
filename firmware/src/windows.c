#include "windows.h"

bool window_due(const Window *w, unsigned seconds, uint64_t elapsed_ms)
{
    return w->count && elapsed_ms / 1000 >= w->first_seq + seconds;
}

bool window_push(Window *w, unsigned seconds, const Tick *tick)
{
    uint64_t seq = tick->sample.seq;
    if ((seconds != 10 && seconds != 30) || w->count >= seconds) {
        return false;
    }
    if (!w->count) {
        w->first_seq = seq - seq % seconds;
    } else if (seq >= w->first_seq + seconds || seq <= w->ticks[w->count - 1].sample.seq) {
        return false;
    }
    w->ticks[w->count++] = *tick;
    return true;
}

size_t window_fragment(const Window *w, const Config *config, size_t *cursor,
                       char *dst, size_t capacity)
{
    if (*cursor >= w->count || capacity < 4) {
        return 0;
    }
    size_t i = *cursor;
    size_t used = 1;
    dst[0] = '[';
    for (; i < w->count; ++i) {
        const Tick *tick = &w->ticks[i];
        size_t pos = used;
        if (i != *cursor) {
            dst[pos++] = ',';
        }
        // Reserve one byte for the closing bracket in addition to the encoder's NUL.
        size_t n = sample_json(config, &tick->sample, dst + pos, capacity - pos - 1);
        if (!n) {
            break;
        }
        pos += n;
        if (tick->has_event) {
            dst[pos++] = ',';
            n = event_json(config, &tick->event, dst + pos, capacity - pos - 1);
            if (!n) {
                break;
            }
            pos += n;
        }
        used = pos;
    }
    if (i == *cursor) {
        return 0;
    }
    *cursor = i;
    dst[used++] = ']';
    dst[used] = '\0';
    return used;
}
