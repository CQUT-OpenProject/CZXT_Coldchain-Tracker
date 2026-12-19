#include "windows.h"

bool window_due(const Window *window, unsigned seconds, uint64_t elapsed_ms)
{
    return window->count && elapsed_ms / 1000 >= window->first_seq + seconds;
}

bool window_push(Window *window, unsigned seconds, const Tick *tick)
{
    uint64_t seq = tick->sample.seq;
    if ((seconds != 10 && seconds != 30) || window->count >= seconds) {
        return false;
    }
    if (!window->count) {
        window->first_seq = seq - seq % seconds;
    } else if (seq >= window->first_seq + seconds ||
               seq <= window->ticks[window->count - 1].sample.seq) {
        return false;
    }
    window->ticks[window->count++] = *tick;
    return true;
}
