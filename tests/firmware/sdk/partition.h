#pragma once
#include <stdint.h>

typedef unsigned errcode_t;
#define ERRCODE_SUCC 0
typedef enum {
    PARTITION_APP_IMAGE = 0x20, PARTITION_FOTA_DATA = 0x21, PARTITION_RESERVE0 = 0x30,
    PARTITION_CRASH_INFO = 0x11, PARTITION_NV_DATA = 0x10
} partition_ids_t;
typedef struct {
    enum { PARTITION_BY_ADDRESS, PARTITION_BY_PATH } type;
    struct {
        struct { uint32_t addr, size; } addr_info;
    } part_info;
} partition_information_t;
errcode_t uapi_partition_get_info(partition_ids_t id, partition_information_t *info);
