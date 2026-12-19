#include "wifi_frame.h"
#include "lfs_util.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static bool parse(char *frame, WifiCredentials *out)
{
    size_t len = strlen(frame);
    uint32_t crc = lfs_crc(UINT32_MAX, frame, len) ^ UINT32_MAX;
    assert(snprintf(frame + len, 10, ":%08x", (unsigned)crc) == 9);
    return wifi_decode(frame, len + 9, out);
}

int main(void)
{
    WifiCredentials out;
    const char known[] = "CCW1=74657374:3132333435363738:17e25a48";
    assert(wifi_decode(known, sizeof(known) - 1, &out));
    assert(!strcmp((char *)out.ssid, "test") && !strcmp((char *)out.password, "12345678"));
    for (size_t n = 0; n < sizeof(known) - 1; ++n) assert(!wifi_decode(known, n, &out));
    char frame[WIFI_FRAME_MAX + 4];
    strcpy(frame, "CCW1=41:3132333435363738");
    assert(parse(frame, &out));
    assert(!strcmp((char *)out.ssid, "A"));
    frame[6] = '2';
    assert(!wifi_decode(frame, strlen(frame), &out));
    assert(!strcmp((char *)out.ssid, "A"));
    const char *bad[] = {"CCW1=:3132333435363738", "CCW1=41:31323334353637",
        "CCW1=0a:3132333435363738", "CCW1=7x:3132333435363738", "CCW1=4:3132333435363738"};
    for (unsigned i = 0; i < sizeof(bad)/sizeof(*bad); ++i) {
        strcpy(frame, bad[i]);
        assert(!parse(frame, &out));
    }
    strcpy(frame, "CCW1=");
    memset(frame + 5, '4', 64);
    frame[69] = ':';
    memset(frame + 70, '5', 126);
    frame[196] = 0;
    assert(parse(frame, &out));
    assert(strlen((char *)out.password) == 63 && strlen((char *)out.ssid) == 32);
    assert(!wifi_decode(frame, WIFI_FRAME_MAX + 1, &out));
    return 0;
}
