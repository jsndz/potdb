#include "lifecycle.h"
#include "error.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

struct ptdb_store {
    char *dir_path;
    uint8_t time_unit;
    PTDBConfig writer_cfg;
    PTDBLifecycleConfig lc_cfg;

    ManifestHeader manifest;
    FileEntry *entries;
    size_t entries_cap;
    size_t active_idx;
    PTDB *active_writer;
};

static int lc_write_all(int fd, const void *buf, size_t count)
{
    const uint8_t *ptr = (const uint8_t *)buf;
    size_t total = 0;
    while (total < count)
    {
        ssize_t w = write(fd, ptr + total, count - total);
        if (w < 0)
        {
            if (errno == EINTR) continue;
            return -1;
        }
        if (w == 0) return -1;
        total += (size_t)w;
    }
    return 0;
}

static int lc_read_all(int fd, void *buf, size_t count)
{
    uint8_t *ptr = (uint8_t *)buf;
    size_t total = 0;
    while (total < count)
    {
        ssize_t r = read(fd, ptr + total, count - total);
        if (r < 0)
        {
            if (errno == EINTR) continue;
            return -1;
        }
        if (r == 0) return -1;
        total += (size_t)r;
    }
    return 0;
}

/* Formats segment file path as "<dir_path>/data_NNNNNN.db". */
int lifecycle_file_path(const char *dir_path, uint32_t file_id, char *out, size_t out_sz)
{
    int n = snprintf(out, out_sz, "%s/data_%06u.db", dir_path, file_id);
    return (n > 0 && (size_t)n < out_sz) ? 0 : -1;
}

/*
 * Loads <dir_path>/MANIFEST and validates its magic, version, dim, and exact byte length.
 * Allocates *entries_out (caller must free).
 */
int lifecycle_manifest_load(const char *dir_path, ManifestHeader *hdr_out, FileEntry **entries_out)
{
    if (!dir_path || !hdr_out || !entries_out) return -1;
    *entries_out = NULL;

    char man_path[1024];
    if (snprintf(man_path, sizeof(man_path), "%s/MANIFEST", dir_path) >= (int)sizeof(man_path)) return -1;

    int fd = open(man_path, O_RDONLY);
    if (fd == -1) return -1;

    off_t fsize = lseek(fd, 0, SEEK_END);
    if (fsize < (off_t)MANIFEST_HEADER_SIZE || lseek(fd, 0, SEEK_SET) == -1)
    {
        close(fd);
        return -1;
    }

    uint8_t raw_hdr[MANIFEST_HEADER_SIZE];
    if (lc_read_all(fd, raw_hdr, MANIFEST_HEADER_SIZE) != 0)
    {
        close(fd);
        return -1;
    }

    deserialize_manifest_header(hdr_out, raw_hdr);
    if (hdr_out->magic != PTDB_MANIFEST_MAGIC || hdr_out->version != PTDB_MANIFEST_VERSION ||
        (hdr_out->dim != 2 && hdr_out->dim != 3))
    {
        close(fd);
        return -1;
    }

    off_t expected_size = (off_t)MANIFEST_HEADER_SIZE +
                          ((off_t)hdr_out->file_count * (off_t)FILE_ENTRY_SIZE);
    if (fsize != expected_size)
    {
        close(fd);
        return -1;
    }

    if (hdr_out->file_count == 0)
    {
        close(fd);
        return 0;
    }

    size_t raw_bytes = (size_t)hdr_out->file_count * FILE_ENTRY_SIZE;
    uint8_t *raw_entries = (uint8_t *)malloc(raw_bytes);
    FileEntry *entries = (FileEntry *)malloc((size_t)hdr_out->file_count * sizeof(FileEntry));
    if (!raw_entries || !entries)
    {
        free(raw_entries);
        free(entries);
        close(fd);
        return -1;
    }

    if (lc_read_all(fd, raw_entries, raw_bytes) != 0)
    {
        free(raw_entries);
        free(entries);
        close(fd);
        return -1;
    }
    close(fd);

    for (uint32_t i = 0; i < hdr_out->file_count; i++)
    {
        deserialize_file_entry(&entries[i], raw_entries + ((size_t)i * FILE_ENTRY_SIZE));
    }
    free(raw_entries);
    *entries_out = entries;
    return 0;
}

