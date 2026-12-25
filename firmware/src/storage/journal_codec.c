/*
 * 日志卷（Volume）与运输批次状态（Trip）的 V1 固定小端二进制编解码器。
 *
 * 设计要点：
 * 1. 不直接把 C 结构体 memcpy 到 Flash，避免受编译器字节对齐、填充字节和枚举宽度影响。
 * 2. 所有帧均采用统一封装格式，便于掉电恢复时快速识别半写、截断或比特翻转：
 *
 *   +------------+------------+-----------------------------+------------+
 *   | Magic (4B) | Length(2B) |       Payload (N - 10 B)    | CRC32 (4B) |
 *   +------------+------------+-----------------------------+------------+
 *     0x01314343    总字节数 N    小端编码的业务字段            覆写前 N-4 字节
 *     ("CC1\x01")
 *
 * 3. 编码与解码写成完全独立、线性执行的函数，方便逐字段核对布局与边界条件。
 */

#include "journal_codec.h"
#include "lfs.h"
#include <string.h>

// 帧头魔数（小端字节序对应 ASCII "CC1" + 版本号 1）
#define JOURNAL_MAGIC         0x01314343u
#define JOURNAL_HEADER_BYTES  6u
#define JOURNAL_CRC_BYTES     4u
#define JOURNAL_MIN_FRAME     (JOURNAL_HEADER_BYTES + JOURNAL_CRC_BYTES)

// 日志卷各段固定字节数：用于编译期容量断言与解码前长度校验
#define VOLUME_META_BYTES     (65u + 17u + 48u + 25u + 4u + 4u + 1u + 1u) // 165 字节
#define VOLUME_SAMPLE_BYTES   (8u + 8u + 8u + 1u + 4u + 1u + 1u + 1u)     // 32 字节/条
#define VOLUME_EVENT_BYTES    (8u + 8u + 8u + 8u + 1u + 4u)               // 37 字节/条

#define VOLUME_WIRE_LEN(samples, events) \
    (JOURNAL_HEADER_BYTES + VOLUME_META_BYTES + \
     (size_t)(samples) * VOLUME_SAMPLE_BYTES + \
     (size_t)(events) * VOLUME_EVENT_BYTES + JOURNAL_CRC_BYTES)

_Static_assert(VOLUME_WIRE_LEN(30u, 10u) <= JOURNAL_CAPACITY,
               "序列化缓冲区 JOURNAL_CAPACITY 不足以容纳满载日志卷");

/* ========================== 小端基础读写工具 ========================== */

static void write_le(uint8_t **cursor, uint64_t value, unsigned bytes)
{
    uint8_t *dst = *cursor;
    for (unsigned i = 0; i < bytes; ++i) {
        dst[i] = (uint8_t)((value >> (8u * i)) & 0xffu);
    }
    *cursor += bytes;
}

static uint64_t read_le(const uint8_t **cursor, unsigned bytes)
{
    const uint8_t *src = *cursor;
    uint64_t value = 0;
    for (unsigned i = 0; i < bytes; ++i) {
        value |= (uint64_t)src[i] << (8u * i);
    }
    *cursor += bytes;
    return value;
}

static void write_bytes(uint8_t **cursor, const void *src, size_t size)
{
    memcpy(*cursor, src, size);
    *cursor += size;
}

static void read_bytes(const uint8_t **cursor, void *dst, size_t size)
{
    memcpy(dst, *cursor, size);
    *cursor += size;
}

/* ========================== 帧头与尾部 CRC 封装 ========================== */

// 写入帧头（魔数 + 总长度）并在末尾附加 LittleFS CRC32 校验值。
static bool write_envelope(uint8_t *wire, size_t total_len)
{
    if (total_len < JOURNAL_MIN_FRAME || total_len > JOURNAL_CAPACITY) {
        return false;
    }
    uint8_t *header = wire;
    write_le(&header, JOURNAL_MAGIC, 4);
    write_le(&header, total_len, 2);

    // CRC 覆盖魔数、长度字段和全部业务载荷（即除末尾 4 字节 CRC 外的所有字节）
    uint32_t crc = lfs_crc(UINT32_MAX, wire, total_len - JOURNAL_CRC_BYTES);
    uint8_t *trailer = wire + total_len - JOURNAL_CRC_BYTES;
    write_le(&trailer, crc, 4);
    return true;
}

