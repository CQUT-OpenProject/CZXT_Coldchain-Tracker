#include "bench_store.h"
#include "flash_probe.h"
#include "tracker_log.h"
#include "sfc.h"
#include "osal_debug.h"
#include <string.h>

#define BLOCK_SIZE 4096u
#define BLOCK_COUNT (USER_SIZE / BLOCK_SIZE)
#define FILE_NAME "bench.ndjson"

static bool valid(lfs_block_t block, lfs_off_t off, lfs_size_t n)
{
    return block < BLOCK_COUNT && off < BLOCK_SIZE && n && n <= BLOCK_SIZE - off;
}

static int io_result(errcode_t rc, unsigned addr)
{
    if (rc == ERRCODE_SUCC) return 0;
    osal_printk("Coldchain: flash_io offset=0x%x rc=0x%x\r\n", addr, (unsigned)rc);
    return LFS_ERR_IO;
}

static int read_block(const struct lfs_config *c, lfs_block_t block, lfs_off_t off,
                      void *buf, lfs_size_t n)
{
    (void)c;
    if (!valid(block, off, n)) return LFS_ERR_INVAL;
    unsigned addr = USER_OFFSET + block * BLOCK_SIZE + off;
    return io_result(uapi_sfc_reg_read(addr, buf, n), addr);
}

static int program(const struct lfs_config *c, lfs_block_t block, lfs_off_t off,
                   const void *buf, lfs_size_t n)
{
    if (!c->context || !valid(block, off, n)) return LFS_ERR_INVAL;
    unsigned addr = USER_OFFSET + block * BLOCK_SIZE + off;
    return io_result(uapi_sfc_reg_write(addr, (uint8_t *)buf, n), addr);
}

static int erase(const struct lfs_config *c, lfs_block_t block)
{
    if (!c->context || block >= BLOCK_COUNT) return LFS_ERR_INVAL;
    unsigned addr = USER_OFFSET + block * BLOCK_SIZE;
    return io_result(uapi_sfc_reg_erase(addr, BLOCK_SIZE), addr);
}

static int sync_flash(const struct lfs_config *c)
{
    (void)c;
    return 0; // SFC register operations complete synchronously.
}

static int create_batch(lfs_t *fs, const char *name, const Config *config, const Window *w, uint32_t generation)
{
    char line[768];
    uint32_t crc = UINT32_MAX;
    size_t bytes = 0;
    for (size_t i = 0; i < w->count; ++i) {
        size_t n = sample_json(config, &w->ticks[i].sample, line, sizeof(line));
        if (!n) return LFS_ERR_INVAL;
        line[n] = '\n';
        bytes += n + 1;
        if (bytes > BLOCK_SIZE) return LFS_ERR_FBIG;
        crc = lfs_crc(crc, line, n + 1);
    }
    // Commit the expected checksum atomically with the file data.
    struct lfs_attr attrs[] = {
        { .type = 1, .buffer = &crc, .size = sizeof(crc) },
        { .type = 2, .buffer = &generation, .size = sizeof(generation) }
    };
    struct lfs_file_config fc = { .attrs = attrs, .attr_count = 2 };
    lfs_file_t file;
    int rc = lfs_file_opencfg(fs, &file, name, LFS_O_WRONLY | LFS_O_CREAT | LFS_O_EXCL, &fc);
    if (rc) return rc;
    rc = log_window(fs, &file, config, w, line, sizeof(line));
    int close_rc = lfs_file_close(fs, &file);
    return rc ? rc : close_rc;
}

static int verify_batch(lfs_t *fs, const char *name, BenchReport *report)
{
    uint32_t expected = 0;
    int rc = lfs_getattr(fs, name, 1, &expected, sizeof(expected));
    if (rc < 0) return rc;
    if (rc != sizeof(expected)) return LFS_ERR_CORRUPT;
    lfs_file_t file;
    rc = lfs_file_open(fs, &file, name, LFS_O_RDONLY);
    if (rc) return rc;
    unsigned lines = 0;
    BenchReport result = { .crc = UINT32_MAX };
    for (;;) {
        uint8_t buf[256];
        rc = lfs_file_read(fs, &file, buf, sizeof(buf));
        if (rc <= 0) break;
        result.crc = lfs_crc(result.crc, buf, rc);
        result.bytes += rc;
        for (int i = 0; i < rc; ++i) lines += buf[i] == '\n';
    }
    int close_rc = lfs_file_close(fs, &file);
    if (rc < 0) return rc;
    if (close_rc) return close_rc;
    if (lines != 10 || result.crc != expected) return LFS_ERR_CORRUPT;
    *report = result;
    return 0;
}

