#pragma once
#include "partition.h"
errcode_t uapi_sfc_reg_read(uint32_t addr, uint8_t *dst, uint32_t size);
errcode_t uapi_sfc_reg_write(uint32_t addr, uint8_t *data, uint32_t size);
errcode_t uapi_sfc_reg_erase(uint32_t addr, uint32_t size);
