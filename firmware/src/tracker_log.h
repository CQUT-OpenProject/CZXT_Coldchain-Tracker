#pragma once

#include "windows.h"
#include "lfs.h"

// Caller owns the mounted FS and a new or verified append-only volume.
// On failure preserve the file and stop appending until the tail is inspected.
int log_window(lfs_t *fs, lfs_file_t *file, const Config *config, const Window *w,
               char *scratch, size_t capacity);
