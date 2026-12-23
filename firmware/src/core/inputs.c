/*
 * 传感器原始输入解码与去抖模块：
 * 1. DHT11 5 字节单总线数据帧校验与温度解码（0.1 ℃ 整数定点）
 * 2. 槽型光耦门磁开关的软件去抖状态机
 */

#include "tracker.h"

/*
 * 解码 DHT11 返回的 5 字节帧：
 *   frame[0] = 湿度整数（0..100）
 *   frame[1] = 湿度小数
 *   frame[2] = 温度整数（0..50）
 *   frame[3] = 温度小数（0..9）
 *   frame[4] = 校验和 = (frame[0] + frame[1] + frame[2] + frame[3]) & 0xFF
 */
bool dht11_decode(const uint8_t frame[5], int *temp10)
{
    uint8_t checksum = (uint8_t)(frame[0] + frame[1] + frame[2] + frame[3]);
    int decoded_temp10 = frame[2] * 10 + frame[3];

    if (checksum != frame[4] || frame[0] > 100 || frame[3] > 9 || decoded_temp10 > 500) {
        return false;
    }
    *temp10 = decoded_temp10;
    return true;
}

/*
 * 光耦门磁软件去抖：
 * - 需以短于 debounce_ms 的频率持续调用（真机主循环每 20ms 轮询一次，去抖窗口 30ms）；
 * - 遇到非法电平（非 0/1，表示读引脚故障）立即置 DOOR_ERROR 并取消未决边沿；
 * - 只有新电平连续稳定维持满 debounce_ms 后，才正式更新 t->door。
 */
void tracker_opto(Tracker *t, uint64_t now_ms, int level)
{
    if (level != 0 && level != 1) {
        t->candidate = DOOR_ERROR;
        t->door = DOOR_ERROR;
        return;
    }

    Door observed = (level == t->config.open_level) ? DOOR_OPEN : DOOR_CLOSED;
    if (observed != t->candidate || now_ms < t->candidate_ms) {
        // 状态发生变化或时钟异常回退：重新记录候选状态起始时刻
        t->candidate = observed;
        t->candidate_ms = now_ms;
    }

    if (now_ms - t->candidate_ms >= t->config.debounce_ms) {
        t->door = observed;
    }
}
