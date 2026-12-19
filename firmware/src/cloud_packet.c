#include "cloud.h"
#include "lfs_util.h"
#include <string.h>
#include <stdio.h>

static bool field(const char **p, const char *end, char *out, size_t cap, const char *allowed)
{
    const char *stop = memchr(*p, ':', end - *p);
    if (!stop || stop == *p || (size_t)(stop - *p) >= cap) return false;
    for (const char *q = *p; q < stop; ++q) {
        if (!*q || !strchr(allowed, *q)) return false;
    }
    memcpy(out, *p, stop - *p);
    out[stop - *p] = 0;
    *p = stop + 1;
    return true;
}

bool cloud_decode(const char *line, size_t size, CloudLogin *login)
{
    const char digits[] = "0123456789";
    const char hex[] = "0123456789abcdef";
    const char suffix[] = ".iotda-device.cn-north-4.myhuaweicloud.com";
    if (size < 16 || size > 300 || memcmp(line, "CCI1=", 5)) return false;
    const char *p = line + 5, *end = line + size - 8;
    char crc[9], epoch[14];
    snprintf(crc, sizeof(crc), "%08x",
             (unsigned)(lfs_crc(UINT32_MAX, line, size - 9) ^ UINT32_MAX));
    if (memcmp(crc, end, 8)) return false;
    CloudLogin c = {0};
    if (!field(&p, end, c.host, sizeof(c.host), "abcdefghijklmnopqrstuvwxyz0123456789.-") ||
        !field(&p, end, c.device, sizeof(c.device),
               "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") ||
        !field(&p, end, c.boot, sizeof(c.boot), hex) || strlen(c.boot) != 16 ||
        !field(&p, end, epoch, sizeof(epoch), digits) || strlen(epoch) != 13 ||
        !field(&p, end, c.hour, sizeof(c.hour), digits) || strlen(c.hour) != 10 ||
        !field(&p, end, c.password, sizeof(c.password), hex) || strlen(c.password) != 64 ||
        p != end)
        return false;
    size_t len = strlen(c.host);
    if (len < sizeof(suffix) || strcmp(c.host + len - (sizeof(suffix) - 1), suffix)) return false;
    for (size_t i = 0; i < 13; ++i)
        c.epoch_ms = c.epoch_ms * 10 + epoch[i] - '0';
    if (c.epoch_ms < 1704067200000ULL || c.epoch_ms >= 2147483648000ULL) return false;
    *login = c;
    return true;
}

// These two MQTT 3.1.1 packet types are bounded to two remaining-length bytes.
static size_t finish(uint8_t *dst, size_t n, uint8_t type)
{
    size_t len = n - 3;
    if (len > 16383) return 0;
    dst[0] = type;
    dst[1] = (uint8_t)(len % 128);
    if (len < 128) {
        memmove(dst + 2, dst + 3, len);
        return n - 1;
    }
    dst[1] |= 0x80;
    dst[2] = (uint8_t)(len / 128);
    return n;
}

static size_t put_string(uint8_t *dst, const char *s)
{
    size_t n = strlen(s);
    dst[0] = (uint8_t)(n >> 8);
    dst[1] = (uint8_t)n;
    memcpy(dst + 2, s, n);
    return n + 2;
}

size_t mqtt_connect_packet(uint8_t *dst, size_t cap, const CloudLogin *c)
{
    char client[96];
    int len = snprintf(client, sizeof(client), "%s_0_1_%s", c->device, c->hour);
    if (len <= 0 || (size_t)len >= sizeof(client) ||
        cap < 19 + (size_t)len + strlen(c->device) + strlen(c->password))
        return 0;
    const uint8_t header[] = {0, 4, 'M', 'Q', 'T', 'T', 4, 0xc2, 0, 90};
    memcpy(dst + 3, header, sizeof(header));
    size_t n = 3 + sizeof(header);
    n += put_string(dst + n, client);
    n += put_string(dst + n, c->device);
    n += put_string(dst + n, c->password);
    return finish(dst, n, 0x10);
}

