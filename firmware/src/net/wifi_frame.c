/*
 * 串口 Wi-Fi 配网帧（CCW1）解析与 CRC32 校验模块。
 *
 * 帧格式：CCW1=<hex_ssid>:<hex_password>:<crc32_hex8>
 * - SSID 原始长度 1..32 字节（十六进制 2..64 字符）
 * - WPA2/WPA3 密码原始长度 8..63 字节（十六进制 16..126 字符）
 * - 仅接受可打印 ASCII 字符（0x20..0x7E）
 */

#include "wifi_frame.h"
#include "lfs_util.h"
#include <string.h>

// 将单个小写十六进制字符转为 0..15；非法字符返回 -1。
static int hex_nibble(char ch)
{
    if (ch >= '0' && ch <= '9') {
        return ch - '0';
    }
    if (ch >= 'a' && ch <= 'f') {
        return ch - 'a' + 10;
    }
    return -1;
}

// 将十六进制字符串解码为可打印 ASCII 字节序列。
static bool decode_printable_hex(const char *src, size_t hex_len, uint8_t *dst)
{
    for (size_t i = 0; i < hex_len; i += 2) {
        int hi = hex_nibble(src[i]);
        int lo = hex_nibble(src[i + 1]);
        if (hi < 0 || lo < 0) {
            return false;
        }
        uint8_t value = (uint8_t)((hi << 4) | lo);
        // 拒绝控制字符和 DEL，防止注入异常 Wi-Fi 凭据
        if (value < 32 || value == 127) {
            return false;
        }
        dst[i / 2] = value;
    }
    return true;
}

bool wifi_decode(const char *line, size_t length, WifiCredentials *out)
{
    // 1. 长度与帧头检查（最短：5B 前缀 + 2B SSID + 1B ':' + 16B 密码 + 1B ':' + 8B CRC = 33B）
    if (length < 33 || length > WIFI_FRAME_MAX || memcmp(line, "CCW1=", 5) != 0) {
        return false;
    }

    // 2. 解析并核对尾部 8 位小写十六进制 CRC32
    size_t crc_colon = length - 9;
    if (line[crc_colon] != ':') {
        return false;
    }
    uint32_t expected_crc = 0;
    for (size_t i = crc_colon + 1; i < length; ++i) {
        int digit = hex_nibble(line[i]);
        if (digit < 0) {
            return false;
        }
        expected_crc = (expected_crc << 4) | (uint32_t)digit;
    }
    uint32_t actual_crc = lfs_crc(UINT32_MAX, line, crc_colon) ^ UINT32_MAX;
    if (actual_crc != expected_crc) {
        return false;
    }

    // 3. 切分 SSID 与密码两段十六进制字符串并校验合法长度
    const char *separator = memchr(line + 5, ':', crc_colon - 5);
    if (!separator) {
        return false;
    }
    size_t ssid_hex_len = (size_t)(separator - (line + 5));
    size_t pass_hex_len = crc_colon - 6 - ssid_hex_len;
    if (ssid_hex_len < 2 || ssid_hex_len > 64 || (ssid_hex_len & 1u) != 0) {
        return false;
    }
    if (pass_hex_len < 16 || pass_hex_len > 126 || (pass_hex_len & 1u) != 0) {
        return false;
    }

    // 4. 解码写入临时结构体，全部通过后再原子赋值给输出参数
    WifiCredentials parsed = {0};
    if (!decode_printable_hex(line + 5, ssid_hex_len, parsed.ssid) ||
        !decode_printable_hex(separator + 1, pass_hex_len, parsed.password)) {
        return false;
    }
    *out = parsed;
    return true;
}
