#pragma once

// H3863 用户保留区（PARTITION_RESERVE0，0x30）的相对 Flash 偏移与大小（32 KiB）
#define USER_OFFSET 0x3f3000u
#define USER_SIZE   0x8000u

// 只读核验板载分区表和用户保留区空白状态；返回静态生命周期状态字符串：
// "partition_error" / "layout_mismatch" / "read_error" / "nonblank" / "blank"
const char *flash_probe(void);
