/*
 * 云端接入协议编解码模块：
 * 1. 串口配网帧解析：CCI1（临时派生密码）与 CCI2（持久化长期凭据）
 * 2. NTP 授时响应校验与 UTC 毫秒换算
 * 3. MQTT 3.1.1 上行报文构造：CONNECT、PUBLISH（批量采样/即时事件/整卷 sealed/状态 state）、SUBSCRIBE
 * 4. MQTT 下行消息解析：整卷入库回执（CC1-<SHA-256>）与在线批次控制指令（B1）
 *
 * 所有编解码函数均运行在调用方提供的定长静态缓冲区上，不进行任何动态内存分配，
 * 并在每个写入步骤严格执行容量边界检查，空间不足时统一返回 0。
 */

#include <inttypes.h>
#include "cloud.h"
#include "lfs_util.h"
#include <string.h>
#include <stdio.h>

// MQTT 3.1.1 固定报头首字节常量
#define MQTT_HDR_CONNECT      0x10u
#define MQTT_HDR_PUBLISH_QOS1 0x32u
#define MQTT_HDR_SUBSCRIBE    0x82u

// 华为云北京四 IoTDA 接入域名后缀与字符白名单
#define IOTDA_HOST_SUFFIX ".iotda-device.cn-north-4.myhuaweicloud.com"
#define ALLOWED_DIGITS    "0123456789"
#define ALLOWED_HEX       "0123456789abcdef"
#define ALLOWED_HOST      "abcdefghijklmnopqrstuvwxyz0123456789.-"
#define ALLOWED_ID        "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-"

// NTP 与有效时间范围常量
#define NTP_UNIX_EPOCH_DELTA_SEC 2208988800u       // 1900-01-01 到 1970-01-01 的秒数差
#define MIN_VALID_UNIX_SEC       1704067200u       // 2024-01-01 00:00:00 UTC
#define MAX_VALID_UNIX_SEC       2147483648u       // 2038-01-19 03:14:08 UTC
#define MIN_VALID_UNIX_MS        1704067200000ULL
#define MAX_VALID_UNIX_MS        2147483648000ULL
#define CONTROL_MAX_TTL_MS       45000ULL          // 下行控制指令允许的最大剩余有效期

/* ========================== 通用文本解析与校验辅助 ========================== */

// 从 *cursor 读取到下一个 ':' 为止的字段，校验非空、长度上限和允许字符集，并推进游标。
static bool read_colon_field(const char **cursor, const char *end, char *out,
                             size_t cap, const char *allowed)
{
    const char *sep = memchr(*cursor, ':', (size_t)(end - *cursor));
    if (!sep || sep == *cursor) {
        return false;
    }
    size_t len = (size_t)(sep - *cursor);
    if (len >= cap) {
        return false;
    }
    for (const char *ch = *cursor; ch < sep; ++ch) {
        if (*ch == '\0' || !strchr(allowed, *ch)) {
            return false;
        }
    }
    memcpy(out, *cursor, len);
    out[len] = '\0';
    *cursor = sep + 1;
    return true;
}

// 校验帧尾 8 位小写十六进制 CRC32（覆盖最后一个冒号之前的全部内容）。
static bool verify_frame_crc(const char *line, size_t size)
{
    char expected_crc[9];
    uint32_t crc = lfs_crc(UINT32_MAX, line, size - 9) ^ UINT32_MAX;
    snprintf(expected_crc, sizeof(expected_crc), "%08x", (unsigned)crc);
    return memcmp(expected_crc, line + size - 8, 8) == 0;
}

// 校验主机名必须以指定 IoTDA 域名后缀结尾，且前面至少包含 1 个子域名字符。
static bool has_valid_iotda_host(const char *host)
{
    size_t host_len = strlen(host);
    size_t suffix_len = sizeof(IOTDA_HOST_SUFFIX) - 1;
    if (host_len <= suffix_len) {
        return false;
    }
    return strcmp(host + host_len - suffix_len, IOTDA_HOST_SUFFIX) == 0;
}

// 将固定 13 位十进制字符串转换为无符号 64 位毫秒时间戳。
static uint64_t parse_13digit_ms(const char digits[14])
{
    uint64_t result = 0;
    for (size_t i = 0; i < 13; ++i) {
        result = result * 10 + (uint64_t)(digits[i] - '0');
    }
    return result;
}

