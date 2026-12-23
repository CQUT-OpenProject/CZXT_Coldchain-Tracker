#pragma once

#include "tracker.h"
#include "bench_store.h"

/*
 * 临时串口配网（CCI1）得到的单次云端连接参数：
 * 仅驻留内存，设备重启或跨小时密码过期后需重新配网。
 */
typedef struct {
    char host[96];
    char device[65];
    char boot[17];
    char hour[11];
    char password[65];
    uint64_t epoch_ms;
} CloudLogin;

bool cloud_decode(const char *line, size_t size, CloudLogin *login);
size_t mqtt_connect_packet(uint8_t *dst, size_t cap, const CloudLogin *login);
size_t mqtt_publish_packet(uint8_t *dst, size_t cap, const Config *config, uint16_t id,
                           const Sample *samples, size_t count, const Event *event);

// 云端任务初始化、凭据注入、联网状态通知及采样/事件入队接口
void cloud_init(void);
bool cloud_provision(const char *line, size_t length);
void cloud_online(bool online);
void cloud_sample(const Sample *s);
void cloud_event(const Event *e);

/*
 * 持久化配网（CCI2）得到的长期设备凭据：
 * 经 NV 保存后，设备上电可自动完成 NTP 校时与按小时 HMAC-SHA256 派生密码。
 */
typedef struct {
    char host[96];
    char device[65];
    uint8_t secret[64];
    uint8_t length;
} CloudProfile;

bool profile_decode(const char *line, size_t size, CloudProfile *profile);
bool cloud_autostart(const CloudProfile *profile);
uint64_t ntp_epoch(const uint8_t reply[48], const uint8_t nonce[8]);

/*
 * 持久化整卷上报、云端回执核验与在线批次控制报文接口。
 */
size_t mqtt_subscribe(uint8_t *dst, size_t cap, const char *device);
size_t mqtt_seal(uint8_t *dst, size_t cap, const Volume *v, uint16_t id,
                 bool (*digest)(const uint8_t *, size_t, char *), char receipt[69]);
bool mqtt_receipt(const uint8_t *body, size_t n, const char *device, const char receipt[69]);
Storage cloud_storage(void);
void cloud_tick(const Tick *tick);

/*
 * 云端下行批次控制指令（B1 协议）解码结果。
 */
typedef struct {
    Trip next;
    char session[17];
    uint64_t expires;
} Control;

bool mqtt_control(const uint8_t *body, size_t n, const char *device, const char *session,
                  const Trip *current, uint64_t now, Control *out);
size_t mqtt_state(uint8_t *dst, size_t cap, const char *device, uint16_t id, const char *session,
                  const Trip *current, uint64_t now, bool writable);
