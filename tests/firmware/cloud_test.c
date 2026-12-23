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

static bool measure(const uint8_t *data, size_t size, char *receipt)
{
    (void)data;
    (void)receipt;
    return size > 0;
}

static void maximum_packet(void)
{
    static uint8_t packet[24000];
    Volume v = {.count = 30, .events = 10, .low10 = 20, .high10 = 80};
    memset(v.device, 'd', 64);
    memset(v.boot, 'a', 16);
    memset(v.volume, 'v', 47);
    memset(v.batch, 'B', 24);
    for (unsigned i = 0; i < 30; i++) {
        v.samples[i] = (Sample){.seq = 9007199254740900ULL + i,
                                .time = {9007199254740991ULL, 2100000000000LL},
                                .reading = TEMP_VALID,
                                .temp10 = 500,
                                .alarm = ALARM_HIGH,
                                .door = DOOR_CLOSED,
                                .storage = STORE_ERROR};
    }
    for (unsigned i = 0; i < 10; i++) {
        v.alerts[i] = (Event){.time = v.samples[3 * i].time,
                              .seq = 9007199254740900ULL + i,
                              .sample_seq = v.samples[3 * i].seq,
                              .kind = RECOVERED,
                              .temp10 = 75};
    }
    char receipt[69];
    size_t size = mqtt_seal(packet, sizeof(packet), &v, 1, measure, receipt);
    assert(size > 16384 && size <= sizeof(packet) && (packet[2] & 128));
    size_t remaining = (packet[1] & 127) + ((packet[2] & 127) << 7) + (packet[3] << 14);
    assert(remaining + 4 == size);
    assert(!mqtt_seal(packet, size - 1, &v, 1, measure, receipt));
    printf("40 records, maximum identifiers: %zu bytes\n", size);
}

static bool capture_lines(const uint8_t *data, size_t size, char *receipt)
{
    FILE *f = fopen("sealed.ndjson", "wb");
    assert(f && fwrite(data, 1, size, f) == size && !fclose(f));
    memset(receipt, 'a', 68);
    receipt[68] = 0;
    return true;
}

static void test_autonomous(void)
{
    const char *body = "CCP1=lab.st1.iotda-device.cn-north-4.myhuaweicloud.com:dev_1:30313233";
    char frame[305];
    size_t n = snprintf(frame, sizeof(frame), "%s:%08x", body,
                        (unsigned)(lfs_crc(UINT32_MAX, body, strlen(body)) ^ UINT32_MAX));
    CloudProfile profile;
    assert(profile_decode(frame, n, &profile));
    assert(profile.length == 4 && !memcmp(profile.secret, "0123", 4));
    assert(!strcmp(profile.device, "dev_1"));
    for (size_t i = 0; i < n; ++i)
        assert(!profile_decode(frame, i, &profile));
    frame[9] ^= 1;
    assert(!profile_decode(frame, n, &profile));

    uint8_t nonce[8] = {12, 34}, packet[48] = {0x24, 2};
    memcpy(packet + 24, nonce, 8);
    assert(!ntp_epoch(packet, nonce));
    uint32_t seconds = 1797585013u + 2208988800u;
    for (unsigned i = 0; i < 4; ++i)
        packet[43 - i] = (uint8_t)(seconds >> (8 * i));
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
    maximum_packet();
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
    Volume v = {.batch = "A",
                .low10 = 20,
                .high10 = 80,
                .device = "dev_1",
                .boot = "boot",
                .volume = "boot-0",
                .count = 30,
                .events = 1};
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
    int wrapped = snprintf((char *)downlink + topic, sizeof(data) - start - 2 - topic,
                           "{\"name\":null,\"id\":\"test\",\"content\":\"%s\"}", receipt);
    assert(wrapped > 0 && mqtt_receipt(downlink, topic + wrapped, v.device, receipt));
    assert(!mqtt_receipt(downlink, topic + wrapped - 1, v.device, receipt));
    wrapped = snprintf((char *)downlink + topic, sizeof(data) - start - 2 - topic,
                       "{\"content\":\"%s\",\"content\":null}", receipt);
    assert(!mqtt_receipt(downlink, topic + wrapped, v.device, receipt));
    const char msg[] =
        "{\"name\":null,\"id\":\"test\","
        "\"content\":\"B1:0123456789abcdef:0:aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa:1797465630000:A:\"}";
    memcpy(downlink + topic, msg, sizeof(msg) - 1);
    size_t length = topic + sizeof(msg) - 1;
    Trip idle = {0};
    Control control;
    assert(mqtt_control(downlink, length, v.device, "0123456789abcdef", &idle, 1797465600000ULL,
                        &control));
    assert(control.next.version == 1 && !strcmp(control.next.batch, "A"));
    assert(!mqtt_control(downlink, length - 1, v.device, "0123456789abcdef", &idle,
                         1797465600000ULL, &control));
    assert(!mqtt_control(downlink, length, v.device, "fedcba9876543210", &idle, 1797465600000ULL,
                         &control));
    assert(!mqtt_control(downlink, length, v.device, "0123456789abcdef", &idle, 1797465630000ULL,
                         &control));
    assert(!mqtt_control(downlink, length, v.device, "0123456789abcdef", &control.next,
                         1797465600000ULL, &control));
    n = mqtt_state(data, sizeof(data), v.device, 1, "0123456789abcdef", &control.next,
                   1797465600000ULL, true);
    start = check(data, n, 0x32);
    payload = start + 4 + data[start + 1];
    f = fopen("state.json", "wb");
    assert(f && fwrite(data + payload, 1, n - payload, f) == n - payload && !fclose(f));
    return 0;
}