size_t mqtt_publish_packet(uint8_t *dst, size_t cap, const Config *cfg, uint16_t id,
                           const Sample *samples, size_t count, const Event *event)
{
    char topic[160];
    const char prefix[] = "{\"records\":[";
    int len = snprintf(topic, sizeof(topic), "$oc/devices/%s/sys/messages/up", cfg->device);
    if (!id || len <= 0 || (size_t)len >= sizeof(topic) ||
        cap < 10 + (size_t)len + sizeof(prefix) || count > 30 ||
        (event ? count != 0 : (!count || !samples)))
        return 0;
    size_t n = 3 + put_string(dst + 3, topic);
    dst[n++] = (uint8_t)(id >> 8);
    dst[n++] = (uint8_t)id;
    memcpy(dst + n, prefix, sizeof(prefix) - 1);
    n += sizeof(prefix) - 1;
    for (size_t i = 0; i < (event ? 1 : count); ++i) {
        if (i) dst[n++] = ',';
        size_t bytes = event ? event_json(cfg, event, (char *)dst + n, cap - n)
                             : sample_json(cfg, &samples[i], (char *)dst + n, cap - n);
        if (!bytes || bytes + 2 > cap - n) return 0;
        n += bytes;
    }
    dst[n++] = ']';
    dst[n++] = '}';
    return finish(dst, n, 0x32);
}

bool profile_decode(const char *line, size_t size, CloudProfile *out)
{
    const char suffix[] = ".iotda-device.cn-north-4.myhuaweicloud.com";
    const char hex[] = "0123456789abcdef";
    if (size < 16 || size > 304 || memcmp(line, "CCI2=", 5)) return false;
    char crc[9], key[129];
    snprintf(crc, sizeof(crc), "%08x",
             (unsigned)(lfs_crc(UINT32_MAX, line, size - 9) ^ UINT32_MAX));
    const char *p = line + 5, *end = line + size - 8;
    CloudProfile profile = {0};
    if (memcmp(crc, end, 8) ||
        !field(&p, end, profile.host, sizeof(profile.host), "abcdefghijklmnopqrstuvwxyz0123456789.-") ||
        !field(&p, end, profile.device, sizeof(profile.device),
               "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") ||
        !field(&p, end, key, sizeof(key), hex) || p != end) return false;
    size_t n = strlen(profile.host);
    if (n < sizeof(suffix) || strcmp(profile.host + n - sizeof(suffix) + 1, suffix) ||
        strlen(key) % 2) return false;
    profile.length = strlen(key) / 2;
    for (unsigned i = 0; i < profile.length; ++i)
        profile.secret[i] = (uint8_t)((strchr(hex, key[2*i]) - hex) * 16 +
                                      (strchr(hex, key[2*i+1]) - hex));
    *out = profile;
    return true;
}

uint64_t ntp_epoch(const uint8_t reply[48], const uint8_t nonce[8])
{
    if ((reply[0] & 7) != 4 || (reply[0] >> 6) == 3 || !reply[1] || reply[1] > 15 ||
        memcmp(reply + 24, nonce, 8)) return 0;
    uint32_t seconds = 0, fraction = 0;
    for (unsigned i = 0; i < 4; ++i) {
        seconds = seconds * 256 + reply[40+i];
        fraction = fraction * 256 + reply[44+i];
    }
    // A zero transmit timestamp means unspecified, not the 2036 era rollover.
    if (!seconds && !fraction) return 0;
    seconds -= 2208988800u;
    if (seconds < 1704067200u || seconds >= 2147483648u) return 0;
    return seconds * 1000ULL + ((fraction * 1000ULL) >> 32);
}