// 校验帧头魔数、帧长度声明以及尾部 CRC32，确认数据未截断、未损坏。
static bool verify_envelope(const uint8_t *wire, size_t total_len)
{
    if (total_len < JOURNAL_MIN_FRAME || total_len > JOURNAL_CAPACITY) {
        return false;
    }
    const uint8_t *header = wire;
    uint32_t magic = (uint32_t)read_le(&header, 4);
    uint16_t declared_len = (uint16_t)read_le(&header, 2);
    if (magic != JOURNAL_MAGIC || declared_len != total_len) {
        return false;
    }

    uint32_t expected_crc = lfs_crc(UINT32_MAX, wire, total_len - JOURNAL_CRC_BYTES);
    const uint8_t *trailer = wire + total_len - JOURNAL_CRC_BYTES;
    uint32_t stored_crc = (uint32_t)read_le(&trailer, 4);
    return stored_crc == expected_crc;
}

/* ========================== 日志卷（Volume）字段校验 ========================== */

static bool volume_meta_valid(const Volume *v)
{
    // 必须至少包含 1 条采样，且不超过单卷容量上限（30 条采样、10 条事件）
    if (v->count == 0 || v->count > 30 || v->events > 10) {
        return false;
    }
    // 所有定长字符串字段末尾必须以 '\0' 结尾，且批次名不能为空
    if (v->device[64] != '\0' || v->boot[16] != '\0' ||
        v->volume[47] != '\0' || v->batch[24] != '\0' || v->batch[0] == '\0') {
        return false;
    }
    // 低温阈值必须严格小于高温阈值
    if (v->low10 >= v->high10) {
        return false;
    }
    return true;
}

static bool sample_enums_valid(const Sample *s)
{
    return s->reading <= TEMP_VALID &&
           s->alarm <= ALARM_HIGH &&
           s->door <= DOOR_CLOSED &&
           s->storage <= STORE_ERROR;
}

/* ========================== 日志卷（Volume）编解码 ========================== */

size_t encode_volume(uint8_t *wire, Volume *data)
{
    if (!volume_meta_valid(data)) {
        return 0;
    }

    // 预留前 6 字节帧头，由最后的 write_envelope 统一回填
    uint8_t *p = wire + JOURNAL_HEADER_BYTES;

    // 1. 写入卷级元信息（设备、启动、卷号、批次、阈值、条数）
    write_bytes(&p, data->device, sizeof(data->device));
    write_bytes(&p, data->boot, sizeof(data->boot));
    write_bytes(&p, data->volume, sizeof(data->volume));
    write_bytes(&p, data->batch, sizeof(data->batch));
    write_le(&p, (uint32_t)data->low10, 4);
    write_le(&p, (uint32_t)data->high10, 4);
    write_le(&p, data->count, 1);
    write_le(&p, data->events, 1);

    // 2. 逐条写入采样记录（每条固定 32 字节）
    for (unsigned i = 0; i < data->count; ++i) {
        const Sample *s = &data->samples[i];
        if (!sample_enums_valid(s)) {
            return 0;
        }
        write_le(&p, s->time.uptime_ms, 8);
        write_le(&p, (uint64_t)s->time.utc_ms, 8);
        write_le(&p, s->seq, 8);
        write_le(&p, s->reading, 1);
        write_le(&p, (uint32_t)s->temp10, 4);
        write_le(&p, s->alarm, 1);
        write_le(&p, s->door, 1);
        write_le(&p, s->storage, 1);
    }

    // 3. 逐条写入告警事件记录（每条固定 37 字节）
    for (unsigned i = 0; i < data->events; ++i) {
        const Event *e = &data->alerts[i];
        if (e->kind > DISK_RECOVERED) {
            return 0;
        }
        write_le(&p, e->time.uptime_ms, 8);
        write_le(&p, (uint64_t)e->time.utc_ms, 8);
        write_le(&p, e->seq, 8);
        write_le(&p, e->sample_seq, 8);
        write_le(&p, e->kind, 1);
        write_le(&p, (uint32_t)e->temp10, 4);
    }

    // 4. 计算总帧长并封装帧头与尾部 CRC32
    size_t total_len = (size_t)(p - wire) + JOURNAL_CRC_BYTES;
    return write_envelope(wire, total_len) ? total_len : 0;
}

