/*
 * 采样记录与告警事件的定长安全 JSON 序列化模块。
 *
 * 内存安全设计：
 * 1. 全程使用带缓冲区上限检查的 snprintf，若发生截断（返回值 <= 0 或 >= 剩余容量），
 *    统一返回 0 拒绝输出半截 JSON，从根源杜绝固定缓冲越界写坏相邻内存。
 * 2. 所有标识字段已在 tracker_init 阶段限定为安全 ASCII 字符集，无需动态转义内存分配。
 * 3. 温度以 0.1 ℃ 定点整数格式化为 "x.y"，避免链接嵌入式的浮点 printf 支持（节省栈与 Flash）。
 */

#include "tracker.h"
#include <inttypes.h>
#include <stdio.h>

// 格式化公共 JSON 头部字段（deviceId / batchId / bootId / volumeId / uptimeMs / atMs）。
static size_t format_common_header(const Config *c, Stamp time, char *dst, size_t size)
{
    char utc_str[24] = "null";
    if (time.utc_ms >= 0) {
        snprintf(utc_str, sizeof(utc_str), "%" PRId64, time.utc_ms);
    }

    int written = snprintf(
        dst, size,
        "{\"deviceId\":\"%s\",\"batchId\":\"%s\",\"bootId\":\"%s\",\"volumeId\":\"%s\","
        "\"uptimeMs\":%" PRIu64 ",\"atMs\":%s,",
        c->device, c->batch, c->boot, c->volume, time.uptime_ms, utc_str);

    // 严格核对未发生截断（snprintf 返回值必须严格小于缓冲区容量）
    if (written <= 0 || (size_t)written >= size) {
        return 0;
    }
    return (size_t)written;
}

// 将 0.1 ℃ 定点整数转换为十进制字符串（如 25 -> "2.5"，-5 -> "-0.5"）。
// 对负数先转 unsigned 再取补（0u - (unsigned)tenths），避免 INT_MIN 直接取反的未定义行为。
static void format_celsius_tenths(char dst[16], int tenths)
{
    unsigned magnitude = (tenths < 0) ? (0u - (unsigned)tenths) : (unsigned)tenths;
    snprintf(dst, 16, "%s%u.%u", (tenths < 0) ? "-" : "", magnitude / 10, magnitude % 10);
}

size_t sample_json(const Config *c, const Sample *s, char *dst, size_t size)
{
    static const char *const reading_names[] = {"not_due", "failed", "valid"};
    static const char *const alarm_names[] = {"unknown", "normal", "low", "high"};
    static const char *const door_names[] = {"error", "open", "closed"};
    static const char *const storage_names[] = {"ok", "full", "error"};

    size_t pos = format_common_header(c, s->time, dst, size);
    if (pos == 0) {
        return 0;
    }

    char value_str[16] = "null";
    char low_str[16];
    char high_str[16];
    format_celsius_tenths(low_str, c->low10);
    format_celsius_tenths(high_str, c->high10);
    if (s->reading == TEMP_VALID) {
        format_celsius_tenths(value_str, s->temp10);
    }

    int written = snprintf(
        dst + pos, size - pos,
        "\"seq\":%" PRIu64 ",\"temperature\":{\"status\":\"%s\",\"valueC\":%s},"
        "\"door\":\"%s\",\"lowC\":%s,\"highC\":%s,\"alarm\":\"%s\",\"storage\":\"%s\"}",
        s->seq, reading_names[s->reading], value_str, door_names[s->door],
        low_str, high_str, alarm_names[s->alarm], storage_names[s->storage]);

    if (written <= 0 || (size_t)written >= size - pos) {
        return 0;
    }
    return pos + (size_t)written;
}

size_t event_json(const Config *c, const Event *e, char *dst, size_t size)
{
    static const char *const kind_names[] = {
        "temperature_low",
        "temperature_high",
        "temperature_recovered",
        "storage_full",
        "storage_recovered"
    };

    size_t pos = format_common_header(c, e->time, dst, size);
    if (pos == 0) {
        return 0;
    }

    // 温度类事件（TOO_LOW / TOO_HIGH / RECOVERED）附带关联采样序号、实测温度与当时阈值
    char detail_extra[160] = "";
    if (e->kind <= RECOVERED) {
        char value_str[16];
        char low_str[16];
        char high_str[16];
        format_celsius_tenths(value_str, e->temp10);
        format_celsius_tenths(low_str, c->low10);
        format_celsius_tenths(high_str, c->high10);

        int detail_len = snprintf(
            detail_extra, sizeof(detail_extra),
            ",\"sampleSeq\":%" PRIu64 ",\"valueC\":%s,\"lowC\":%s,\"highC\":%s",
            e->sample_seq, value_str, low_str, high_str);
        if (detail_len < 0 || (size_t)detail_len >= sizeof(detail_extra)) {
            return 0;
        }
    }

    int written = snprintf(
        dst + pos, size - pos,
        "\"eventSeq\":%" PRIu64 ",\"detail\":{\"kind\":\"%s\"%s}}",
        e->seq, kind_names[e->kind], detail_extra);

    if (written <= 0 || (size_t)written >= size - pos) {
        return 0;
    }
    return pos + (size_t)written;
}
