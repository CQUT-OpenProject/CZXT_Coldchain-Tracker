#pragma once
#include "tracker.h"

typedef struct {
    uint64_t first_seq;
    Tick ticks[30];
    size_t count;
} Window;

// 每个消费方各持有一个实例；非空已关闭窗口在被接收前保持不变。
bool window_due(const Window *w, unsigned seconds, uint64_t elapsed_ms);
bool window_push(Window *w, unsigned seconds, const Tick *tick);

// 将完整时隙编码为记录数组；仅在成功时推进游标。
// 重试时必须沿用原游标和相同容量上限。
size_t window_fragment(const Window *w, const Config *config, size_t *cursor,
                       char *dst, size_t capacity);
