#pragma once

#include "tracker.h"

/*
 * 定长静态时间窗口缓冲区（固定支持 10 秒落盘窗口或 30 秒上报窗口）。
 * 全程静态分配，无堆内存申请。
 */
typedef struct {
    uint64_t first_seq; // 本窗口对齐后的起始秒序号（10 或 30 的整数倍）
    Tick ticks[30];     // 窗口内收集的逐秒采样及伴随事件
    size_t count;       // 已收集条数
} Window;

// 判断非空窗口是否已经跨越其时间边界（即便尾部缺样也能按时触发结算）。
bool window_due(const Window *window, unsigned seconds, uint64_t elapsed_ms);

// 向窗口追加一条采样；若窗口周期非法、已满、跨窗或序号未严格递增则返回 false。
bool window_push(Window *window, unsigned seconds, const Tick *tick);
