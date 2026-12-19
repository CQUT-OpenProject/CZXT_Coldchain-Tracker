#include "tracker_log.h"

static int write_record(lfs_t *fs, lfs_file_t *file, char *line, size_t length)
{
    if (!length) {
        return LFS_ERR_INVAL;
    }
    line[length] = '\n';
    lfs_ssize_t n = lfs_file_write(fs, file, line, length + 1);
    if (n < 0) {
        return (int)n;
    }
    return (size_t)n == length + 1 ? 0 : LFS_ERR_IO;
}

int log_window(lfs_t *fs, lfs_file_t *file, const Config *config, const Window *w,
               char *scratch, size_t capacity)
{
    for (size_t i = 0; i < w->count; ++i) {
        const Tick *tick = &w->ticks[i];
        size_t length = sample_json(config, &tick->sample, scratch, capacity);
        int err = write_record(fs, file, scratch, length);
        if (err) {
            return err;
        }
        if (tick->has_event) {
            length = event_json(config, &tick->event, scratch, capacity);
            err = write_record(fs, file, scratch, length);
            if (err) {
                return err;
            }
        }
    }
    return lfs_file_sync(fs, file);
}
