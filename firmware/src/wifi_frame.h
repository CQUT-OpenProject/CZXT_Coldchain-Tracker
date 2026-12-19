#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define WIFI_FRAME_MAX 205

typedef struct {
    uint8_t ssid[33], password[64];
} WifiCredentials;

// CCW1=<hex SSID>:<hex passphrase>:<CRC32 of everything before last colon>
bool wifi_decode(const char *line, size_t length, WifiCredentials *out);