/* ========================== 串口云凭据帧解析 ========================== */

// 解析 CCI1 临时配网帧：CCI1=<host>:<device>:<boot16>:<epoch13>:<hour10>:<pass64>:<crc8>
bool cloud_decode(const char *line, size_t size, CloudLogin *login)
{
    if (size < 16 || size > 300 || memcmp(line, "CCI1=", 5) != 0) {
        return false;
    }
    if (!verify_frame_crc(line, size)) {
        return false;
    }

    const char *p = line + 5;
    const char *end = line + size - 8;
    char epoch_str[14];
    CloudLogin parsed = {0};

    if (!read_colon_field(&p, end, parsed.host, sizeof(parsed.host), ALLOWED_HOST)) {
        return false;
    }
    if (!read_colon_field(&p, end, parsed.device, sizeof(parsed.device), ALLOWED_ID)) {
        return false;
    }
    if (!read_colon_field(&p, end, parsed.boot, sizeof(parsed.boot), ALLOWED_HEX) ||
        strlen(parsed.boot) != 16) {
        return false;
    }
    if (!read_colon_field(&p, end, epoch_str, sizeof(epoch_str), ALLOWED_DIGITS) ||
        strlen(epoch_str) != 13) {
        return false;
    }
    if (!read_colon_field(&p, end, parsed.hour, sizeof(parsed.hour), ALLOWED_DIGITS) ||
        strlen(parsed.hour) != 10) {
        return false;
    }
    if (!read_colon_field(&p, end, parsed.password, sizeof(parsed.password), ALLOWED_HEX) ||
        strlen(parsed.password) != 64) {
        return false;
    }
    if (p != end || !has_valid_iotda_host(parsed.host)) {
        return false;
    }

    parsed.epoch_ms = parse_13digit_ms(epoch_str);
    if (parsed.epoch_ms < MIN_VALID_UNIX_MS || parsed.epoch_ms >= MAX_VALID_UNIX_MS) {
        return false;
    }

    *login = parsed;
    return true;
}

// 解析 CCI2 持久化凭据帧：CCI2=<host>:<device>:<hex_secret>:<crc8>
bool profile_decode(const char *line, size_t size, CloudProfile *out)
{
    if (size < 16 || size > 304 || memcmp(line, "CCI2=", 5) != 0) {
        return false;
    }
    if (!verify_frame_crc(line, size)) {
        return false;
    }

    const char *p = line + 5;
    const char *end = line + size - 8;
    char key_hex[129];
    CloudProfile parsed = {0};

    if (!read_colon_field(&p, end, parsed.host, sizeof(parsed.host), ALLOWED_HOST)) {
        return false;
    }
    if (!read_colon_field(&p, end, parsed.device, sizeof(parsed.device), ALLOWED_ID)) {
        return false;
    }
    if (!read_colon_field(&p, end, key_hex, sizeof(key_hex), ALLOWED_HEX)) {
        return false;
    }

    size_t key_len = strlen(key_hex);
    if (p != end || !has_valid_iotda_host(parsed.host) || (key_len % 2) != 0) {
        return false;
    }

    // 将小写十六进制密钥解码为原始字节数组
    parsed.length = (uint8_t)(key_len / 2);
    for (unsigned i = 0; i < parsed.length; ++i) {
        unsigned hi = (unsigned)(strchr(ALLOWED_HEX, key_hex[2 * i]) - ALLOWED_HEX);
        unsigned lo = (unsigned)(strchr(ALLOWED_HEX, key_hex[2 * i + 1]) - ALLOWED_HEX);
        parsed.secret[i] = (uint8_t)((hi << 4) | lo);
    }

    *out = parsed;
    return true;
}

/* ========================== NTP 响应校验与时间换算 ========================== */

