/*
 * 窗口 NDJSON 落盘模块：逐条序列化采样及伴随事件，并在整窗写完后强制同步落盘。
 */

#include "tracker_log.h"

// 将已格式化在 line 中的单条 JSON 补上换行符并完整写入文件。
static int write_ndjson_line(lfs_t *fs, lfs_file_t *file, char *line, size_t length)
{
    if (length == 0) {
        return LFS_ERR_INVAL;
    }

    // sample_json / event_json 保证末尾留有 '\0' 位置，此处将其原地替换为换行符
    line[length] = '\n';
    lfs_ssize_t written = lfs_file_write(fs, file, line, length + 1);
    if (written < 0) {
        return (int)written;
    }
    return (size_t)written == length + 1 ? 0 : LFS_ERR_IO;
}

int log_window(lfs_t *fs, lfs_file_t *file, const Config *config, const Window *w,
               char *scratch, size_t capacity)
{
    for (size_t i = 0; i < w->count; ++i) {
        const Tick *tick = &w->ticks[i];

        // 1. 写入当前时隙的采样记录
        size_t sample_len = sample_json(config, &tick->sample, scratch, capacity);
        int err = write_ndjson_line(fs, file, scratch, sample_len);
        if (err != 0) {
            return err;
        }

        // 2. 若本时隙伴随温度状态跃迁事件，紧随采样记录之后写入该事件
        if (tick->has_event) {
            size_t event_len = event_json(config, &tick->event, scratch, capacity);
            err = write_ndjson_line(fs, file, scratch, event_len);
            if (err != 0) {
                return err;
            }
        }
    }

    // 整窗记录写完后显式同步到 Flash 介质，防止数据滞留在内存缓存中导致掉电丢失
    return lfs_file_sync(fs, file);
}