size_t mqtt_subscribe(uint8_t *dst, size_t cap, const char *device)
{
    char topic[160];
    int len = snprintf(topic, sizeof(topic), "$oc/devices/%s/sys/messages/down", device);
    if (len < 1 || (size_t)len >= sizeof(topic) || cap < (size_t)len + 8) return 0;
    dst[3] = 0;
    dst[4] = 1;
    size_t n = 5 + put_string(dst + 5, topic);
    dst[n++] = 0; // QoS 0, lost receipts cause idempotent re-delivery.
    return finish(dst, n, 0x82);
}

bool mqtt_receipt(const uint8_t *body, size_t n, const char *device, const char receipt[69])
{
    char topic[160];
    int len = snprintf(topic, sizeof(topic), "$oc/devices/%s/sys/messages/down", device);
    if (len < 1 || (size_t)len >= sizeof(topic) || n < (size_t)len + 2 || body[0] || body[1] != len ||
        memcmp(body + 2, topic, len) || !receipt[0])
        return false;
    body += len + 2;
    n -= len + 2;
    if (n == 68) return !memcmp(body, receipt, n);
    // Accept the system topic wrapper only for an exact content string.
    const char key[] = "\"content\"";
    for (size_t i = 0; i + sizeof(key) <= n; ++i) {
        if (memcmp(body + i, key, sizeof(key) - 1)) continue;
        i += sizeof(key) - 1;
        while (i < n && body[i] == ' ')
            ++i;
        if (i >= n || body[i++] != ':') return false;
        while (i < n && body[i] == ' ')
            ++i;
        return n - i >= 70 && body[i] == '"' && !memcmp(body + i + 1, receipt, 68) &&
               body[i + 69] == '"';
    }
    return false;
}

size_t mqtt_seal(uint8_t *dst, size_t cap, const Volume *v, uint16_t id,
                 bool (*digest)(const uint8_t *, size_t, char *), char receipt[69])
{
    if (!id || !v->count || v->count > 30 || v->events > 10 || cap < 180) return 0;
    Config cfg = {.device = v->device,
                  .batch = "board-diagnostics",
                  .boot = v->boot,
                  .volume = v->volume,
                  .low10 = 20,
                  .high10 = 80};
    char topic[160];
    snprintf(topic, sizeof(topic), "$oc/devices/%s/sys/messages/up", v->device);
    size_t n = 4 + put_string(dst + 4, topic);
    dst[n++] = id >> 8;
    dst[n++] = id;
    const char prefix[] = "{\"sealed\":[\"";
    memcpy(dst + n, prefix, sizeof(prefix) - 1);
    n += sizeof(prefix) - 1;
    size_t start = n, extra = 0;
    for (unsigned i = 0; i < v->count + v->events; ++i) {
        if (i) {
            if (n >= cap) return 0;
            dst[n++] = '\n';
            extra += 2;
        }
        size_t bytes = i < v->count
                           ? sample_json(&cfg, &v->samples[i], (char *)dst + n, cap - n)
                           : event_json(&cfg, &v->alerts[i - v->count], (char *)dst + n, cap - n);
        if (!bytes) return 0;
        for (size_t j = 0; j < bytes; ++j)
            if (dst[n + j] == '"') ++extra;
        n += bytes;
    }
    if (n + extra + 3 > cap || !digest(dst + start, n - start, receipt)) return 0;
    size_t end = n + extra, pos = end;
    while (n > start) {
        uint8_t c = dst[--n];
        if (c == '\n') {
            dst[--pos] = '"';
            dst[--pos] = ',';
            dst[--pos] = '"';
        } else {
            dst[--pos] = c;
            if (c == '"') dst[--pos] = '\\';
        }
    }
    memcpy(dst + end, "\"]}", 3);
    size_t remaining = end + 3 - 4;
    dst[0] = 0x32;
    dst[1] = (remaining & 127) | 128;
    dst[2] = (remaining >> 7) & 127;
    if (remaining >= 16384) {
        dst[2] |= 128;
        dst[3] = remaining >> 14;
        return end + 3;
    }
    memmove(dst + 3, dst + 4, remaining);
    return end + 2;
}
