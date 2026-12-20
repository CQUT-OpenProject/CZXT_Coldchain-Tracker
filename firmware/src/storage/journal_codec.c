#include "journal_codec.h"
#include "lfs.h"
#include <string.h>

// V1 固定小端布局，不使用编译器结构体对齐或枚举宽度。
static uint64_t number(uint8_t **cursor, unsigned width, bool write, uint64_t value)
{
    uint64_t result = 0;
    for (unsigned i = 0; i < width; ++i) {
        if (write)
            **cursor = (uint8_t)(value >> (8 * i));
        result |= (uint64_t)**cursor << (8 * i);
        ++*cursor;
    }
    return result;
}

static void bytes(uint8_t **cursor, char *s, size_t size, bool write)
{
    if (write)
        memcpy(*cursor, s, size);
    else
        memcpy(s, *cursor, size);
    *cursor += size;
}

static size_t codec(uint8_t *wire, Volume *v, bool write)
{
    uint8_t *p = wire + 6;
    bytes(&p, v->device, 65, write);
    bytes(&p, v->boot, 17, write);
    bytes(&p, v->volume, 48, write);
    bytes(&p, v->batch, 25, write);
#define FIELD(x, n)                                                                                \
    do {                                                                                           \
        uint64_t raw = number(&p, n, write, (uint64_t)(x));                                        \
        if (!write)                                                                                \
            (x) = raw;                                                                             \
    } while (0)
    FIELD(v->low10, 4);
    FIELD(v->high10, 4);
    FIELD(v->count, 1);
    FIELD(v->events, 1);
    if (!v->count || v->count > 30 || v->events > 10 || v->device[64] || v->boot[16] ||
        v->volume[47] || v->batch[24] || !v->batch[0] || v->low10 >= v->high10)
        return 0;
    for (unsigned i = 0; i < v->count; i++) {
        Sample *s = &v->samples[i];
        FIELD(s->time.uptime_ms, 8);
        FIELD(s->time.utc_ms, 8);
        FIELD(s->seq, 8);
        FIELD(s->reading, 1);
        FIELD(s->temp10, 4);
        FIELD(s->alarm, 1);
        FIELD(s->door, 1);
        FIELD(s->storage, 1);
        if (s->reading > TEMP_VALID || s->alarm > ALARM_HIGH || s->door > DOOR_CLOSED ||
            s->storage > STORE_ERROR)
            return 0;
    }
    for (unsigned i = 0; i < v->events; i++) {
        Event *e = &v->alerts[i];
        FIELD(e->time.uptime_ms, 8);
        FIELD(e->time.utc_ms, 8);
        FIELD(e->seq, 8);
        FIELD(e->sample_seq, 8);
        FIELD(e->kind, 1);
        FIELD(e->temp10, 4);
        if (e->kind > DISK_RECOVERED)
            return 0;
    }
#undef FIELD
    return (size_t)(p - wire) + 4;
}
_Static_assert(171 + 30 * 32 + 10 * 37 + 4 <= JOURNAL_CAPACITY, "wire capacity");

static bool envelope(uint8_t *wire, size_t n, bool write)
{
    if (n < 10 || n > JOURNAL_CAPACITY)
        return false;
    uint8_t *p = wire;
    if (number(&p, 4, write, 0x01314343) != 0x01314343 || number(&p, 2, write, n) != n)
        return false;
    uint32_t crc = lfs_crc(UINT32_MAX, wire, n - 4);
    p = wire + n - 4;
    return number(&p, 4, write, crc) == crc;
}


size_t encode_volume(uint8_t *wire, Volume *data)
{
    size_t n = codec(wire, data, true);
    return envelope(wire, n, true) ? n : 0;
}

bool decode_volume(uint8_t *wire, size_t length, Volume *out)
{
    memset(out, 0, sizeof(*out));
    return envelope(wire, length, false) && codec(wire, out, false) == length;
}

bool decode_trip(uint8_t *wire, Trip *out)
{
    if (!envelope(wire, TRIP_BYTES, false))
        return false;
    uint8_t *p = wire + 6;
    out->effective = number(&p, 8, false, 0);
    out->version = number(&p, 4, false, 0);
    bytes(&p, out->batch, 25, false);
    bytes(&p, out->operation, 33, false);
    return out->version && !out->batch[24] && !out->operation[32];
}

void encode_trip(uint8_t *wire, const Trip *next)
{
    Trip copy = *next;
    uint8_t *p = wire + 6;
    number(&p, 8, true, next->effective);
    number(&p, 4, true, next->version);
    bytes(&p, copy.batch, 25, true);
    bytes(&p, copy.operation, 33, true);
    envelope(wire, TRIP_BYTES, true);
}
