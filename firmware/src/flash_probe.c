#include "flash_probe.h"
#include "partition.h"
#include "sfc.h"
#include "osal_debug.h"
#include <stdbool.h>
#include <stddef.h>


// Relative offsets from the pinned SDK's param_sector.json.
static const struct {
    partition_ids_t id;
    uint32_t offset, size;
} layout[] = {
    {PARTITION_APP_IMAGE, 0x30000, 0x240000},
    {PARTITION_FOTA_DATA, 0x270000, 0x183000},
    {PARTITION_RESERVE0, USER_OFFSET, USER_SIZE},
    {PARTITION_CRASH_INFO, 0x3fb000, 0x1000},
    {PARTITION_NV_DATA, 0x3fc000, 0x4000}
};

const char *flash_probe(void)
{
    bool matches = true;
    for (size_t i = 0; i < sizeof(layout) / sizeof(layout[0]); ++i) {
        partition_information_t info = {0};
        errcode_t rc = uapi_partition_get_info(layout[i].id, &info);
        if (rc != ERRCODE_SUCC || info.type != PARTITION_BY_ADDRESS) {
            osal_printk("Coldchain: partition id=0x%x rc=0x%x type=%u\r\n",
                        (unsigned)layout[i].id, (unsigned)rc, (unsigned)info.type);
            return "partition_error";
        }
        uint32_t offset = info.part_info.addr_info.addr;
        uint32_t size = info.part_info.addr_info.size;
        osal_printk("Coldchain: partition id=0x%x offset=0x%x size=0x%x\r\n",
                    (unsigned)layout[i].id, (unsigned)offset, (unsigned)size);
        if (offset != layout[i].offset || size != layout[i].size) {
            matches = false;
        }
    }
    if (!matches) {
        return "layout_mismatch";
    }

    uint8_t block[256];
    for (uint32_t pos = 0; pos < USER_SIZE; pos += sizeof(block)) {
        errcode_t rc = uapi_sfc_reg_read(USER_OFFSET + pos, block, sizeof(block));
        if (rc != ERRCODE_SUCC) {
            osal_printk("Coldchain: read offset=0x%x rc=0x%x\r\n",
                        (unsigned)(USER_OFFSET + pos), (unsigned)rc);
            return "read_error";
        }
        for (size_t i = 0; i < sizeof(block); ++i) {
            if (block[i] != 0xff) {
                return "nonblank";
            }
        }
    }
    return "blank";
}
