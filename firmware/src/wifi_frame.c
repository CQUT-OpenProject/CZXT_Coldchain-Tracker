#include "wifi_frame.h"
#include "lfs_util.h"
#include <string.h>

static int nibble(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

static bool decode(const char *src, size_t len, uint8_t *dst)
{
    for (size_t i = 0; i < len; i += 2) {
        int hi = nibble(src[i]), lo = nibble(src[i + 1]);
        if (hi < 0 || lo < 0) return false;
        uint8_t value = (uint8_t)(16 * hi + lo);
        if (value < 32 || value == 127) return false;
        if (dst) dst[i / 2] = value;
    }
    return true;
}

bool wifi_decode(const char *line, size_t length, WifiCredentials *out)
{
    if (length < 33 || length > WIFI_FRAME_MAX || memcmp(line, "CCW1=", 5)) return false;
    size_t end = length - 9;
    if (line[end] != ':') return false;
    uint32_t expected = 0;
    for (size_t i = end + 1; i < length; ++i) {
        int digit = nibble(line[i]);
        if (digit < 0) return false;
        expected = (expected << 4) | (uint32_t)digit;
    }
    if ((lfs_crc(UINT32_MAX, line, end) ^ UINT32_MAX) != expected) return false;
    const char *separator = memchr(line + 5, ':', end - 5);
    if (!separator) return false;
    size_t ssid = separator - (line + 5);
    size_t password = end - 6 - ssid;
    if (ssid < 2 || ssid > 64 || password < 16 || password > 126 ||
        (ssid & 1) || (password & 1)) return false;
    if (!decode(line + 5, ssid, NULL) || !decode(separator + 1, password, NULL)) return false;
    memset(out, 0, sizeof(*out));
    decode(line + 5, ssid, out->ssid);
    decode(separator + 1, password, out->password);
    return true;
}
