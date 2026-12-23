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
    PTDBConfig config;

    ManifestHeader manifest;
    FileEntry *entries;
    size_t entries_cap;
    size_t active_idx;
    PTDB *active_writer;
};

typedef struct {
    uint32_t file_id;
    PTDBReader *reader;
} CachedFileReader;

struct ptdb_store_reader {
    char *dir_path;
    ManifestHeader manifest;
    FileEntry *entries;
    bool manifest_loaded;
    off_t man_stat_size;
    time_t man_stat_mtime;
    ino_t man_stat_ino;

    CachedFileReader *readers;
    size_t reader_count;
    size_t reader_cap;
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

static int build_manifest_path(const char *dir_path, char *out, size_t out_sz)
{
    int n = snprintf(out, out_sz, "%s/MANIFEST", dir_path);
    return (n > 0 && (size_t)n < out_sz) ? 0 : -1;
}

int lifecycle_file_path(const char *dir_path, uint32_t file_id, char *out, size_t out_sz)
{
    int n = snprintf(out, out_sz, "%s/data_%06u.db", dir_path, file_id);
    return (n > 0 && (size_t)n < out_sz) ? 0 : -1;
}

bool lifecycle_is_store(const char *path)
{
    if (!path) return false;
    struct stat st;
    if (stat(path, &st) != 0 || !S_ISDIR(st.st_mode)) return false;

    char man_path[1024];
    if (build_manifest_path(path, man_path, sizeof(man_path)) != 0) return false;
    return access(man_path, F_OK) == 0;
}

int lifecycle_manifest_load(const char *dir_path, ManifestHeader *hdr_out, FileEntry **entries_out)
{
    if (!dir_path || !hdr_out || !entries_out) return -1;
    *entries_out = NULL;

    char man_path[1024];
    if (build_manifest_path(dir_path, man_path, sizeof(man_path)) != 0) return -1;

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
        hdr_out->dim < 2 || hdr_out->dim > PTDB_MAX_CHANNELS)
    {
        close(fd);
        return -1;
    }

