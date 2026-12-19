#pragma once
#include "tracker.h"

typedef struct {
    char host[96], device[65], boot[17], hour[11], password[65];
    uint64_t epoch_ms;
} CloudLogin;

bool cloud_decode(const char *line, size_t size, CloudLogin *login);
size_t mqtt_connect_packet(uint8_t *dst, size_t cap, const CloudLogin *login);
size_t mqtt_publish_packet(uint8_t *dst, size_t cap, const Config *config, uint16_t id,
                           const Sample *samples, size_t count, const Event *event);
void cloud_init(void);
bool cloud_provision(const char *line, size_t length);
void cloud_online(bool online);
void cloud_sample(const Sample *s);
void cloud_event(const Event *e);

typedef struct {
    char host[96], device[65];
    uint8_t secret[64], length;
} CloudProfile;

bool profile_decode(const char *line, size_t size, CloudProfile *profile);
bool cloud_autostart(const CloudProfile *profile);
uint64_t ntp_epoch(const uint8_t reply[48], const uint8_t nonce[8]);

#include "bench_store.h"
size_t mqtt_subscribe(uint8_t *dst, size_t cap, const char *device);
size_t mqtt_seal(uint8_t *dst, size_t cap, const Volume *v, uint16_t id,
                 bool (*digest)(const uint8_t *, size_t, char *), char receipt[69]);
bool mqtt_receipt(const uint8_t *body, size_t n, const char *device, const char receipt[69]);
Storage cloud_storage(void);
void cloud_tick(const Tick *tick);