uint64_t ntp_epoch(const uint8_t reply[48], const uint8_t nonce[8])
{
    uint8_t mode = reply[0] & 0x07u;
    uint8_t leap = reply[0] >> 6;
    uint8_t stratum = reply[1];

    // 必须为服务器模式(4)、未失步(leap!=3)、合法层级(1..15)，且回显的请求随机数匹配
    if (mode != 4 || leap == 3 || stratum == 0 || stratum > 15 ||
        memcmp(reply + 24, nonce, 8) != 0) {
        return 0;
    }

    // 读取大端格式的 Transmit Timestamp（偏移 40: 整秒，偏移 44: 小数秒）
    uint32_t seconds = 0;
    uint32_t fraction = 0;
    for (unsigned i = 0; i < 4; ++i) {
        seconds = (seconds << 8) | reply[40 + i];
        fraction = (fraction << 8) | reply[44 + i];
    }

    // 发送时间戳全 0 表示服务器未同步，不能按 2036 年回绕处理
    if (seconds == 0 && fraction == 0) {
        return 0;
    }

    // 换算为 Unix 纪元秒并校验落在合理的 2024~2038 年区间内
    seconds -= NTP_UNIX_EPOCH_DELTA_SEC;
    if (seconds < MIN_VALID_UNIX_SEC || seconds >= MAX_VALID_UNIX_SEC) {
        return 0;
    }

    return (uint64_t)seconds * 1000ULL + (((uint64_t)fraction * 1000ULL) >> 32);
}

/* ========================== MQTT 3.1.1 报文编码工具 ========================== */

// 回填固定报头（报文类型 + 1 或 2 字节剩余长度）；调用前载荷已从 dst + 3 处开始写入。
static size_t finalize_mqtt_packet(uint8_t *dst, size_t total_with_reserve, uint8_t packet_type)
{
    size_t remaining = total_with_reserve - 3;
    if (remaining > 16383) {
        return 0;
    }
    dst[0] = packet_type;
    if (remaining < 128) {
        // 剩余长度仅需 1 字节，将载荷整体前移 1 字节紧贴报头
        dst[1] = (uint8_t)remaining;
        memmove(dst + 2, dst + 3, remaining);
        return total_with_reserve - 1;
    }
    // 剩余长度需要 2 字节（低 7 位带延续标志 0x80，高 7 位存商）
    dst[1] = (uint8_t)((remaining % 128) | 0x80u);
    dst[2] = (uint8_t)(remaining / 128);
    return total_with_reserve;
}

// 按 MQTT 规范写入大端 2 字节长度前缀 + UTF-8 字符串内容。
static size_t write_mqtt_string(uint8_t *dst, const char *s)
{
    size_t len = strlen(s);
    dst[0] = (uint8_t)(len >> 8);
    dst[1] = (uint8_t)(len & 0xffu);
    memcpy(dst + 2, s, len);
    return len + 2;
}

size_t mqtt_connect_packet(uint8_t *dst, size_t cap, const CloudLogin *c)
{
    // 华为云 IoTDA 约定 ClientId 格式：<deviceId>_0_1_<YYYYMMDDHH>
    char client_id[96];
    int cid_len = snprintf(client_id, sizeof(client_id), "%s_0_1_%s", c->device, c->hour);
    if (cid_len <= 0 || (size_t)cid_len >= sizeof(client_id)) {
        return 0;
    }

    // 预估总长：3(固定头预留) + 10(可变头) + 6(三个字符串长度前缀) + 三段字符串
    size_t needed = 19 + (size_t)cid_len + strlen(c->device) + strlen(c->password);
    if (cap < needed) {
        return 0;
    }

    // 可变头：协议名 "MQTT" + 级别 4 (3.1.1) + 标志 0xC2 (User+Pass+CleanSession) + 保活 90s
    const uint8_t variable_header[] = {0, 4, 'M', 'Q', 'T', 'T', 4, 0xc2, 0, 90};
    memcpy(dst + 3, variable_header, sizeof(variable_header));

    size_t pos = 3 + sizeof(variable_header);
    pos += write_mqtt_string(dst + pos, client_id);
    pos += write_mqtt_string(dst + pos, c->device);
    pos += write_mqtt_string(dst + pos, c->password);
    return finalize_mqtt_packet(dst, pos, MQTT_HDR_CONNECT);
}