bool decode_volume(uint8_t *wire, size_t length, Volume *out)
{
    memset(out, 0, sizeof(*out));

    // 1. 先校验整体帧头、长度声明与 CRC32，防止解析损坏数据
    if (!verify_envelope(wire, length) || length < VOLUME_WIRE_LEN(0u, 0u)) {
        return false;
    }

    const uint8_t *p = wire + JOURNAL_HEADER_BYTES;

    // 2. 读取卷级元信息并校验字段合法性
    read_bytes(&p, out->device, sizeof(out->device));
    read_bytes(&p, out->boot, sizeof(out->boot));
    read_bytes(&p, out->volume, sizeof(out->volume));
    read_bytes(&p, out->batch, sizeof(out->batch));
    out->low10 = (int)(int32_t)read_le(&p, 4);
    out->high10 = (int)(int32_t)read_le(&p, 4);
    out->count = (unsigned)read_le(&p, 1);
    out->events = (unsigned)read_le(&p, 1);

    // 3. 在读取变长数组之前，先核对元数据与总帧长是否严丝合缝，避免越界读取
    if (!volume_meta_valid(out) || length != VOLUME_WIRE_LEN(out->count, out->events)) {
        return false;
    }

    // 4. 逐条读取采样记录并校验枚举取值范围
    for (unsigned i = 0; i < out->count; ++i) {
        Sample *s = &out->samples[i];
        s->time.uptime_ms = read_le(&p, 8);
        s->time.utc_ms = (int64_t)read_le(&p, 8);
        s->seq = read_le(&p, 8);
        s->reading = (Reading)read_le(&p, 1);
        s->temp10 = (int)(int32_t)read_le(&p, 4);
        s->alarm = (Alarm)read_le(&p, 1);
        s->door = (Door)read_le(&p, 1);
        s->storage = (Storage)read_le(&p, 1);
        if (!sample_enums_valid(s)) {
            return false;
        }
    }

    // 5. 逐条读取告警事件记录并校验事件类型
    for (unsigned i = 0; i < out->events; ++i) {
        Event *e = &out->alerts[i];
        e->time.uptime_ms = read_le(&p, 8);
        e->time.utc_ms = (int64_t)read_le(&p, 8);
        e->seq = read_le(&p, 8);
        e->sample_seq = read_le(&p, 8);
        e->kind = (EventKind)read_le(&p, 1);
        e->temp10 = (int)(int32_t)read_le(&p, 4);
        if (e->kind > DISK_RECOVERED) {
            return false;
        }
    }

    return true;
}

/* ========================== 运输批次状态（Trip）编解码 ========================== */

void encode_trip(uint8_t *wire, const Trip *next)
{
    uint8_t *p = wire + JOURNAL_HEADER_BYTES;
    write_le(&p, next->effective, 8);
    write_le(&p, next->version, 4);
    write_bytes(&p, next->batch, sizeof(next->batch));
    write_bytes(&p, next->operation, sizeof(next->operation));
    write_envelope(wire, TRIP_BYTES);
}

bool decode_trip(uint8_t *wire, Trip *out)
{
    if (!verify_envelope(wire, TRIP_BYTES)) {
        return false;
    }

    const uint8_t *p = wire + JOURNAL_HEADER_BYTES;
    out->effective = read_le(&p, 8);
    out->version = (uint32_t)read_le(&p, 4);
    read_bytes(&p, out->batch, sizeof(out->batch));
    read_bytes(&p, out->operation, sizeof(out->operation));

    // 已持久化的运输状态版本号必须从 1 开始，且字符串必须以 '\0' 结尾
    return out->version > 0 && out->batch[24] == '\0' && out->operation[32] == '\0';
}
