#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// CCW1 串口 Wi-Fi 配网帧的最大字节长度（不含结尾换行符）
#define WIFI_FRAME_MAX 205

typedef struct {
    uint8_t ssid[33];
    uint8_t password[64];
} WifiCredentials;

// 校验并解析 Wi-Fi 配网帧：
// 格式：CCW1=<十六进制 SSID>:<十六进制密码>:<最后一个冒号之前内容的 8 位小写 CRC32>
bool wifi_decode(const char *line, size_t length, WifiCredentials *out);