size_t mqtt_publish_packet(uint8_t *dst, size_t cap, const Config *cfg, uint16_t id,
                           const Sample *samples, size_t count, const Event *event)
{
    char topic[160];
    const char prefix[] = "{\"records\":[";
    int topic_len = snprintf(topic, sizeof(topic), "$oc/devices/%s/sys/messages/up", cfg->device);

    // 报文 ID 必须非 0；事件模式与批量采样模式二选一互斥
    bool valid_mode = event ? (count == 0) : (count > 0 && count <= 30 && samples != NULL);
    if (id == 0 || topic_len <= 0 || (size_t)topic_len >= sizeof(topic) || !valid_mode) {
        return 0;
    }
    if (cap < 10 + (size_t)topic_len + sizeof(prefix)) {
        return 0;
    }

    size_t pos = 3 + write_mqtt_string(dst + 3, topic);
    dst[pos++] = (uint8_t)(id >> 8);
    dst[pos++] = (uint8_t)(id & 0xffu);
    memcpy(dst + pos, prefix, sizeof(prefix) - 1);
    pos += sizeof(prefix) - 1;

    size_t item_count = event ? 1 : count;
    for (size_t i = 0; i < item_count; ++i) {
        if (i > 0) {
            dst[pos++] = ',';
        }
        size_t written = event ? event_json(cfg, event, (char *)dst + pos, cap - pos)
                               : sample_json(cfg, &samples[i], (char *)dst + pos, cap - pos);
        // 至少预留 2 字节用于结尾的 "]}"
        if (written == 0 || written + 2 > cap - pos) {
            return 0;
        }
        pos += written;
    }

    dst[pos++] = ']';
    dst[pos++] = '}';
    return finalize_mqtt_packet(dst, pos, MQTT_HDR_PUBLISH_QOS1);
}

size_t mqtt_subscribe(uint8_t *dst, size_t cap, const char *device)
{
    char topic[160];
    int topic_len = snprintf(topic, sizeof(topic), "$oc/devices/%s/sys/messages/down", device);
    if (topic_len < 1 || (size_t)topic_len >= sizeof(topic) || cap < (size_t)topic_len + 8) {
        return 0;
    }

    // 订阅报文固定使用 Packet ID = 1，下行主题采用 QoS 0（回执丢失时上行幂等重发）
    dst[3] = 0;
    dst[4] = 1;
    size_t pos = 5 + write_mqtt_string(dst + 5, topic);
    dst[pos++] = 0;
    return finalize_mqtt_packet(dst, pos, MQTT_HDR_SUBSCRIBE);
}

/* ========================== MQTT 下行消息解析（回执与批次控制） ========================== */

static void skip_json_whitespace(const char **cursor, const char *end)
{
    while (*cursor < end && **cursor != '\0' && strchr(" \t\r\n", **cursor) != NULL) {
        ++(*cursor);
    }
}

// 读取不含控制字符和转义符的扁平 JSON 字符串字面量。
static bool read_json_string(const char **cursor, const char *end,
                             const char **start_out, size_t *len_out)
{
    skip_json_whitespace(cursor, end);
    if (*cursor == end || **cursor != '"') {
        return false;
    }
    ++(*cursor);
    *start_out = *cursor;

    while (*cursor < end && **cursor != '"') {
        if ((unsigned char)**cursor < 32 || **cursor == '\\') {
            return false;
        }
        ++(*cursor);
    }
    if (*cursor == end) {
        return false;
    }

    *len_out = (size_t)(*cursor - *start_out);
    ++(*cursor);
    skip_json_whitespace(cursor, end);
    return true;
}

/*
 * 从 MQTT QoS 0 下行 PUBLISH 报文体中提取实际业务文本：
 * - 先核对主题是否严格匹配本设备的 $oc/devices/<device>/sys/messages/down；
 * - 若载荷为纯文本（非 '{' 开头），直接返回；
 * - 若载荷为华为云 IoTDA 扁平 JSON 信封（如 {"name":null,"id":"...","content":"..."}），
 *   仅提取唯一的 "content" 字符串，拒绝嵌套对象、转义或重复的 "content" 键。
 */
