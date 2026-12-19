#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define WIFI_FRAME_MAX 205

typedef struct {
    uint8_t ssid[33], password[64];
} WifiCredentials;

// 格式：CCW1=<十六进制 SSID>:<十六进制密码>:<最后一个冒号前内容的 CRC32>
bool wifi_decode(const char *line, size_t length, WifiCredentials *out);
