#pragma once

#include "windows.h"
#include "lfs.h"

/*
 * 将一个采样窗口以 NDJSON（每行一条 JSON 记录）格式追加写入已打开的 LittleFS 文件，
 * 并在全部记录写入完成后调用 lfs_file_sync 强制同步落盘。
 *
 * 调用方约束：
 * - 负责持有已挂载的 LittleFS 实例和打开的文件句柄；
 * - 若写入或同步返回错误，须保留现场、暂停继续追加，待检查尾部数据后再决定恢复方式。
 */
int log_window(lfs_t *fs, lfs_file_t *file, const Config *config, const Window *w,
               char *scratch, size_t capacity);