static const char *extract_downlink_content(const uint8_t *body, size_t *size, const char *device)
{
    char expected_topic[160];
    int topic_len = snprintf(expected_topic, sizeof(expected_topic),
                             "$oc/devices/%s/sys/messages/down", device);
    if (topic_len < 1 || (size_t)topic_len >= sizeof(expected_topic)) {
        return NULL;
    }
    if (*size <= (size_t)topic_len + 2 || body[0] != 0 || body[1] != (uint8_t)topic_len ||
        memcmp(body + 2, expected_topic, (size_t)topic_len) != 0) {
        return NULL;
    }

    const char *p = (const char *)body + topic_len + 2;
    *size -= (size_t)topic_len + 2;
    const char *end = p + *size;

    skip_json_whitespace(&p, end);
    if (p == end) {
        return NULL;
    }
    if (*p != '{') {
        *size = (size_t)(end - p);
        return p;
    }

    // 解析扁平 JSON 信封，寻找唯一的 "content" 字符串字段
    ++p;
    const char *content_value = NULL;
    while (p < end) {
        const char *key = NULL;
        const char *val = NULL;
        size_t key_len = 0;
        size_t val_len = 0;

        if (!read_json_string(&p, end, &key, &key_len) || p == end || *p != ':') {
            return NULL;
        }
        ++p;
        skip_json_whitespace(&p, end);

        // IoTDA 未指定消息名时下发 "name":null，需要显式放行
        bool is_null_name = (key_len == 4 && memcmp(key, "name", 4) == 0 &&
                             end - p >= 4 && memcmp(p, "null", 4) == 0);
        if (is_null_name) {
            p += 4;
            skip_json_whitespace(&p, end);
        } else {
            if (!read_json_string(&p, end, &val, &val_len)) {
                return NULL;
            }
            if (key_len == 7 && memcmp(key, "content", 7) == 0) {
                // 拒绝重复的 content 字段，防止解析歧义
                if (content_value != NULL) {
                    return NULL;
                }
                content_value = val;
                *size = val_len;
            }
        }

        if (p == end) {
            return NULL;
        }
        if (*p == '}') {
            ++p;
            skip_json_whitespace(&p, end);
            return p == end ? content_value : NULL;
        }
        if (*p != ',') {
            return NULL;
        }
        ++p;
    }
    return NULL;
}

// 校验下行消息是否与当前待确认卷的 68 字节回执（"CC1-" + 64 位 SHA-256 十六进制）完全一致。
bool mqtt_receipt(const uint8_t *body, size_t n, const char *device, const char receipt[69])
{
    const char *text = extract_downlink_content(body, &n, device);
    return text != NULL && n == 68 && receipt[0] != '\0' && memcmp(text, receipt, n) == 0;
}

// 解析并校验云端下行批次控制消息：
// 格式 B1:<session16>:<expectedVersion>:<operationId32>:<expiresMs13>:<targetBatch>:
bool mqtt_control(const uint8_t *body, size_t n, const char *device, const char *session,
                  const Trip *current, uint64_t now, Control *out)
{
    const char *text = extract_downlink_content(body, &n, device);
    if (!text || n < 3 || memcmp(text, "B1:", 3) != 0 || current->version == UINT32_MAX) {
        return false;
    }

    const char *p = text + 3;
    const char *end = text + n;
    Control parsed = {0};
    char version_str[11];
    char expected_version[11];
    char deadline_str[14];
    snprintf(expected_version, sizeof(expected_version), "%" PRIu32, current->version);

    // 1. 核对会话标识（必须是当前在线 MQTT 会话，防止重放旧连接指令）
    if (!read_colon_field(&p, end, parsed.session, sizeof(parsed.session), ALLOWED_HEX) ||
        strlen(parsed.session) != 16 || strcmp(parsed.session, session) != 0) {
        return false;
    }

    // 2. 核对期望版本号（CAS 乐观锁，防止乱序或过时指令）
    if (!read_colon_field(&p, end, version_str, sizeof(version_str), ALLOWED_DIGITS) ||
        strcmp(version_str, expected_version) != 0) {
        return false;
    }

    // 3. 读取 32 位操作 ID 与 13 位截止时间戳
    if (!read_colon_field(&p, end, parsed.next.operation, sizeof(parsed.next.operation),
                          ALLOWED_HEX) ||
        strlen(parsed.next.operation) != 32) {
        return false;
    }
    if (!read_colon_field(&p, end, deadline_str, sizeof(deadline_str), ALLOWED_DIGITS) ||
        strlen(deadline_str) != 13 || p == end) {
        return false;
    }

    // 4. 读取目标批次名：空字段（紧跟 ':'）表示结束运输；非空表示开始或切换新批次
    if (*p == ':') {
        ++p;
    } else if (!read_colon_field(&p, end, parsed.next.batch, sizeof(parsed.next.batch),
                                 ALLOWED_ID)) {
        return false;
    }

    // 5. 拒绝尾部多余字节、与当前批次相同、或保留的诊断批次名
    if (p != end ||
        strcmp(parsed.next.batch, current->batch) == 0 ||
        strcmp(parsed.next.batch, "board-diagnostics") == 0 ||
        strcmp(parsed.next.batch, "host-diagnostics") == 0) {
        return false;
    }

    // 6. 校验指令未过期且剩余有效期不超过 45 秒上限
    parsed.expires = parse_13digit_ms(deadline_str);
    if (parsed.expires <= now || parsed.expires - now > CONTROL_MAX_TTL_MS) {
        return false;
    }

    parsed.next.version = current->version + 1;
    *out = parsed;
    return true;
}

