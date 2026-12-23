#pragma once

#include "bench_store.h"
#include <stddef.h>

/*
 * 持久化日志卷与运输批次状态的二进制序列化参数：
 * - JOURNAL_CAPACITY：单个封存卷序列化后的最大缓冲区容量（字节）
 * - TRIP_BYTES：运输状态记录的固定字节长度
 *   = 帧头(6) + 生效时间(8) + 版本号(4) + 批次名(25) + 操作号(33) + CRC32(4) = 80 字节
 */
enum {
    JOURNAL_CAPACITY = 2048,
    TRIP_BYTES = 6 + 8 + 4 + 25 + 33 + 4
};

// 将日志卷编码为带魔数、长度和 CRC32 校验的小端字节流；失败返回 0。
size_t encode_volume(uint8_t *wire, Volume *data);

// 校验并解码日志卷字节流；校验失败或字段非法时返回 false。
bool decode_volume(uint8_t *wire, size_t length, Volume *out);

// 将运输状态记录编码为固定 TRIP_BYTES 字节的小端字节流。
void encode_trip(uint8_t *wire, const Trip *next);

// 校验并解码运输状态记录字节流；失败返回 false。
bool decode_trip(uint8_t *wire, Trip *out);
