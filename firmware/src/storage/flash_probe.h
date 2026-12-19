#pragma once

#define USER_OFFSET 0x3f3000u
#define USER_SIZE 0x8000u

// 只读台架诊断；返回的状态字符串具有静态生命周期。
const char *flash_probe(void);