size_t mqtt_state(uint8_t *dst, size_t cap, const char *device, uint16_t id, const char *session,
                  const Trip *t, uint64_t now, bool writable)
{
    char topic[160];
    char batch_json[28] = "null";
    char op_json[36] = "null";

    int topic_len = snprintf(topic, sizeof(topic), "$oc/devices/%s/sys/messages/up", device);
    if (id == 0 || topic_len < 1 || (size_t)topic_len >= sizeof(topic) ||
        cap <= (size_t)topic_len + 7) {
        return 0;
    }

    if (t->batch[0] != '\0') {
        snprintf(batch_json, sizeof(batch_json), "\"%s\"", t->batch);
    }
    if (t->version != 0) {
        snprintf(op_json, sizeof(op_json), "\"%s\"", t->operation);
    }

    size_t pos = 3 + write_mqtt_string(dst + 3, topic);
    dst[pos++] = (uint8_t)(id >> 8);
    dst[pos++] = (uint8_t)(id & 0xffu);

    int body_len = snprintf((char *)dst + pos, cap - pos,
                            "{\"state\":{\"session\":\"%s\",\"batchId\":%s,"
                            "\"version\":%" PRIu32 ",\"atMs\":%" PRIu64
                            ",\"effectiveAtMs\":%" PRIu64 ",\"operationId\":%s,\"writable\":%s}}",
                            session, batch_json, t->version, now, t->effective,
                            op_json, writable ? "true" : "false");
    if (body_len <= 0 || (size_t)body_len >= cap - pos) {
        return 0;
    }
    return finalize_mqtt_packet(dst, pos + (size_t)body_len, MQTT_HDR_PUBLISH_QOS1);
}

/* ========================== 整卷封包与原地 JSON 字符串转义 ========================== */

/*
 * 将 dst[start .. raw_end) 中的原始 NDJSON（记录间以 '\n' 分隔）原地扩展为 JSON 字符串数组元素。
 *
 * 为什么要从后往前原地扩展？
 * - 满载 40 条记录的封包接近 24 KiB；若另开一块临时缓冲区做转义会白白多占 24 KiB RAM。
 * - 先在 dst[start .. raw_end) 写出原始 NDJSON 并直接计算 SHA-256（得到整卷回执），
 *   此时已精确统计出转义后需要增加的字节数 extra_bytes：
 *     - 每个 '"'  需要变成 '\"'（+1 字节）
 *     - 每个 '\n' 需要变成 '","'（+2 字节）
 * - 由于写指针 write_pos 始终大于等于读指针 read_pos，从尾部向前搬运绝不会覆盖未读字节：
 *
 *   扩展前：[ ... | {"seq":0}\n{"seq":1} | <--- extra_bytes 空白 ---> ]
 *                  ^start               ^raw_end                      ^final_end
 *   扩展后：[ ... | {\"seq\":0}","{\"seq\":1}                         ]
 *                  ^start                                             ^final_end
 */