    uint64_t remaining = (uint64_t)(fsize - (off_t)MANIFEST_HEADER_SIZE);
    if (remaining != (uint64_t)hdr_out->file_count * (uint64_t)FILE_ENTRY_SIZE)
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

int lifecycle_manifest_save(const char *dir_path, const ManifestHeader *hdr, const FileEntry *entries)
{
    if (!dir_path || !hdr) return -1;

    char man_path[1024], tmp_path[1040];
    if (build_manifest_path(dir_path, man_path, sizeof(man_path)) != 0 ||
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

static void unlink_data_files(const char *dir_path, uint32_t file_id)
{
    char path[1024], idx_path[1040], sidx_path[1040];
    if (lifecycle_file_path(dir_path, file_id, path, sizeof(path)) != 0) return;
    unlink(path);
    if (snprintf(idx_path, sizeof(idx_path), "%s.idx", path) < (int)sizeof(idx_path)) unlink(idx_path);
    if (snprintf(sidx_path, sizeof(sidx_path), "%s.sidx", path) < (int)sizeof(sidx_path)) unlink(sidx_path);
}

static uint8_t read_file_time_unit(const char *path)
{
    int fd = open(path, O_RDONLY);
    if (fd == -1) return PTDB_TIME_UNIT_MS;

    uint8_t raw[FILE_HEADER_SIZE];
    ssize_t r = read(fd, raw, FILE_HEADER_SIZE);
    close(fd);
    if (r != (ssize_t)FILE_HEADER_SIZE) return PTDB_TIME_UNIT_MS;

    FileHeader fh;
    deserialize_file_header(&fh, raw);
    return (fh.time_unit != 0) ? fh.time_unit : PTDB_TIME_UNIT_MS;
}

static bool should_compact_file(const char *path, const FileEntry *entry,
                                uint32_t max_points, float fill_threshold)
{
    if (entry->point_count == 0 || max_points == 0) return false;

    char idx_path[1040];
    if (snprintf(idx_path, sizeof(idx_path), "%s.idx", path) >= (int)sizeof(idx_path)) return false;

    struct stat st;
    if (stat(idx_path, &st) != 0 || st.st_size <= (off_t)INDEX_HEADER_SIZE) return false;

    size_t chunk_count = (size_t)(st.st_size - (off_t)INDEX_HEADER_SIZE) / INDEX_ENTRY_SIZE;
    if (chunk_count <= 1) return false;

    double fill = (double)entry->point_count / ((double)chunk_count * (double)max_points);
    float thresh = (fill_threshold > 0.0f) ? fill_threshold : 0.25f;
    return fill < (double)thresh;
}

int ptdb_store_init(const char *dir_path, uint8_t dim, uint8_t time_unit, uint8_t compression_mode)
{
    if (!dir_path || dim < 2 || dim > PTDB_MAX_CHANNELS) return PTDB_ERR_IO;
    if (compression_mode != PTDB_COMPRESS_NONE && compression_mode != PTDB_COMPRESS_DOD)
    {
        return PTDB_ERR_IO;
    }
    if (time_unit == 0) time_unit = PTDB_TIME_UNIT_MS;

    if (mkdir(dir_path, 0755) == -1 && errno != EEXIST)
    {
        log_sys("ptdb_store_init: mkdir");
        return PTDB_ERR_IO;
    }

    char man_path[1024];
    if (build_manifest_path(dir_path, man_path, sizeof(man_path)) != 0) return PTDB_ERR_IO;
    if (access(man_path, F_OK) == 0)
    {
        log_errf("Store '%s' is already initialized.", dir_path);
        return PTDB_ERR_IO;
    }

    char first_path[1024];
    if (lifecycle_file_path(dir_path, 1, first_path, sizeof(first_path)) != 0) return PTDB_ERR_IO;
    if (ptdb_init_ex(first_path, dim, time_unit, compression_mode) != PTDB_OK) return PTDB_ERR_IO;

    ManifestHeader hdr = {
        .magic = PTDB_MANIFEST_MAGIC,
        .version = PTDB_MANIFEST_VERSION,
        .dim = dim,
        .compression_mode = compression_mode,
        .next_file_id = 2,
        .file_count = 1
    };
    FileEntry first = {
        .file_id = 1,
        .flags = PTDB_FILE_ACTIVE,
        .min_time = INT64_MAX,
        .max_time = INT64_MIN,
        .point_count = 0
    };

    return (lifecycle_manifest_save(dir_path, &hdr, &first) == 0) ? PTDB_OK : PTDB_ERR_IO;
}

static int store_append_active_file(PTDBStore *store, char *path_out, size_t path_sz)
{
    uint32_t new_id = store->manifest.next_file_id;
    if ((size_t)store->manifest.file_count >= store->entries_cap)
    {
        size_t new_cap = (store->entries_cap == 0) ? 4 : (store->entries_cap * 2);
        FileEntry *tmp = (FileEntry *)realloc(store->entries, new_cap * sizeof(FileEntry));
        if (!tmp) return PTDB_ERR_IO;
        store->entries = tmp;
        store->entries_cap = new_cap;
    }

    if (lifecycle_file_path(store->dir_path, new_id, path_out, path_sz) != 0 ||
        ptdb_init_ex(path_out, store->manifest.dim, store->time_unit, store->manifest.compression_mode) != PTDB_OK)
    {
        return PTDB_ERR_IO;
    }

    store->manifest.next_file_id++;
    size_t new_idx = store->manifest.file_count++;
    store->entries[new_idx] = (FileEntry){
        .file_id = new_id,
        .flags = PTDB_FILE_ACTIVE,
        .min_time = INT64_MAX,
        .max_time = INT64_MIN,
        .point_count = 0
    };
    store->active_idx = new_idx;
    return PTDB_OK;
}

PTDBStore *lifecycle_store_open(const char *dir_path, const PTDBConfig *config)
{
    if (!dir_path) return NULL;

    ManifestHeader hdr;
    FileEntry *entries = NULL;
    if (lifecycle_manifest_load(dir_path, &hdr, &entries) != 0)
    {
        log_errf("ptdb_open: failed to load MANIFEST in '%s'", dir_path);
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

    if (config) store->config = *config;
    if (store->config.max_points == 0) store->config.max_points = PTDB_DEFAULT_MAX_POINTS;
    if (store->config.max_time_window_ms == 0)
    {
        store->config.max_time_window_ms = PTDB_DEFAULT_MAX_TIME_WINDOW_MS;
    }

    store->manifest = hdr;
    store->entries = entries;
    store->entries_cap = hdr.file_count;
    store->time_unit = PTDB_TIME_UNIT_MS;

    size_t active_idx = (size_t)-1;
    for (uint32_t i = 0; i < hdr.file_count; i++)
    {
        if (entries[i].flags & PTDB_FILE_ACTIVE)
        {
            active_idx = i;
            break;
        }
    }

    char active_path[1024];
    if (active_idx == (size_t)-1)
    {
        if (store_append_active_file(store, active_path, sizeof(active_path)) != PTDB_OK)
        {
            free(store->entries);
            free(store->dir_path);
            free(store);
            return NULL;
        }
        lifecycle_manifest_save(dir_path, &store->manifest, store->entries);
    }
    else
    {
        store->active_idx = active_idx;
        if (lifecycle_file_path(dir_path, store->entries[active_idx].file_id, active_path, sizeof(active_path)) != 0)
        {
            free(store->entries);
            free(store->dir_path);
            free(store);
            return NULL;
        }
        store->time_unit = read_file_time_unit(active_path);
    }

    store->active_writer = ptdb_open(active_path, &store->config);
    if (!store->active_writer)
    {
        free(store->entries);
        free(store->dir_path);
        free(store);
        return NULL;
    }

    return store;
}

uint8_t lifecycle_store_get_dim(const PTDBStore *store)
{
    return store ? store->manifest.dim : 0;
}

static int store_rotate_file(PTDBStore *store, int64_t reference_time)
{
    FileEntry *old_file = &store->entries[store->active_idx];
    uint32_t old_id = old_file->file_id;

    if (ptdb_close(store->active_writer) != PTDB_OK)
    {
        store->active_writer = NULL;
        return PTDB_ERR_IO;
    }
    store->active_writer = NULL;
    old_file->flags &= ~PTDB_FILE_ACTIVE;

    char old_path[1024];
    if (store->config.auto_compact_on_rotate &&
        lifecycle_file_path(store->dir_path, old_id, old_path, sizeof(old_path)) == 0 &&
        should_compact_file(old_path, old_file, store->config.max_points, store->config.compact_fill_threshold))
    {
        if (ptdb_compact(old_path, &store->config) == PTDB_OK)
        {
            old_file->flags |= PTDB_FILE_COMPACTED;
        }
    }

    char new_path[1024];
    if (store_append_active_file(store, new_path, sizeof(new_path)) != PTDB_OK) return PTDB_ERR_IO;

    store->active_writer = ptdb_open(new_path, &store->config);
    if (!store->active_writer) return PTDB_ERR_IO;

    if (lifecycle_manifest_save(store->dir_path, &store->manifest, store->entries) != 0)
    {
        return PTDB_ERR_IO;
    }

    if (store->config.retention_ms > 0)
    {
        return lifecycle_store_enforce_retention(store, reference_time);
    }
    return PTDB_OK;
}

static int maybe_rotate_before_insert(PTDBStore *store, int64_t timestamp)
{
    FileEntry *active = &store->entries[store->active_idx];
    if (active->point_count == 0) return PTDB_OK;

    bool duration_hit = (store->config.max_file_duration_ms > 0) &&
                        timestamp >= active->min_time &&
                        (((uint64_t)timestamp - (uint64_t)active->min_time) >= (uint64_t)store->config.max_file_duration_ms);

    bool size_hit = false;
    if (!duration_hit && store->config.max_file_bytes > 0)
    {
        char active_path[1024];
        struct stat st;
        if (lifecycle_file_path(store->dir_path, active->file_id, active_path, sizeof(active_path)) == 0 &&
            stat(active_path, &st) == 0 &&
            (uint64_t)st.st_size >= store->config.max_file_bytes)
        {
            size_hit = true;
        }
    }

    return (duration_hit || size_hit) ? store_rotate_file(store, timestamp) : PTDB_OK;
}

int lifecycle_store_insert_nd(PTDBStore *store, uint8_t expected_dim, int64_t timestamp, const float *values)
{
    if (!store || !store->active_writer || !values) return PTDB_ERR_IO;
    if (store->manifest.dim != expected_dim)
    {
        log_errf("Schema mismatch. Database is %uD, cannot insert %uD point.",
                 store->manifest.dim, expected_dim);
        return PTDB_ERR_IO;
    }
    if (maybe_rotate_before_insert(store, timestamp) != PTDB_OK) return PTDB_ERR_IO;

    int rc = ptdb_insert_nd(store->active_writer, timestamp, values, expected_dim);
    if (rc != PTDB_OK) return rc;

    FileEntry *active = &store->entries[store->active_idx];
    if (active->point_count == 0 || timestamp < active->min_time) active->min_time = timestamp;
    if (active->point_count == 0 || timestamp > active->max_time) active->max_time = timestamp;
    active->point_count++;
    return PTDB_OK;
}

int lifecycle_store_insert(PTDBStore *store, uint8_t expected_dim, int64_t timestamp, float x, float y, float z)
{
    float vals[3] = {x, y, z};
    return lifecycle_store_insert_nd(store, expected_dim, timestamp, vals);
}

int lifecycle_store_flush(PTDBStore *store)
{
    if (!store || !store->active_writer) return PTDB_ERR_IO;
    return ptdb_flush(store->active_writer);
}

int lifecycle_store_poll(PTDBStore *store, int64_t current_time)
{
    if (!store || !store->active_writer) return PTDB_ERR_IO;
    return ptdb_poll(store->active_writer, current_time);
}

int lifecycle_store_enforce_retention(PTDBStore *store, int64_t reference_time)
{
    if (!store) return PTDB_ERR_IO;
    if (store->config.retention_ms <= 0) return PTDB_OK;
    if (store->manifest.file_count == 0 || store->active_idx >= store->manifest.file_count) return PTDB_OK;

    int64_t cutoff = (reference_time < INT64_MIN + store->config.retention_ms)
                         ? INT64_MIN
                         : (reference_time - store->config.retention_ms);
    uint32_t keep_count = 0;
    uint32_t active_file_id = store->entries[store->active_idx].file_id;
    bool removed_any = false;

    for (uint32_t i = 0; i < store->manifest.file_count; i++)
    {
        FileEntry e = store->entries[i];
        bool is_active = (e.flags & PTDB_FILE_ACTIVE) != 0;
        bool expired = !is_active && (e.point_count == 0 || e.max_time < cutoff);
        if (expired)
        {
            unlink_data_files(store->dir_path, e.file_id);
            removed_any = true;
            continue;
        }
        store->entries[keep_count] = e;
        if (e.file_id == active_file_id) store->active_idx = keep_count;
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

int lifecycle_store_close(PTDBStore *store)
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

static bool entry_still_exists(const FileEntry *entries, uint32_t count, uint32_t file_id)
{
    for (uint32_t i = 0; i < count; i++)
    {
        if (entries[i].file_id == file_id) return true;
    }
    return false;
}

static bool refresh_store_manifest(PTDBStoreReader *sr)
{
    char man_path[1024];
    if (!sr->dir_path || build_manifest_path(sr->dir_path, man_path, sizeof(man_path)) != 0)
    {
        return false;
    }

    struct stat st;
    if (stat(man_path, &st) != 0) return false;

    if (sr->manifest_loaded &&
        st.st_size == sr->man_stat_size &&
        st.st_mtime == sr->man_stat_mtime &&
        st.st_ino == sr->man_stat_ino)
    {
        return true;
    }

    ManifestHeader new_hdr;
    FileEntry *new_entries = NULL;
    if (lifecycle_manifest_load(sr->dir_path, &new_hdr, &new_entries) != 0) return false;

    free(sr->entries);
    sr->manifest = new_hdr;
    sr->entries = new_entries;
    sr->manifest_loaded = true;
    sr->man_stat_size = st.st_size;
    sr->man_stat_mtime = st.st_mtime;
    sr->man_stat_ino = st.st_ino;

    size_t keep = 0;
    for (size_t i = 0; i < sr->reader_count; i++)
    {
        if (!entry_still_exists(sr->entries, sr->manifest.file_count, sr->readers[i].file_id))
        {
            ptdb_reader_close(sr->readers[i].reader);
            continue;
        }
        sr->readers[keep++] = sr->readers[i];
    }
    sr->reader_count = keep;
    return true;
}

static PTDBReader *get_cached_file_reader(PTDBStoreReader *sr, uint32_t file_id)
{
    for (size_t i = 0; i < sr->reader_count; i++)
    {
        if (sr->readers[i].file_id == file_id) return sr->readers[i].reader;
    }

    char path[1024];
    if (lifecycle_file_path(sr->dir_path, file_id, path, sizeof(path)) != 0) return NULL;

    PTDBReader *r = ptdb_reader_open(path);
    if (!r) return NULL;

    if (sr->reader_count >= sr->reader_cap)
    {
        size_t new_cap = (sr->reader_cap == 0) ? 8 : (sr->reader_cap * 2);
        CachedFileReader *tmp = (CachedFileReader *)realloc(sr->readers, new_cap * sizeof(CachedFileReader));
        if (!tmp)
        {
            ptdb_reader_close(r);
            return NULL;
        }
        sr->readers = tmp;
        sr->reader_cap = new_cap;
    }

    sr->readers[sr->reader_count++] = (CachedFileReader){ .file_id = file_id, .reader = r };
    return r;
}

PTDBStoreReader *lifecycle_store_reader_open(const char *dir_path)
{
    if (!dir_path) return NULL;

    PTDBStoreReader *sr = (PTDBStoreReader *)calloc(1, sizeof(PTDBStoreReader));
    if (!sr) return NULL;

    sr->dir_path = strdup(dir_path);
    if (!sr->dir_path)
    {
        free(sr);
        return NULL;
    }

    if (!refresh_store_manifest(sr))
    {
        free(sr->dir_path);
        free(sr);
        return NULL;
    }
    return sr;
}

uint8_t lifecycle_store_reader_get_dim(const PTDBStoreReader *sr)
{
    return sr ? sr->manifest.dim : 0;
}

static uint64_t store_query_common(PTDBStoreReader *sr, uint8_t expected_dim,
                                   int64_t min_time, int64_t max_time,
                                   const PTDBQueryRange2D *r2, const PTDBQueryRange3D *r3,
                                   ptdb_point_2d_callback cb2, ptdb_point_3d_callback cb3,
                                   ptdb_point_nd_callback cbn,
                                   void *user_data)
{
    if (!sr || !refresh_store_manifest(sr)) return 0;
    if (!cbn && sr->manifest.dim != expected_dim) return 0;

    uint64_t total = 0;
    for (uint32_t i = 0; i < sr->manifest.file_count; i++)
    {
        const FileEntry *e = &sr->entries[i];
        if (e->point_count == 0) continue;
        if (e->max_time < min_time || e->min_time > max_time) continue;

        PTDBReader *r = get_cached_file_reader(sr, e->file_id);
        if (!r) continue;
        if (cbn)
            total += ptdb_query_range_nd(r, r3, cbn, user_data);
        else if (expected_dim == 2)
            total += ptdb_query_range_2d(r, r2, cb2, user_data);
        else
            total += ptdb_query_range_3d(r, r3, cb3, user_data);
    }
    return total;
}

uint64_t lifecycle_store_query_2d(PTDBStoreReader *sr, const PTDBQueryRange2D *range,
                                  ptdb_point_2d_callback cb, void *user_data)
{
    if (!range || !cb) return 0;
    return store_query_common(sr, 2, range->min_time, range->max_time, range, NULL, cb, NULL, NULL, user_data);
}

uint64_t lifecycle_store_query_3d(PTDBStoreReader *sr, const PTDBQueryRange3D *range,
                                  ptdb_point_3d_callback cb, void *user_data)
{
    if (!range || !cb) return 0;
    return store_query_common(sr, 3, range->min_time, range->max_time, NULL, range, NULL, cb, NULL, user_data);
}

uint64_t lifecycle_store_query_nd(PTDBStoreReader *sr, const PTDBQueryRange3D *range,
                                  ptdb_point_nd_callback cb, void *user_data)
{
    if (!sr || !range || !cb) return 0;
    return store_query_common(sr, sr->manifest.dim, range->min_time, range->max_time, NULL, range, NULL, NULL, cb, user_data);
}

void lifecycle_store_reader_close(PTDBStoreReader *sr)
{
    if (!sr) return;
    for (size_t i = 0; i < sr->reader_count; i++)
    {
        ptdb_reader_close(sr->readers[i].reader);
    }
    free(sr->readers);
    free(sr->entries);
    free(sr->dir_path);
    free(sr);
}
