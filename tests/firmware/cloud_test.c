#include "cloud.h"
#include "lfs_util.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static size_t check(const uint8_t *data, size_t size, unsigned type)
{
    assert(data[0] == type);
    size_t start = (data[1] & 128) ? 3 : 2;
    size_t length = (data[1] & 127) + (start == 3 ? 128 * data[2] : 0);
    assert(length + start == size);
    return start;
}

static bool capture_lines(const uint8_t *data,size_t size,char *receipt)
{
    FILE *f=fopen("sealed.ndjson","wb");
    assert(f && fwrite(data,1,size,f)==size && !fclose(f));
    memset(receipt,'a',68);
    receipt[68]=0;
    return true;
}

static void test_autonomous(void)
{
    const char *body = "CCI2=lab.st1.iotda-device.cn-north-4.myhuaweicloud.com:dev_1:30313233";
    char frame[305];
    size_t n = snprintf(frame, sizeof(frame), "%s:%08x", body,
                        (unsigned)(lfs_crc(UINT32_MAX, body, strlen(body)) ^ UINT32_MAX));
    CloudProfile profile;
    assert(profile_decode(frame, n, &profile));
    assert(profile.length == 4 && !memcmp(profile.secret, "0123", 4));
    assert(!strcmp(profile.device, "dev_1"));
    for (size_t i = 0; i < n; ++i) assert(!profile_decode(frame, i, &profile));
    frame[9] ^= 1;
    assert(!profile_decode(frame, n, &profile));

    uint8_t nonce[8] = {12, 34}, packet[48] = {0x24, 2};
    memcpy(packet + 24, nonce, 8);
    assert(!ntp_epoch(packet, nonce));
    uint32_t seconds = 1797585013u + 2208988800u;
    for (unsigned i = 0; i < 4; ++i) packet[43-i] = (uint8_t)(seconds >> (8*i));
    packet[44] = 128;
    assert(ntp_epoch(packet, nonce) == 1797585013500ULL);
    packet[0] = 0xe4;
    assert(!ntp_epoch(packet, nonce));
    packet[0] = 0x24;
    packet[1] = 0;
    assert(!ntp_epoch(packet, nonce));
    packet[1] = 2;
    packet[24] ^= 1;
    assert(!ntp_epoch(packet, nonce));
}

int main(void)
{
    test_autonomous();
    char line[301];
    const char *body = "CCI1=lab.st1.iotda-device.cn-north-4.myhuaweicloud.com:dev_1:"
                       "0123456789abcdef:1797585013000:2026121809:"
                       "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
    size_t size = snprintf(line, sizeof(line), "%s:%08x", body,
                           (unsigned)(lfs_crc(UINT32_MAX, body, strlen(body)) ^ UINT32_MAX));
    CloudLogin login = {0};
    for (size_t n = 0; n < size; n++)
        assert(!cloud_decode(line, n, &login));
    assert(cloud_decode(line, size, &login));
    assert(login.epoch_ms == 1797585013000ULL && !strcmp(login.device, "dev_1"));
    line[7] ^= 1;
    assert(!cloud_decode(line, size, &login));
    uint8_t data[15000] = {0};
    size_t n = mqtt_connect_packet(data, sizeof(data), &login);
    size_t start = check(data, n, 0x10);
    assert(!memcmp(data + start, "\0\4MQTT\4\302\0Z", 10));
    assert(!memcmp(data + start + 12, "dev_1_0_1_2026121809", 20));
    assert(!mqtt_connect_packet(data, 40, &login));
    Config cfg = {.device = login.device,
                  .batch = "board-diagnostics",
                  .boot = login.boot,
                  .volume = login.boot,
                  .low10 = 20,
                  .high10 = 80};
    Sample samples[30] = {0};
    for (size_t i = 0; i < 30; i++) {
        samples[i].time.utc_ms = login.epoch_ms + i * 1000;
        samples[i].seq = i;
    }
    n = mqtt_publish_packet(data, sizeof(data), &cfg, 0x1234, samples, 30, NULL);
    start = check(data, n, 0x32);
    size_t id = start + 2 + data[start + 1];
    assert(data[id] == 0x12 && data[id + 1] == 0x34);
    data[n] = 0;
    assert(strstr((char *)data + id + 2, "\"seq\":29,") && !strcmp((char *)data + n - 2, "]}"));
    assert(!mqtt_publish_packet(data, n - 1, &cfg, 1, samples, 30, NULL));
    assert(!mqtt_publish_packet(data, sizeof(data), &cfg, 1, samples, 31, NULL));
    Event event = {.kind = DISK_FULL, .time.utc_ms = -1};
    n = mqtt_publish_packet(data, sizeof(data), &cfg, 2, NULL, 0, &event);
    check(data, n, 0x32);
    data[n] = 0;
    assert(strstr((char *)data + id + 2, "storage_full"));
    Volume v = {.device = "dev_1", .boot = "boot", .volume = "boot-0", .count = 30, .events = 1};
    memcpy(v.samples, samples, sizeof(samples));
    v.alerts[0] = event;
    char receipt[69];
    n = mqtt_seal(data, sizeof(data), &v, 9, capture_lines, receipt);
    start = check(data, n, 0x32);
    size_t payload = start + 4 + data[start + 1];
    FILE *f = fopen("sealed.json", "wb");
    assert(f && fwrite(data + payload, 1, n - payload, f) == n - payload && !fclose(f));
    assert(!mqtt_seal(data, 200, &v, 9, capture_lines, receipt));
    n = mqtt_subscribe(data, sizeof(data), v.device);
    start = check(data, n, 0x82);
    uint8_t *downlink = data + start + 2;
    size_t topic = 2 + downlink[1];
    memcpy(downlink + topic, receipt, 68);
    assert(mqtt_receipt(downlink, topic + 68, v.device, receipt));
    assert(!mqtt_receipt(downlink, topic + 68, "other", receipt));
    assert(!mqtt_receipt(downlink, topic + 67, v.device, receipt));
    downlink[topic] ^= 1;
    assert(!mqtt_receipt(downlink, topic + 68, v.device, receipt));
    return 0;
}