/*
 * Crash-safe MANIFEST update: writes to MANIFEST.tmp, fsync()s, and atomically rename()s over MANIFEST.
 */
int lifecycle_manifest_save(const char *dir_path, const ManifestHeader *hdr, const FileEntry *entries)
{
    if (!dir_path || !hdr) return -1;

    char man_path[1024], tmp_path[1040];
    if (snprintf(man_path, sizeof(man_path), "%s/MANIFEST", dir_path) >= (int)sizeof(man_path) ||
        snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", man_path) >= (int)sizeof(tmp_path))
    {
        return -1;
    }

    int fd = open(tmp_path, O_RDWR | O_CREAT | O_TRUNC, S_IWUSR | S_IRUSR);
    if (fd == -1) return -1;

    uint8_t raw_hdr[MANIFEST_HEADER_SIZE];
    serialize_manifest_header(raw_hdr, hdr);
    int rc = lc_write_all(fd, raw_hdr, MANIFEST_HEADER_SIZE);

    for (uint32_t i = 0; rc == 0 && i < hdr->file_count; i++)
    {
        uint8_t raw_ent[FILE_ENTRY_SIZE];
        serialize_file_entry(raw_ent, &entries[i]);
        rc = lc_write_all(fd, raw_ent, FILE_ENTRY_SIZE);
    }

    if (rc != 0 || fsync(fd) == -1)
    {
        close(fd);
        unlink(tmp_path);
        return -1;
    }
    close(fd);

    if (rename(tmp_path, man_path) == -1)
    {
        unlink(tmp_path);
        return -1;
    }
    return 0;
}

/* Deletes a segment's data file plus its optional .idx and .sidx sidecars in O(1). */
static void unlink_segment_files(const char *dir_path, uint32_t file_id)
{
    char seg_path[1024], idx_path[1040], sidx_path[1040];
    if (lifecycle_file_path(dir_path, file_id, seg_path, sizeof(seg_path)) != 0) return;
    unlink(seg_path);
    if (snprintf(idx_path, sizeof(idx_path), "%s.idx", seg_path) < (int)sizeof(idx_path)) unlink(idx_path);
    if (snprintf(sidx_path, sizeof(sidx_path), "%s.sidx", seg_path) < (int)sizeof(sidx_path)) unlink(sidx_path);
}

static uint8_t read_segment_time_unit(const char *seg_path)
{
    int fd = open(seg_path, O_RDONLY);
    if (fd == -1) return PTDB_TIME_UNIT_MS;

    uint8_t raw[FILE_HEADER_SIZE];
    ssize_t r = read(fd, raw, FILE_HEADER_SIZE);
    close(fd);
    if (r != (ssize_t)FILE_HEADER_SIZE) return PTDB_TIME_UNIT_MS;

    FileHeader fh;
    deserialize_file_header(&fh, raw);
    return (fh.time_unit != 0) ? fh.time_unit : PTDB_TIME_UNIT_MS;
}

/*
 * Computes average chunk fill ratio using the .db.idx entry count (1 entry per chunk):
 *   fill = point_count / (chunk_count * max_points)
 * Returns true if the closed segment is sparse enough to benefit from compaction.
 */
static bool should_compact_segment(const char *seg_path, const FileEntry *entry,
                                   uint32_t max_points, float fill_threshold)
{
    if (entry->point_count == 0 || max_points == 0) return false;

    char idx_path[1040];
    if (snprintf(idx_path, sizeof(idx_path), "%s.idx", seg_path) >= (int)sizeof(idx_path)) return false;

    struct stat st;
    if (stat(idx_path, &st) != 0 || st.st_size <= (off_t)INDEX_HEADER_SIZE) return false;

    size_t chunk_count = (size_t)(st.st_size - (off_t)INDEX_HEADER_SIZE) / INDEX_ENTRY_SIZE;
    if (chunk_count <= 1) return false;

    double fill = (double)entry->point_count / ((double)chunk_count * (double)max_points);
    float thresh = (fill_threshold > 0.0f) ? fill_threshold : 0.25f;
    return fill < (double)thresh;
}

/*
 * Initializes a brand-new directory-backed store:
 *   1. Validates dim (2 or 3) and compression_mode (NONE or DOD); defaults time_unit to ms.
 *   2. Creates dir_path (allowing an already-existing empty directory) and refuses to overwrite
 *      if MANIFEST already exists.
 *   3. Creates the first empty data file (data_000001.db) with ptdb_init_ex().
 *   4. Writes the initial MANIFEST with next_file_id = 2 and one active FileEntry for file 1.
 */
int ptdb_store_init(const char *dir_path, uint8_t dim, uint8_t time_unit, uint8_t compression_mode)
{
    if (!dir_path || (dim != 2 && dim != 3)) return PTDB_ERR_IO;
    if (compression_mode != PTDB_COMPRESS_NONE && compression_mode != PTDB_COMPRESS_DOD)
    {
        return PTDB_ERR_IO;
    }
    if (time_unit == 0) time_unit = PTDB_TIME_UNIT_MS;

    /* Create store directory; EEXIST is okay as long as MANIFEST is not already present. */
    if (mkdir(dir_path, 0755) == -1 && errno != EEXIST)
    {
        log_sys("ptdb_store_init: mkdir");
        return PTDB_ERR_IO;
    }

    char man_path[1024];
    if (snprintf(man_path, sizeof(man_path), "%s/MANIFEST", dir_path) >= (int)sizeof(man_path))
    {
        return PTDB_ERR_IO;
    }
    /* Guard against re-initializing an existing store and wiping its catalog. */
    if (access(man_path, F_OK) == 0)
    {
        log_errf("Store '%s' is already initialized.", dir_path);
        return PTDB_ERR_IO;
    }

    /* Create the very first data file: data_000001.db. */
    char seg_path[1024];
    if (lifecycle_file_path(dir_path, 1, seg_path, sizeof(seg_path)) != 0) return PTDB_ERR_IO;
    if (ptdb_init_ex(seg_path, dim, time_unit, compression_mode) != PTDB_OK) return PTDB_ERR_IO;

    /* next_file_id = 2 because file 1 is created above; file_count = 1. */
    ManifestHeader hdr = {
        .magic = PTDB_MANIFEST_MAGIC,
        .version = PTDB_MANIFEST_VERSION,
        .dim = dim,
        .compression_mode = compression_mode,
        .next_file_id = 2,
        .file_count = 1
    };
    /* Sentinel min_time = INT64_MAX and max_time = INT64_MIN mark an empty file. */
    FileEntry first = {
        .file_id = 1,
        .flags = PTDB_FILE_ACTIVE,
        .min_time = INT64_MAX,
        .max_time = INT64_MIN,
        .point_count = 0
    };

    if (lifecycle_manifest_save(dir_path, &hdr, &first) != 0) return PTDB_ERR_IO;
    return PTDB_OK;
}

/*
 * Opens an existing store directory for appending:
 *   1. Loads MANIFEST header and all FileEntry records into memory.
 *   2. Copies writer_cfg (applying default max_points / max_time_window_ms if 0) and lc_cfg.
 *   3. Finds the file marked PTDB_FILE_ACTIVE (or creates a new active file if none exists).
 *   4. Reads the active file's time_unit from its FileHeader and opens it with ptdb_open().
 */
PTDBStore *ptdb_store_open(const char *dir_path, const PTDBConfig *writer_cfg, const PTDBLifecycleConfig *lc_cfg)
{
    if (!dir_path) return NULL;

    ManifestHeader hdr;
    FileEntry *entries = NULL;
    if (lifecycle_manifest_load(dir_path, &hdr, &entries) != 0)
    {
        log_errf("ptdb_store_open: failed to load MANIFEST in '%s'", dir_path);
        return NULL;
    }

    PTDBStore *store = (PTDBStore *)calloc(1, sizeof(PTDBStore));
    if (!store)
    {
        free(entries);
        return NULL;
    }

    store->dir_path = strdup(dir_path);
    if (!store->dir_path)
    {
        free(entries);
        free(store);
        return NULL;
    }

    /* Apply caller configs, filling in defaults for 0 values so compaction fill math has valid max_points. */
    if (writer_cfg) store->writer_cfg = *writer_cfg;
    if (store->writer_cfg.max_points == 0) store->writer_cfg.max_points = PTDB_DEFAULT_MAX_POINTS;
    if (store->writer_cfg.max_time_window_ms == 0)
    {
        store->writer_cfg.max_time_window_ms = PTDB_DEFAULT_MAX_TIME_WINDOW_MS;
    }
    if (lc_cfg) store->lc_cfg = *lc_cfg;

    store->manifest = hdr;
    store->entries = entries;
    store->entries_cap = hdr.file_count;

    /* Locate the currently active data file (the one with PTDB_FILE_ACTIVE set). */
    size_t active_idx = (size_t)-1;
    for (uint32_t i = 0; i < hdr.file_count; i++)
    {
        if (entries[i].flags & PTDB_FILE_ACTIVE)
        {
            active_idx = i;
            break;
        }
    }

    char seg_path[1024];
    if (active_idx == (size_t)-1)
    {
        /* Recovery case: no file is marked active, so create a fresh data_NNNNNN.db and append to MANIFEST. */
        uint32_t new_id = store->manifest.next_file_id++;
        if (lifecycle_file_path(dir_path, new_id, seg_path, sizeof(seg_path)) != 0 ||
            ptdb_init_ex(seg_path, store->manifest.dim, PTDB_TIME_UNIT_MS, store->manifest.compression_mode) != PTDB_OK)
        {
            free(store->entries);
            free(store->dir_path);
            free(store);
            return NULL;
        }
        FileEntry *tmp = (FileEntry *)realloc(store->entries, ((size_t)store->manifest.file_count + 1) * sizeof(FileEntry));
        if (!tmp)
        {
            free(store->entries);
            free(store->dir_path);
            free(store);
            return NULL;
        }
        store->entries = tmp;
        active_idx = store->manifest.file_count++;
        store->entries_cap = store->manifest.file_count;
        store->entries[active_idx] = (FileEntry){
            .file_id = new_id,
            .flags = PTDB_FILE_ACTIVE,
            .min_time = INT64_MAX,
            .max_time = INT64_MIN,
            .point_count = 0
        };
        lifecycle_manifest_save(dir_path, &store->manifest, store->entries);
    }
    else
    {
        /* Normal case: build the path for the existing active file. */
        if (lifecycle_file_path(dir_path, store->entries[active_idx].file_id, seg_path, sizeof(seg_path)) != 0)
        {
            free(store->entries);
            free(store->dir_path);
            free(store);
            return NULL;
        }
    }

    /* Preserve the store's original time_unit (used when rotating to future files) and open the writer. */
    store->active_idx = active_idx;
    store->time_unit = read_segment_time_unit(seg_path);
    store->active_writer = ptdb_open(seg_path, &store->writer_cfg);
    if (!store->active_writer)
    {
        free(store->entries);
        free(store->dir_path);
        free(store);
        return NULL;
    }

    return store;
}

/*
 * Rotates from the current active data file to a brand-new one:
 *   1. Flushes and closes the old writer (which also builds .sidx if enabled) and clears PTDB_FILE_ACTIVE.
 *   2. If auto_compact_on_rotate is true and the closed file's chunks are sparse, compacts it via ptdb_compact().
 *   3. Creates and opens the next data_NNNNNN.db using next_file_id and appends a new active FileEntry.
 *   4. Atomically persists the updated MANIFEST.
 *   5. If retention_ms > 0, runs ptdb_store_enforce_retention() to unlink any expired closed files.
 */
static int store_rotate_segment(PTDBStore *store, int64_t reference_time)
{
    FileEntry *old_seg = &store->entries[store->active_idx];
    uint32_t old_id = old_seg->file_id;

    /* Step 1: flush buffered points, close the old file, and mark it immutable (not active). */
    if (ptdb_close(store->active_writer) != PTDB_OK)
    {
        store->active_writer = NULL;
        return PTDB_ERR_IO;
    }
    store->active_writer = NULL;
    old_seg->flags &= ~PTDB_FILE_ACTIVE;

    /* Step 2: optionally compact the just-closed file if average chunk fill is below threshold. */
    char old_path[1024];
    if (store->lc_cfg.auto_compact_on_rotate &&
        lifecycle_file_path(store->dir_path, old_id, old_path, sizeof(old_path)) == 0 &&
        should_compact_segment(old_path, old_seg, store->writer_cfg.max_points, store->lc_cfg.compact_fill_threshold))
    {
        if (ptdb_compact(old_path, &store->writer_cfg) == PTDB_OK)
        {
            old_seg->flags |= PTDB_FILE_COMPACTED;
        }
    }

    /* Step 3: initialize the next numbered data file (data_NNNNNN.db). */
    uint32_t new_id = store->manifest.next_file_id++;
    char new_path[1024];
    if (lifecycle_file_path(store->dir_path, new_id, new_path, sizeof(new_path)) != 0 ||
        ptdb_init_ex(new_path, store->manifest.dim, store->time_unit, store->manifest.compression_mode) != PTDB_OK)
    {
        return PTDB_ERR_IO;
    }

    /* Grow the in-memory entries array if we reached its allocated capacity. */
    if ((size_t)store->manifest.file_count >= store->entries_cap)
    {
        size_t new_cap = (store->entries_cap == 0) ? 4 : (store->entries_cap * 2);
        FileEntry *tmp = (FileEntry *)realloc(store->entries, new_cap * sizeof(FileEntry));
        if (!tmp) return PTDB_ERR_IO;
        store->entries = tmp;
        store->entries_cap = new_cap;
    }

    /* Append the new active FileEntry and point active_idx to it. */
    size_t new_idx = store->manifest.file_count++;
    store->entries[new_idx] = (FileEntry){
        .file_id = new_id,
        .flags = PTDB_FILE_ACTIVE,
        .min_time = INT64_MAX,
        .max_time = INT64_MIN,
        .point_count = 0
    };
    store->active_idx = new_idx;

    /* Open the newly created file as the active writer. */
    store->active_writer = ptdb_open(new_path, &store->writer_cfg);
    if (!store->active_writer) return PTDB_ERR_IO;

    /* Step 4: persist the updated MANIFEST atomically (MANIFEST.tmp -> rename). */
    if (lifecycle_manifest_save(store->dir_path, &store->manifest, store->entries) != 0)
    {
        return PTDB_ERR_IO;
    }

    /* Step 5: drop any closed files older than (reference_time - retention_ms). */
    if (store->lc_cfg.retention_ms > 0)
    {
        return ptdb_store_enforce_retention(store, reference_time);
    }
    return PTDB_OK;
}

/*
 * Hybrid rotation check run before each insert:
 * Rolls over to a new data file when EITHER:
 *   - Duration rule: (timestamp - active.min_time) >= max_file_duration_ms
 *   - Size rule:     active .db file size on disk  >= max_file_bytes
 * Never rotates an empty file (point_count == 0).
 */
static int maybe_rotate_before_insert(PTDBStore *store, int64_t timestamp)
{
    FileEntry *active = &store->entries[store->active_idx];
    if (active->point_count == 0) return PTDB_OK;

    bool duration_hit = (store->lc_cfg.max_file_duration_ms > 0) &&
                        ((timestamp - active->min_time) >= store->lc_cfg.max_file_duration_ms);

    /* Only call stat() on disk if duration didn't already trigger and max_file_bytes is enabled. */
    bool size_hit = false;
    if (!duration_hit && store->lc_cfg.max_file_bytes > 0)
    {
        char active_path[1024];
        struct stat st;
        if (lifecycle_file_path(store->dir_path, active->file_id, active_path, sizeof(active_path)) == 0 &&
            stat(active_path, &st) == 0 &&
            (uint64_t)st.st_size >= store->lc_cfg.max_file_bytes)
        {
            size_hit = true;
        }
    }

    if (duration_hit || size_hit)
    {
        return store_rotate_segment(store, timestamp);
    }
    return PTDB_OK;
}

/*
 * Appends one 2D point to the store:
 *   1. Rotates to a new file first if duration or size limit is reached.
 *   2. Inserts the point into the active PTDB writer.
 *   3. Updates the active FileEntry's [min_time, max_time] and point_count in memory.
 */
int ptdb_store_insert_2d(PTDBStore *store, int64_t timestamp, float x, float y)
{
    if (!store || !store->active_writer) return PTDB_ERR_IO;
    if (maybe_rotate_before_insert(store, timestamp) != PTDB_OK) return PTDB_ERR_IO;

    int rc = ptdb_insert_2d(store->active_writer, timestamp, x, y);
    if (rc != PTDB_OK) return rc;

    /* Re-fetch active pointer because rotation may have realloc()'d store->entries. */
    FileEntry *active = &store->entries[store->active_idx];
    if (active->point_count == 0 || timestamp < active->min_time) active->min_time = timestamp;
    if (active->point_count == 0 || timestamp > active->max_time) active->max_time = timestamp;
    active->point_count++;
    return PTDB_OK;
}

/* Appends one 3D point to the store (same rotate -> insert -> update metadata flow as 2D). */
int ptdb_store_insert_3d(PTDBStore *store, int64_t timestamp, float x, float y, float z)
{
    if (!store || !store->active_writer) return PTDB_ERR_IO;
    if (maybe_rotate_before_insert(store, timestamp) != PTDB_OK) return PTDB_ERR_IO;

    int rc = ptdb_insert_3d(store->active_writer, timestamp, x, y, z);
    if (rc != PTDB_OK) return rc;

    /* Re-fetch active pointer because rotation may have realloc()'d store->entries. */
    FileEntry *active = &store->entries[store->active_idx];
    if (active->point_count == 0 || timestamp < active->min_time) active->min_time = timestamp;
    if (active->point_count == 0 || timestamp > active->max_time) active->max_time = timestamp;
    active->point_count++;
    return PTDB_OK;
}

/*
 * O(1) TTL retention sweep:
 * Computes cutoff = reference_time - retention_ms, then compacts store->entries[] in place:
 *   - Closed files that are empty or have max_time < cutoff are unlinked (.db, .idx, .sidx).
 *   - The active file is NEVER deleted even if its timestamps are older than cutoff.
 *   - Updates store->active_idx if earlier entries were removed and saves MANIFEST atomically.
 */
int ptdb_store_enforce_retention(PTDBStore *store, int64_t reference_time)
{
    if (!store) return PTDB_ERR_IO;
    if (store->lc_cfg.retention_ms <= 0) return PTDB_OK;

    int64_t cutoff = reference_time - store->lc_cfg.retention_ms;
    uint32_t keep_count = 0;
    uint32_t active_seg_id = store->entries[store->active_idx].file_id;
    bool removed_any = false;

    for (uint32_t i = 0; i < store->manifest.file_count; i++)
    {
        FileEntry e = store->entries[i];
        bool is_active = (e.flags & PTDB_FILE_ACTIVE) != 0;
        bool expired = !is_active && (e.point_count == 0 || e.max_time < cutoff);
        if (expired)
        {
            unlink_segment_files(store->dir_path, e.file_id);
            removed_any = true;
            continue;
        }
        /* Keep this entry and track the new index of the active file. */
        store->entries[keep_count] = e;
        if (e.file_id == active_seg_id) store->active_idx = keep_count;
        keep_count++;
    }

    if (removed_any)
    {
        store->manifest.file_count = keep_count;
        if (lifecycle_manifest_save(store->dir_path, &store->manifest, store->entries) != 0)
        {
            return PTDB_ERR_IO;
        }
    }
    return PTDB_OK;
}

/*
 * Cleanly shuts down the store:
 *   1. Flushes and closes the active writer (rebuilding its .sidx if enabled).
 *   2. Saves MANIFEST so final min_time, max_time, and point_count are persisted on disk.
 *   3. Frees all allocated memory.
 */
int ptdb_store_close(PTDBStore *store)
{
    if (!store) return PTDB_OK;

    int ret = PTDB_OK;
    if (store->active_writer)
    {
        if (ptdb_close(store->active_writer) != PTDB_OK) ret = PTDB_ERR_IO;
        store->active_writer = NULL;
    }

    if (lifecycle_manifest_save(store->dir_path, &store->manifest, store->entries) != 0)
    {
        ret = PTDB_ERR_IO;
    }

    free(store->entries);
    free(store->dir_path);
    free(store);
    return ret;
}

/*
 * Multi-file 2D range query:
 *   1. Loads MANIFEST and verifies the store dimension is 2D.
 *   2. Skips empty files and any file whose [min_time, max_time] does not overlap the query
 *      (without even opening those files).
 *   3. Opens each matching file with PTDBReader and delegates to ptdb_query_range_2d()
 *      (which automatically uses that file's .sidx or .idx if available).
 */
uint64_t ptdb_store_query_range_2d(const char *dir_path, const PTDBQueryRange2D *range,
                                   ptdb_point_2d_callback callback, void *user_data)
{
    if (!dir_path || !range || !callback) return 0;

    ManifestHeader hdr;
    FileEntry *entries = NULL;
    if (lifecycle_manifest_load(dir_path, &hdr, &entries) != 0 || hdr.dim != 2)
    {
        free(entries);
        return 0;
    }

    uint64_t total = 0;
    char seg_path[1024];
    for (uint32_t i = 0; i < hdr.file_count; i++)
    {
        /* Fast manifest-level pruning: skip empty or non-overlapping files before opening them. */
        if (entries[i].point_count == 0) continue;
        if (entries[i].max_time < range->min_time || entries[i].min_time > range->max_time) continue;
        if (lifecycle_file_path(dir_path, entries[i].file_id, seg_path, sizeof(seg_path)) != 0) continue;

        PTDBReader *r = ptdb_reader_open(seg_path);
        if (!r) continue;
        total += ptdb_query_range_2d(r, range, callback, user_data);
        ptdb_reader_close(r);
    }

    free(entries);
    return total;
}

/* Multi-file 3D range query: identical manifest pruning + per-file PTDBReader flow as 2D. */
uint64_t ptdb_store_query_range_3d(const char *dir_path, const PTDBQueryRange3D *range,
                                   ptdb_point_3d_callback callback, void *user_data)
{
    if (!dir_path || !range || !callback) return 0;

    ManifestHeader hdr;
    FileEntry *entries = NULL;
    if (lifecycle_manifest_load(dir_path, &hdr, &entries) != 0 || hdr.dim != 3)
    {
        free(entries);
        return 0;
    }

    uint64_t total = 0;
    char seg_path[1024];
    for (uint32_t i = 0; i < hdr.file_count; i++)
    {
        /* Fast manifest-level pruning: skip empty or non-overlapping files before opening them. */
        if (entries[i].point_count == 0) continue;
        if (entries[i].max_time < range->min_time || entries[i].min_time > range->max_time) continue;
        if (lifecycle_file_path(dir_path, entries[i].file_id, seg_path, sizeof(seg_path)) != 0) continue;

        PTDBReader *r = ptdb_reader_open(seg_path);
        if (!r) continue;
        total += ptdb_query_range_3d(r, range, callback, user_data);
        ptdb_reader_close(r);
    }

    free(entries);
    return total;
}
