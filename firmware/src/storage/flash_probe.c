/*
 * Flash 分区布局与用户保留区只读核验模块。
 *
 * 在任何文件系统挂载或初始化之前运行，确保：
 * 1. 板载 5 个关键分区的偏移和长度与固定版本 SDK 的 param_sector.json 完全一致；
 * 2. 严格保护应用区（0x20）、FOTA 升级区（0x21）、崩溃记录（0x11）和 NV（0x10），
 *    仅允许后续存储模块使用用户保留区 0x30（32 KiB）；
 * 3. 分区核验通过后，按 256 字节分块只读扫描用户保留区，判断全片是否全为 0xFF（空白）。
 */

#include "flash_probe.h"
#include "partition.h"
#include "sfc.h"
#include "osal_debug.h"
#include <stdbool.h>
#include <stddef.h>

typedef struct {
    partition_ids_t id;
    uint32_t offset;
    uint32_t size;
} PartitionExpectation;

// 期望分区表（相对 Flash 基址偏移，取自固定版本 SDK 的 param_sector.json）
static const PartitionExpectation expected_layout[] = {
    {PARTITION_APP_IMAGE,  0x30000,     0x240000}, // 应用分区 0x20（2.25 MiB）
    {PARTITION_FOTA_DATA,  0x270000,    0x183000}, // FOTA 升级区 0x21（严禁占用）
    {PARTITION_RESERVE0,   USER_OFFSET, USER_SIZE}, // 用户保留区 0x30（32 KiB，日志专用）
    {PARTITION_CRASH_INFO, 0x3fb000,    0x1000},   // 崩溃记录区 0x11（4 KiB）
    {PARTITION_NV_DATA,    0x3fc000,    0x4000}    // NV 参数区 0x10（16 KiB）
};

const char *flash_probe(void)
{
    bool all_matched = true;
    const size_t partition_count = sizeof(expected_layout) / sizeof(expected_layout[0]);

    // 1. 逐项读取并核对 5 个分区的地址和长度
    for (size_t i = 0; i < partition_count; ++i) {
        partition_information_t info = {0};
        errcode_t rc = uapi_partition_get_info(expected_layout[i].id, &info);
        if (rc != ERRCODE_SUCC || info.type != PARTITION_BY_ADDRESS) {
            osal_printk("Coldchain: partition id=0x%x rc=0x%x type=%u\r\n",
                        (unsigned)expected_layout[i].id, (unsigned)rc, (unsigned)info.type);
            return "partition_error";
        }

        uint32_t actual_offset = info.part_info.addr_info.addr;
        uint32_t actual_size = info.part_info.addr_info.size;
        osal_printk("Coldchain: partition id=0x%x offset=0x%x size=0x%x\r\n",
                    (unsigned)expected_layout[i].id, (unsigned)actual_offset, (unsigned)actual_size);

        if (actual_offset != expected_layout[i].offset || actual_size != expected_layout[i].size) {
            all_matched = false;
        }
    }

    // 分区表与预期不符时立即中止，绝不读取或触碰用户区
    if (!all_matched) {
        return "layout_mismatch";
    }

    // 2. 分块只读扫描整个 32 KiB 用户保留区，发现任意非 0xFF 字节即判定为非空
    uint8_t chunk[256];
    for (uint32_t pos = 0; pos < USER_SIZE; pos += sizeof(chunk)) {
        errcode_t rc = uapi_sfc_reg_read(USER_OFFSET + pos, chunk, sizeof(chunk));
        if (rc != ERRCODE_SUCC) {
            osal_printk("Coldchain: read offset=0x%x rc=0x%x\r\n",
                        (unsigned)(USER_OFFSET + pos), (unsigned)rc);
            return "read_error";
        }
        for (size_t i = 0; i < sizeof(chunk); ++i) {
            if (chunk[i] != 0xff) {
                return "nonblank";
            }
        }
    }

    return "blank";
}
