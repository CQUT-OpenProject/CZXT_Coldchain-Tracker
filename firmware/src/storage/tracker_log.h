#pragma once

#include "windows.h"
#include "lfs.h"

// 调用方持有已挂载的文件系统及新建或已校验的只追加卷。
// 失败时保留文件并暂停追加，直到检查尾部数据。
int log_window(lfs_t *fs, lfs_file_t *file, const Config *config, const Window *w,
               char *scratch, size_t capacity);