static const struct lfs_config geometry = {
    .read = read_block, .prog = program, .erase = erase, .sync = sync_flash,
    .read_size = 16, .prog_size = 16, .block_size = BLOCK_SIZE, .block_count = BLOCK_COUNT,
    .cache_size = 256, .lookahead_size = 8, .block_cycles = 100
};

int bench_store(const Config *config, const Window *window, BenchReport *report)
{
    struct lfs_config cfg = geometry;
    lfs_t fs;
    const char *state = flash_probe();
    if (window) {
        if (strcmp(state, "blank") != 0 || window->count != 10) return LFS_ERR_INVAL;
        for (size_t i = 0; i < 10; ++i) {
            if (window->ticks[i].sample.seq != i || window->ticks[i].has_event) return LFS_ERR_INVAL;
        }
        cfg.context = &fs; // Permit mutations only during first provisioning.
        int rc = lfs_format(&fs, &cfg);
        if (rc) return rc;
        rc = lfs_mount(&fs, &cfg);
        if (rc) return rc;
        rc = create_batch(&fs, FILE_NAME, config, window, 0);
        int unmount_rc = lfs_unmount(&fs);
        if (rc) return rc;
        if (unmount_rc) return unmount_rc;
        cfg.context = NULL;
    } else if (strcmp(state, "nonblank") != 0) {
        return LFS_ERR_INVAL;
    }
    int rc = lfs_mount(&fs, &cfg);
    if (rc) return rc;
    rc = verify_batch(&fs, FILE_NAME, report);
    int unmount_rc = lfs_unmount(&fs);
    return rc ? rc : unmount_rc;
}

static const char *const names[LOG_CAPACITY] = {
    "batch1.ndjson", "batch2.ndjson", "batch3.ndjson", "batch4.ndjson"
};

static int scan(lfs_t *fs, BatchLog *log)
{
    BenchReport original;
    int rc = verify_batch(fs, FILE_NAME, &original);
    if (rc) return rc;
    *log = (BatchLog){0};
    uint32_t oldest = UINT32_MAX;
    for (unsigned i = 0; i < LOG_CAPACITY; ++i) {
        struct lfs_info info;
        rc = lfs_stat(fs, names[i], &info);
        if (rc == LFS_ERR_NOENT) continue;
        if (rc) return rc;
        if (log->count != i || info.type != LFS_TYPE_REG) return LFS_ERR_CORRUPT;
        rc = verify_batch(fs, names[i], &log->files[i]);
        if (rc) return rc;
        uint32_t gen;
        rc = lfs_getattr(fs, names[i], 2, &gen, sizeof(gen));
        if (rc == LFS_ERR_NOATTR) gen = i + 1; // Legacy append-only files.
        else if (rc < 0) return rc;
        else if (rc != sizeof(gen)) return LFS_ERR_CORRUPT;
        if (!gen || (gen - 1) % LOG_CAPACITY != i) return LFS_ERR_CORRUPT;
        if (gen > log->generation) log->generation = gen;
        if (gen < oldest) oldest = gen;
        ++log->count;
    }
    if (log->count && (log->generation - oldest != log->count - 1 ||
        (log->count < LOG_CAPACITY && oldest != 1))) return LFS_ERR_CORRUPT;
    lfs_ssize_t used = lfs_fs_size(fs);
    if (used < 0) return used;
    if ((unsigned)used > BLOCK_COUNT) return LFS_ERR_CORRUPT;
    log->free_blocks = BLOCK_COUNT - (unsigned)used;
    return 0;
}

int bench_batches(BatchLog *log, const Config *config, const Window *window)
{
    if (strcmp(flash_probe(), "nonblank") != 0) return LFS_ERR_INVAL;
    struct lfs_config cfg = geometry;
    lfs_t fs;
    int rc = lfs_mount(&fs, &cfg);
    if (rc) return rc;
    BatchLog current;
    rc = scan(&fs, &current);
    if (!rc && window) {
        if (current.generation == UINT32_MAX || current.generation != log->generation ||
            current.count != log->count || window->count != 10 ||
                 window->first_seq % 10 != 0) rc = LFS_ERR_INVAL;
        for (size_t i = 0; !rc && i < 10; ++i) {
            if (window->ticks[i].sample.seq != window->first_seq + i ||
                window->ticks[i].has_event) rc = LFS_ERR_INVAL;
        }
        if (!rc) {
            unsigned index = current.generation % LOG_CAPACITY;
            Config batch = *config;
            char volume[] = "batch1";
            volume[5] += index;
            batch.volume = volume;
            cfg.context = &fs;
            // A reset before rename leaves the previous ring intact.
            const char *temp = "bench-next.tmp";
            rc = lfs_remove(&fs, temp);
            if (rc == LFS_ERR_NOENT) rc = 0;
            if (!rc) rc = create_batch(&fs, temp, &batch, window, current.generation + 1);
            BenchReport check;
            if (!rc) rc = verify_batch(&fs, temp, &check);
            if (!rc) rc = lfs_rename(&fs, temp, names[index]);
            cfg.context = NULL;
        }
    }
    int end = lfs_unmount(&fs);
    if (rc) return rc;
    if (end) return end;
    if (window) {
        uint32_t expected = current.generation + 1;
        rc = lfs_mount(&fs, &cfg);
        if (rc) return rc;
        rc = scan(&fs, &current);
        end = lfs_unmount(&fs);
        if (rc) return rc;
        if (end) return end;
        if (current.generation != expected) return LFS_ERR_CORRUPT;
    }
    *log = current;
    return 0;
}