static void expand_ndjson_to_json_strings_inplace(uint8_t *dst, size_t start,
                                                  size_t raw_end, size_t extra_bytes)
{
    size_t read_pos = raw_end;
    size_t write_pos = raw_end + extra_bytes;

    while (read_pos > start) {
        uint8_t ch = dst[--read_pos];
        if (ch == '\n') {
            dst[--write_pos] = '"';
            dst[--write_pos] = ',';
            dst[--write_pos] = '"';
        } else {
            dst[--write_pos] = ch;
            if (ch == '"') {
                dst[--write_pos] = '\\';
            }
        }
    }
}

size_t mqtt_seal(uint8_t *dst, size_t cap, const Volume *v, uint16_t id,
                 bool (*digest)(const uint8_t *, size_t, char *), char receipt[69])
{
    if (id == 0 || v->count == 0 || v->count > 30 || v->events > 10 || cap < 180) {
        return 0;
    }

    Config cfg = {
        .device = v->device,
        .batch = v->batch,
        .boot = v->boot,
        .volume = v->volume,
        .low10 = v->low10,
        .high10 = v->high10
    };

    // 整卷报文长度可能超过 16383 字节（需要 3 字节 MQTT 剩余长度），因此预留 4 字节固定报头
    char topic[160];
    snprintf(topic, sizeof(topic), "$oc/devices/%s/sys/messages/up", v->device);
    size_t pos = 4 + write_mqtt_string(dst + 4, topic);
    dst[pos++] = (uint8_t)(id >> 8);
    dst[pos++] = (uint8_t)(id & 0xffu);

    const char prefix[] = "{\"sealed\":[\"";
    memcpy(dst + pos, prefix, sizeof(prefix) - 1);
    pos += sizeof(prefix) - 1;

    // 阶段 1：依次序列化所有采样与事件为原始 NDJSON，并累计转义后需增加的字节数
    size_t ndjson_start = pos;
    size_t extra_bytes = 0;
    unsigned total_records = v->count + v->events;

    for (unsigned i = 0; i < total_records; ++i) {
        if (i > 0) {
            if (pos >= cap) {
                return 0;
            }
            dst[pos++] = '\n';
            extra_bytes += 2; // '\n' 将扩展为 3 字节的 "\",\""（净增 2 字节）
        }

        size_t written = (i < v->count)
                             ? sample_json(&cfg, &v->samples[i], (char *)dst + pos, cap - pos)
                             : event_json(&cfg, &v->alerts[i - v->count], (char *)dst + pos,
                                          cap - pos);
        if (written == 0) {
            return 0;
        }
        for (size_t j = 0; j < written; ++j) {
            if (dst[pos + j] == '"') {
                ++extra_bytes; // '"' 将扩展为 2 字节的 "\\\""（净增 1 字节）
            }
        }
        pos += written;
    }

    // 阶段 2：校验扩展后总长不越界，并对原始 NDJSON 计算 SHA-256 整卷回执
    if (pos + extra_bytes + 3 > cap) {
        return 0;
    }
    if (!digest(dst + ndjson_start, pos - ndjson_start, receipt)) {
        return 0;
    }

    // 阶段 3：从后往前原地转义并补齐数组结尾 "\"]}"，最后填写 2 或 3 字节 MQTT 剩余长度
    size_t expanded_end = pos + extra_bytes;
    expand_ndjson_to_json_strings_inplace(dst, ndjson_start, pos, extra_bytes);
    memcpy(dst + expanded_end, "\"]}", 3);

    size_t remaining = expanded_end + 3 - 4;
    dst[0] = MQTT_HDR_PUBLISH_QOS1;
    dst[1] = (uint8_t)((remaining & 0x7fu) | 0x80u);
    dst[2] = (uint8_t)((remaining >> 7) & 0x7fu);
    if (remaining >= 16384) {
        dst[2] |= 0x80u;
        dst[3] = (uint8_t)(remaining >> 14);
        return expanded_end + 3;
    }

    // 剩余长度小于 16384 时仅占 2 字节，载荷前移 1 字节
    memmove(dst + 3, dst + 4, remaining);
    return expanded_end + 2;
}
