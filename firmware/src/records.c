#include "tracker.h"
#include <inttypes.h>
#include <stdio.h>

// The identifiers are restricted to the unescaped JSON-safe alphabet at init.
static size_t header(const Config *c, Stamp time, char *dst, size_t size)
{
    char utc[24] = "null";
    if (time.utc_ms >= 0) {
        snprintf(utc, sizeof utc, "%" PRId64, time.utc_ms);
    }
    int n = snprintf(dst, size,
        "{\"deviceId\":\"%s\",\"batchId\":\"%s\",\"bootId\":\"%s\",\"volumeId\":\"%s\","
        "\"uptimeMs\":%" PRIu64 ",\"atMs\":%s,", c->device, c->batch, c->boot,
        c->volume, time.uptime_ms, utc);
    return n > 0 && (size_t)n < size ? (size_t)n : 0;
}

// Avoid a dependency on floating-point printf support in the board SDK.
static void degrees(char dst[16], int tenths)
{
    unsigned magnitude = tenths < 0 ? 0u - (unsigned)tenths : (unsigned)tenths;
    snprintf(dst, 16, "%s%u.%u", tenths < 0 ? "-" : "", magnitude / 10, magnitude % 10);
}

size_t sample_json(const Config *c, const Sample *s, char *dst, size_t size)
{
    static const char *const reading[] = {"not_due", "failed", "valid"};
    static const char *const alarm[] = {"unknown", "normal", "low", "high"};
    static const char *const door[] = {"error", "open", "closed"};
    static const char *const storage[] = {"ok", "full", "error"};
    size_t pos = header(c, s->time, dst, size);
    if (!pos) {
        return 0;
    }
    char value[16] = "null", low[16], high[16];
    degrees(low, c->low10);
    degrees(high, c->high10);
    if (s->reading == TEMP_VALID) {
        degrees(value, s->temp10);
    }
    int n = snprintf(dst + pos, size - pos,
        "\"seq\":%" PRIu64 ",\"temperature\":{\"status\":\"%s\",\"valueC\":%s},"
        "\"door\":\"%s\",\"position\":{\"source\":\"simulated\",\"lat\":%d.%06d,\"lon\":%d.%06d},"
        "\"lowC\":%s,\"highC\":%s,\"alarm\":\"%s\",\"storage\":\"%s\"}",
        s->seq, reading[s->reading], value, door[s->door],
        s->lat_e6 / 1000000, s->lat_e6 % 1000000, s->lon_e6 / 1000000, s->lon_e6 % 1000000,
        low, high, alarm[s->alarm], storage[s->storage]);
    return n > 0 && (size_t)n < size - pos ? pos + (size_t)n : 0;
}

size_t event_json(const Config *c, const Event *e, char *dst, size_t size)
{
    static const char *const kinds[] = {"temperature_low", "temperature_high",
        "temperature_recovered", "storage_full", "storage_recovered"};
    size_t pos = header(c, e->time, dst, size);
    if (!pos) {
        return 0;
    }
    char detail[160] = "";
    if (e->kind <= RECOVERED) {
        char value[16], low[16], high[16];
        degrees(value, e->temp10);
        degrees(low, c->low10);
        degrees(high, c->high10);
        int len = snprintf(detail, sizeof detail,
            ",\"sampleSeq\":%" PRIu64 ",\"valueC\":%s,\"lowC\":%s,\"highC\":%s",
            e->sample_seq, value, low, high);
        if (len < 0 || (size_t)len >= sizeof detail) {
            return 0;
        }
    }
    int n = snprintf(dst + pos, size - pos,
        "\"eventSeq\":%" PRIu64 ",\"detail\":{\"kind\":\"%s\"%s}}", e->seq, kinds[e->kind], detail);
    return n > 0 && (size_t)n < size - pos ? pos + (size_t)n : 0;
}