_Static_assert(sizeof(Volume) <= BLOCK_SIZE, "volume exceeds flash block");
static lfs_t journal;
static struct lfs_config journal_cfg;
static bool mounted;
static const char *const slots[] = {"pending0", "pending1", "pending2", "pending3"};

int volume_close(void)
{
    if (!mounted) return LFS_ERR_INVAL;
    mounted = false;
    return lfs_unmount(&journal);
}

int volume_open(void)
{
    if (mounted || strcmp(flash_probe(), "nonblank")) return LFS_ERR_INVAL;
    journal_cfg = geometry;
    int rc = lfs_mount(&journal, &journal_cfg);
    if (rc) return rc;
    mounted = true;
    BenchReport original;
    rc = verify_batch(&journal, FILE_NAME, &original);
    if (!rc) {
        journal_cfg.context = &journal;
        // Only a verified confirmation can rename a pending file to this tombstone.
        rc = lfs_remove(&journal, "confirmed");
        if (rc == LFS_ERR_NOENT) rc = 0;
    }
    if (rc) volume_close();
    return rc;
}

static uint32_t checksum(const Volume *v)
{
    return lfs_crc(UINT32_MAX, v, offsetof(Volume, crc));
}

int volume_load(unsigned slot, Volume *out)
{
    if (!mounted || slot >= LOG_CAPACITY) return LFS_ERR_INVAL;
    lfs_file_t f;
    int rc = lfs_file_open(&journal, &f, slots[slot], LFS_O_RDONLY);
    if (rc) return rc;
    lfs_ssize_t n = lfs_file_read(&journal, &f, out, sizeof(*out));
    lfs_soff_t size = lfs_file_size(&journal, &f);
    rc = lfs_file_close(&journal, &f);
    if (rc) return rc;
    if (n < 0) return n;
    if ((size_t)n != sizeof(*out) || (size_t)size != sizeof(*out) ||
        out->crc != checksum(out) || !out->count || out->count > 30 || out->events > 10 ||
        out->device[64] || out->boot[16] || out->volume[47]) return LFS_ERR_CORRUPT;
    return 0;
}

static Volume check_volume;

int volume_save(unsigned slot, Volume *data)
{
    int rc = volume_load(slot, &check_volume);
    if (rc != LFS_ERR_NOENT) return rc ? rc : LFS_ERR_EXIST;
    if (!data->count || data->count > 30 || data->events > 10) return LFS_ERR_INVAL;
    // Migrate only the disposable diagnostic ring. Never touch bench.ndjson.
    struct lfs_info info;
    rc = lfs_stat(&journal, names[slot], &info);
    if (!rc) {
        BenchReport old;
        rc = verify_batch(&journal, names[slot], &old);
        if (!rc) rc = lfs_remove(&journal, names[slot]);
    }
    if (rc && rc != LFS_ERR_NOENT) return rc;
    data->crc = checksum(data);
    lfs_file_t f;
    rc = lfs_file_open(&journal, &f, "seal.tmp", LFS_O_WRONLY | LFS_O_CREAT | LFS_O_TRUNC);
    if (rc) return rc;
    lfs_ssize_t n = lfs_file_write(&journal, &f, data, sizeof(*data));
    rc = lfs_file_close(&journal, &f);
    if (rc) return rc;
    if (n < 0) return n;
    if ((size_t)n != sizeof(*data)) return LFS_ERR_IO;
    rc = lfs_rename(&journal, "seal.tmp", slots[slot]);
    if (!rc) rc = volume_load(slot, &check_volume);
    if (!rc && memcmp(data, &check_volume, sizeof(*data))) return LFS_ERR_CORRUPT;
    return rc;
}

int volume_retire(unsigned slot, const Volume *expected)
{
    int rc = volume_load(slot, &check_volume);
    if (rc) return rc;
    if (memcmp(expected, &check_volume, sizeof(*expected))) return LFS_ERR_INVAL;
    rc = lfs_rename(&journal, slots[slot], "confirmed");
    return rc ? rc : lfs_remove(&journal, "confirmed");
}
