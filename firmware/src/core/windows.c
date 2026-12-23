/*
 * 10 秒 / 30 秒对齐时间窗口管理工具。
 */

#include "windows.h"

bool window_due(const Window *window, unsigned seconds, uint64_t elapsed_ms)
{
    uint64_t current_seq = elapsed_ms / 1000;
    return window->count > 0 && current_seq >= window->first_seq + seconds;
}

bool window_push(Window *window, unsigned seconds, const Tick *tick)
{
    uint64_t seq = tick->sample.seq;

    // 仅允许 10 秒（日志）或 30 秒（上报）两种标准窗口周期，且不能超过容量上限
    if ((seconds != 10 && seconds != 30) || window->count >= seconds) {
        return false;
    }

    if (window->count == 0) {
        // 首条采样写入时，将窗口起点向下对齐到 seconds 的整数倍（如 0, 10, 20 或 0, 30, 60）
        window->first_seq = seq - (seq % seconds);
    } else {
        // 后续采样必须仍落在同一窗口区间内，且序号严格大于窗口内最后一条（防止重复或乱序）
        uint64_t window_end_seq = window->first_seq + seconds;
        uint64_t last_seq = window->ticks[window->count - 1].sample.seq;
        if (seq >= window_end_seq || seq <= last_seq) {
            return false;
        }
    }

    window->ticks[window->count++] = *tick;
    return true;
}
