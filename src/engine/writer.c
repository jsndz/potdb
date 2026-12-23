#include "format.h"
#include "index.h"
#include "spatial_index.h"
#include "lifecycle.h"
#include "codec.h"
#include "error.h"
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/file.h>
#include <errno.h>

struct ptdb_writer {
    PTDBStore *store;
    int fd;
    int idx_fd;
    char *filepath;
    uint8_t dim;
    uint8_t time_unit;
    size_t point_stride;
    size_t chunk_header_size;
    PTDBConfig config;

    uint8_t *buffer;
    uint32_t buffered_count;
    uint8_t compression_mode;
    uint8_t *comp_buffer;
    size_t comp_buffer_cap;
    int64_t first_point_timestamp;
    int64_t last_timestamp;

    float min_x, max_x;
    float min_y, max_y;
    float min_z, max_z;

    uint32_t flushes_since_sync;
    bool has_new_chunks;
};

static ssize_t write_all(int fd, const void *buf, size_t count)
{
    const uint8_t *ptr = (const uint8_t *)buf;
    size_t total_written = 0;
    while (total_written < count)
    {
        ssize_t written = write(fd, ptr + total_written, count - total_written);
        if (written < 0)
        {
            if (errno == EINTR) continue;
            return PTDB_ERR_IO;
        }
        if (written == 0) return PTDB_ERR_IO;
        total_written += (size_t)written;
    }
    return (ssize_t)total_written;
}

static void sync_parent_directory(const char *filepath)
{
    char dir_buf[1024];
    const char *last_slash = strrchr(filepath, '/');
    if (!last_slash)
    {
        strcpy(dir_buf, ".");
    }
    else if (last_slash == filepath)
    {
        strcpy(dir_buf, "/");
    }
    else
    {
        size_t dir_len = (size_t)(last_slash - filepath);
        if (dir_len >= sizeof(dir_buf)) return;
        memcpy(dir_buf, filepath, dir_len);
        dir_buf[dir_len] = '\0';
    }

    int dir_fd = open(dir_buf, O_RDONLY | O_DIRECTORY);
    if (dir_fd != -1)
    {
#ifndef __EMSCRIPTEN__
        fsync(dir_fd);
#endif
        close(dir_fd);
    }
}

static int validate_next_chunk(PTDB *db, off_t *chunk_end_out, int64_t *end_time_out)
{
    off_t chunk_start = lseek(db->fd, 0, SEEK_CUR);
    if (chunk_start == -1) return 0;

    uint8_t hdr_buf[64];
    ssize_t h_read = read(db->fd, hdr_buf, db->chunk_header_size);
    if (h_read != (ssize_t)db->chunk_header_size) return 0;
    if (get_le16(hdr_buf + 0) != PTDB_CHUNK_MAGIC) return 0;

    uint16_t count;
    int64_t end_time;
    uint32_t payload_size;
    uint32_t checksum;

    if (db->dim == 2)
    {
        ChunkHeader2D ch;
        deserialize_chunk_header_2d(&ch, hdr_buf);
        count = ch.count;
        end_time = ch.end_time;
        payload_size = ch.payload_size;
        checksum = ch.checksum;
    }
    else
    {
        ChunkHeader3D ch;
        deserialize_chunk_header_3d(&ch, hdr_buf);
        count = ch.count;
        end_time = ch.end_time;
        payload_size = ch.payload_size;
        checksum = ch.checksum;
    }

    if (db->compression_mode == PTDB_COMPRESS_NONE)
    {
        if (payload_size != (uint32_t)count * (uint32_t)db->point_stride) return 0;
    }
    else
    {
        if (count == 0 || payload_size < codec_min_compressed_size(db->dim) ||
            payload_size > codec_max_compressed_size(db->dim, count))
        {
            return 0;
        }
    }

    // Reuse db->buffer if the chunk fits; otherwise allocate a temporary buffer. 
    size_t buffer_cap = (size_t)db->config.max_points * db->point_stride;
    bool fits_in_buffer = (payload_size <= buffer_cap);
    uint8_t *chk_buf = fits_in_buffer ? db->buffer : (uint8_t *)calloc(1, payload_size);
    if (!chk_buf) return 0;

    ssize_t p_read = read(db->fd, chk_buf, payload_size);
    if (p_read != (ssize_t)payload_size)
    {
        if (!fits_in_buffer) free(chk_buf);
        return 0;
    }

    uint32_t crc = crc32_update(PTDB_CRC32_INIT, hdr_buf, db->chunk_header_size - 4);
    crc = crc32_update(crc, chk_buf, payload_size);
    if (!fits_in_buffer) free(chk_buf);

    if ((crc ^ PTDB_CRC32_FINAL_XOR) != checksum) return 0;

    *chunk_end_out = chunk_start + (off_t)db->chunk_header_size + (off_t)payload_size;
    *end_time_out = end_time;
    return 1;
}

static int recover_chunks(PTDB *db, const char *filepath, off_t file_length)
{
    if (lseek(db->fd, (off_t)FILE_HEADER_SIZE, SEEK_SET) == -1)
    {
        log_sys("ptdb_open: lseek to header end");
        return PTDB_ERR_IO;
    }

    off_t last_valid_offset = (off_t)FILE_HEADER_SIZE;
    int64_t last_chunk_end_time = INT64_MIN;
    bool found_valid_chunk = false;

    off_t chunk_end = 0;
    int64_t end_time = 0;
    while (validate_next_chunk(db, &chunk_end, &end_time))
    {
        last_valid_offset = chunk_end;
        last_chunk_end_time = end_time;
        found_valid_chunk = true;
    }

    if (file_length > last_valid_offset && ftruncate(db->fd, last_valid_offset) == -1)
    {
        log_sys("ptdb_open: ftruncate torn chunk");
        return PTDB_ERR_IO;
    }

    if (lseek(db->fd, last_valid_offset, SEEK_SET) == -1)
    {
        log_sys("ptdb_open: lseek to last valid offset");
        return PTDB_ERR_IO;
    }

    db->buffered_count = 0;
    db->last_timestamp = found_valid_chunk ? last_chunk_end_time : INT64_MIN;
    db->idx_fd = index_open_or_rebuild(filepath, db->fd, db->dim, last_valid_offset);
    return PTDB_OK;
}

static int rollback_chunk_write(int fd, off_t chunk_start, const char *err_msg)
{
    log_sys(err_msg);
    if (ftruncate(fd, chunk_start) == -1) log_sys("ptdb_flush: ftruncate rollback");
    lseek(fd, chunk_start, SEEK_SET);
    return PTDB_ERR_IO;
}

static int write_chunk_header(PTDB *db, off_t chunk_start, const uint8_t *payload, uint32_t payload_size)
{
    uint8_t raw_hdr[64];
    const size_t hdr_size = db->chunk_header_size;

    if (db->dim == 2)
    {
        ChunkHeader2D h = {
            .magic = PTDB_CHUNK_MAGIC,
            .count = (uint16_t)db->buffered_count,
            .start_time = db->first_point_timestamp,
            .end_time = db->last_timestamp,
            .min_x = db->min_x, .max_x = db->max_x,
            .min_y = db->min_y, .max_y = db->max_y,
            .payload_size = payload_size
        };
        serialize_chunk_header_2d(raw_hdr, &h);
    }
    else
    {
        ChunkHeader3D h = {
            .magic = PTDB_CHUNK_MAGIC,
            .count = (uint16_t)db->buffered_count,
            .start_time = db->first_point_timestamp,
            .end_time = db->last_timestamp,
            .min_x = db->min_x, .max_x = db->max_x,
            .min_y = db->min_y, .max_y = db->max_y,
            .min_z = db->min_z, .max_z = db->max_z,
            .payload_size = payload_size
        };
        serialize_chunk_header_3d(raw_hdr, &h);
    }

    uint32_t crc = crc32_update(PTDB_CRC32_INIT, raw_hdr, hdr_size - 4);
    crc = crc32_update(crc, payload, payload_size);
    put_le32(raw_hdr + hdr_size - 4, crc ^ PTDB_CRC32_FINAL_XOR);

    if (write_all(db->fd, raw_hdr, hdr_size) != (ssize_t)hdr_size)
    {
        return rollback_chunk_write(db->fd, chunk_start, "ptdb_flush: write header");
    }
    return PTDB_OK;
}

static int apply_sync_policy(PTDB *db)
{
    if (db->config.sync_mode == PTDB_SYNC_NONE) return PTDB_OK;

    if (db->config.sync_mode == PTDB_SYNC_PERIODIC)
    {
        db->flushes_since_sync++;
        if (db->flushes_since_sync < db->config.sync_interval_flushes) return PTDB_OK;
    }

    if (fsync(db->fd) == -1)
    {
        log_sys("ptdb_flush: fsync");
        return PTDB_ERR_IO;
    }

    db->flushes_since_sync = 0;
    return PTDB_OK;
}

int ptdb_flush(PTDB *db)
{
    if (!db) return PTDB_OK;
    if (db->store) return lifecycle_store_flush(db->store);
    if (db->buffered_count == 0) return PTDB_OK;

    off_t chunk_start = lseek(db->fd, 0, SEEK_END);
    if (chunk_start == -1)
    {
        log_sys("ptdb_flush: lseek");
        return PTDB_ERR_IO;
    }

    const uint8_t *payload = db->buffer;
    uint32_t payload_size = db->buffered_count * (uint32_t)db->point_stride;
    if (db->compression_mode == PTDB_COMPRESS_DOD)
    {
        size_t comp_len = codec_compress_chunk(db->dim, (uint16_t)db->buffered_count,
                                               db->buffer, db->point_stride,
                                               db->comp_buffer, db->comp_buffer_cap);
        if (comp_len == 0) return PTDB_ERR_IO;
        payload = db->comp_buffer;
        payload_size = (uint32_t)comp_len;
    }

    if (write_chunk_header(db, chunk_start, payload, payload_size) != PTDB_OK) return PTDB_ERR_IO;

    if (write_all(db->fd, payload, payload_size) != (ssize_t)payload_size)
    {
        return rollback_chunk_write(db->fd, chunk_start, "ptdb_flush: write payload");
    }

    if (apply_sync_policy(db) != PTDB_OK) return PTDB_ERR_IO;

    index_append(db->idx_fd, db->first_point_timestamp, db->last_timestamp,
                 (uint64_t)chunk_start, db->config.sync_mode == PTDB_SYNC_ALWAYS);

    db->has_new_chunks = true;
    db->buffered_count = 0;
    return PTDB_OK;
}

int ptdb_init_ex(const char *filepath, uint8_t dim, uint8_t time_unit, uint8_t compression_mode)
{
    if (!filepath)
    {
        log_err("Database filepath is NULL");
        return PTDB_ERR_IO;
    }
    if (dim != 2 && dim != 3)
    {
        log_errf("Invalid dimension %u (must be 2 or 3)", dim);
        return PTDB_ERR_IO;
    }
    if (compression_mode != PTDB_COMPRESS_NONE && compression_mode != PTDB_COMPRESS_DOD)
    {
        log_errf("Invalid compression mode %u", compression_mode);
        return PTDB_ERR_IO;
    }
    if (time_unit == 0) time_unit = PTDB_TIME_UNIT_MS;

    int fd = open(filepath, O_RDWR | O_CREAT, S_IWUSR | S_IRUSR);
    if (fd == -1)
    {
        log_sys("ptdb_init: open");
        return PTDB_ERR_IO;
    }

    off_t file_length = lseek(fd, 0, SEEK_END);
    if (file_length == -1)
    {
        log_sys("ptdb_init: lseek");
        close(fd);
        return PTDB_ERR_IO;
    }
    if (file_length > 0)
    {
        log_errf("Database '%s' is already initialized (size = %ld)", filepath, (long)file_length);
        close(fd);
        return PTDB_ERR_IO;
    }

    FileHeader header = {
        .magic = PTDB_FILE_MAGIC,
        .version = PTDB_VERSION,
        .dim = dim,
        .time_unit = time_unit,
        .reserved = (uint64_t)compression_mode
    };
    uint8_t raw_hdr[FILE_HEADER_SIZE];
    serialize_file_header(raw_hdr, &header);

    if (write_all(fd, raw_hdr, FILE_HEADER_SIZE) != (ssize_t)FILE_HEADER_SIZE || fsync(fd) == -1)
    {
        log_sys("ptdb_init: write/fsync header");
        close(fd);
        return PTDB_ERR_IO;
    }

    sync_parent_directory(filepath);
    close(fd);
    index_init(filepath);
    return PTDB_OK;
}

int ptdb_init(const char *filepath, uint8_t dim, uint8_t time_unit)
{
    return ptdb_init_ex(filepath, dim, time_unit, PTDB_COMPRESS_NONE);
}

static int read_and_validate_header(int fd, const char *filepath, off_t file_length, FileHeader *out)
{
    if (file_length == 0)
    {
        log_errf("Database '%s' is uninitialised.", filepath);
        return PTDB_ERR_IO;
    }
    if (file_length < (off_t)FILE_HEADER_SIZE)
    {
        log_errf("Database '%s' is smaller than header size.", filepath);
        return PTDB_ERR_IO;
    }
    if (lseek(fd, 0, SEEK_SET) == -1)
    {
        log_sys("ptdb_open: lseek to start");
        return PTDB_ERR_IO;
    }

    uint8_t raw_hdr[FILE_HEADER_SIZE];
    if (read(fd, raw_hdr, FILE_HEADER_SIZE) != (ssize_t)FILE_HEADER_SIZE)
    {
        log_sys("ptdb_open: read header");
        return PTDB_ERR_IO;
    }

    deserialize_file_header(out, raw_hdr);
    if (out->magic != PTDB_FILE_MAGIC)
    {
        log_errf("Invalid file magic 0x%08X (expected 0x%08X)", out->magic, PTDB_FILE_MAGIC);
        return PTDB_ERR_IO;
    }
    if (out->version != PTDB_VERSION)
    {
        log_errf("Unsupported version %u (expected %u)", out->version, PTDB_VERSION);
        return PTDB_ERR_IO;
    }
    if (out->dim != 2 && out->dim != 3)
    {
        log_errf("Invalid dimension in header: %u", out->dim);
        return PTDB_ERR_IO;
    }
    return PTDB_OK;
}

static void init_writer_config(PTDB *db, const PTDBConfig *config)
{
    uint32_t max_pts = (config && config->max_points > 0) ? config->max_points : PTDB_DEFAULT_MAX_POINTS;
    db->config.max_points = (max_pts > 65535) ? 65535 : max_pts;

    db->config.max_time_window_ms = (config && config->max_time_window_ms > 0)
                                        ? config->max_time_window_ms
                                        : PTDB_DEFAULT_MAX_TIME_WINDOW_MS;

    uint8_t mode = config ? config->sync_mode : PTDB_DEFAULT_SYNC_MODE;
    if (mode != PTDB_SYNC_ALWAYS && mode != PTDB_SYNC_NONE && mode != PTDB_SYNC_PERIODIC)
    {
        mode = PTDB_DEFAULT_SYNC_MODE;
    }
    db->config.sync_mode = mode;

    db->config.sync_interval_flushes = (config && config->sync_interval_flushes > 0)
                                           ? config->sync_interval_flushes
                                           : PTDB_DEFAULT_SYNC_INTERVAL_FLUSHES;
    db->config.enable_spatial_index = config ? config->enable_spatial_index : false;
    db->flushes_since_sync = 0;
    db->has_new_chunks = false;
}

PTDB *ptdb_open(const char *filepath, const PTDBConfig *config)
{
    if (!filepath) return NULL;
    if (lifecycle_is_store(filepath))
    {
        PTDBStore *store = lifecycle_store_open(filepath, config);
        if (!store) return NULL;
        PTDB *db = (PTDB *)calloc(1, sizeof(PTDB));
        if (!db)
        {
            lifecycle_store_close(store);
            return NULL;
        }
        db->fd = -1;
        db->idx_fd = -1;
        db->store = store;
        return db;
    }

    PTDB *db = NULL;
    int fd = open(filepath, O_RDWR, S_IWUSR | S_IRUSR);
    if (fd == -1)
    {
        log_sys("ptdb_open: open");
        return NULL;
    }

    if (flock(fd, LOCK_EX | LOCK_NB) == -1)
    {
        if (errno == EWOULDBLOCK || errno == EAGAIN)
            log_errf("Database '%s' is already locked by another writer.", filepath);
        else
            log_sys("ptdb_open: flock");
        goto fail;
    }

    off_t file_length = lseek(fd, 0, SEEK_END);
    if (file_length == -1)
    {
        log_sys("ptdb_open: lseek");
        goto fail;
    }

    FileHeader header;
    if (read_and_validate_header(fd, filepath, file_length, &header) != PTDB_OK) goto fail;

    db = (PTDB *)calloc(1, sizeof(PTDB));
    if (!db)
    {
        log_sys("ptdb_open: malloc PTDB");
        goto fail;
    }

    db->fd = fd;
    db->idx_fd = -1;
    db->filepath = strdup(filepath);
    if (!db->filepath)
    {
        log_sys("ptdb_open: strdup filepath");
        goto fail;
    }
    db->dim = header.dim;
    db->time_unit = header.time_unit;
    db->compression_mode = (uint8_t)(header.reserved & 0xFFU);
    if (db->compression_mode != PTDB_COMPRESS_NONE && db->compression_mode != PTDB_COMPRESS_DOD)
    {
        log_errf("Unsupported compression mode %u in header", db->compression_mode);
        goto fail;
    }
    db->point_stride = (db->dim == 2) ? sizeof(Point2D) : sizeof(Point3D);
    db->chunk_header_size = (db->dim == 2) ? sizeof(ChunkHeader2D) : sizeof(ChunkHeader3D);
    init_writer_config(db, config);

    db->buffer = (uint8_t *)calloc(db->config.max_points, db->point_stride);
    if (!db->buffer)
    {
        log_sys("ptdb_open: calloc RAM buffer");
        goto fail;
    }

    if (db->compression_mode == PTDB_COMPRESS_DOD)
    {
        db->comp_buffer_cap = codec_max_compressed_size(db->dim, (uint16_t)db->config.max_points);
        db->comp_buffer = (uint8_t *)malloc(db->comp_buffer_cap);
        if (!db->comp_buffer)
        {
            log_sys("ptdb_open: malloc compression buffer");
            goto fail;
        }
    }

    if (recover_chunks(db, filepath, file_length) != PTDB_OK) goto fail;

    return db;

fail:
    if (db)
    {
        if (db->idx_fd != -1) close(db->idx_fd);
        free(db->filepath);
        free(db->comp_buffer);
        free(db->buffer);
        free(db);
    }
    close(fd);
    return NULL;
}

uint8_t ptdb_get_dim(const PTDB *db)
{
    if (!db) return 0;
    return db->store ? lifecycle_store_get_dim(db->store) : db->dim;
}

int ptdb_enforce_retention(PTDB *db, int64_t reference_time)
{
    if (!db) return PTDB_ERR_IO;
    if (!db->store) return PTDB_OK;
    return lifecycle_store_enforce_retention(db->store, reference_time);
}

int ptdb_close(PTDB *db)
{
    if (!db) return PTDB_OK;
    if (db->store)
    {
        int rc = lifecycle_store_close(db->store);
        db->store = NULL;
        free(db);
        return rc;
    }

    int ret = PTDB_OK;
    if (db->buffered_count > 0 && ptdb_flush(db) != PTDB_OK) ret = PTDB_ERR_IO;
    if (db->fd != -1 && db->config.sync_mode != PTDB_SYNC_NONE && fsync(db->fd) == -1)
    {
        log_sys("ptdb_close: fsync");
        ret = PTDB_ERR_IO;
    }

    if (db->config.enable_spatial_index && db->has_new_chunks && db->fd != -1 && db->filepath)
    {
        off_t valid_end = lseek(db->fd, 0, SEEK_END);
        if (valid_end >= (off_t)FILE_HEADER_SIZE)
        {
            spatial_index_build(db->filepath, db->fd, db->dim, valid_end);
        }
    }

    free(db->filepath);
    db->filepath = NULL;
    free(db->comp_buffer);
    db->comp_buffer = NULL;
    free(db->buffer);
    db->buffer = NULL;

    if (db->idx_fd != -1)
    {
        if (db->config.sync_mode != PTDB_SYNC_NONE) fsync(db->idx_fd);
        close(db->idx_fd);
        db->idx_fd = -1;
    }

    if (db->fd != -1)
    {
        flock(db->fd, LOCK_UN);
        if (close(db->fd) == -1)
        {
            log_sys("ptdb_close: close");
            ret = PTDB_ERR_IO;
        }
        db->fd = -1;
    }

    free(db);
    return ret;
}

static int prepare_insert(PTDB *db, uint8_t expected_dim, int64_t timestamp)
{
    if (!db) return PTDB_ERR_IO;

    if (db->dim != expected_dim)
    {
        log_errf("Schema mismatch. Database is %uD, cannot insert %uD point.",
                 db->dim, expected_dim);
        return PTDB_ERR_IO;
    }

    if (db->last_timestamp != INT64_MIN && timestamp < db->last_timestamp)
    {
        log_errf("Non-monotonic timestamp: %ld < %ld", (long)timestamp, (long)db->last_timestamp);
        return PTDB_ERR_NON_MONOTONIC;
    }
    // time window pooling
    bool window_expired = db->buffered_count > 0 &&
                          ((uint64_t)timestamp - (uint64_t)db->first_point_timestamp) >= (uint64_t)db->config.max_time_window_ms;
    if (window_expired && ptdb_flush(db) != PTDB_OK) return PTDB_ERR_IO;

    return PTDB_OK;
}

static inline void update_mbr_bounds(PTDB *db, uint8_t dim, int64_t timestamp, float x, float y, float z)
{
    if (db->buffered_count == 0)
    {
        db->first_point_timestamp = timestamp;
        db->min_x = db->max_x = x;
        db->min_y = db->max_y = y;
        db->min_z = db->max_z = z;
        return;
    }

    db->min_x = (x < db->min_x) ? x : db->min_x;
    db->max_x = (x > db->max_x) ? x : db->max_x;
    db->min_y = (y < db->min_y) ? y : db->min_y;
    db->max_y = (y > db->max_y) ? y : db->max_y;
    if (dim == 3)
    {
        db->min_z = (z < db->min_z) ? z : db->min_z;
        db->max_z = (z > db->max_z) ? z : db->max_z;
    }
}

static inline int insert_point_common(PTDB *db, uint8_t expected_dim, int64_t timestamp, float x, float y, float z)
{
    if (db && db->store) return lifecycle_store_insert(db->store, expected_dim, timestamp, x, y, z);
    int prep = prepare_insert(db, expected_dim, timestamp);
    if (prep != PTDB_OK) return prep;

    uint8_t *dest = db->buffer + (db->buffered_count * db->point_stride);
    put_le64(dest + 0, (uint64_t)timestamp);
    put_le_float(dest + 8, x);
    put_le_float(dest + 12, y);
    if (expected_dim == 3)
    {
        put_le_float(dest + 16, z);
        if (db->point_stride > 20) memset(dest + 20, 0, db->point_stride - 20);
    }

    update_mbr_bounds(db, expected_dim, timestamp, x, y, z);
    db->last_timestamp = timestamp;
    db->buffered_count++;

    if (db->buffered_count >= db->config.max_points) return ptdb_flush(db);
    return PTDB_OK;
}

int ptdb_insert_2d(PTDB *db, int64_t timestamp, float x, float y)
{
    return insert_point_common(db, 2, timestamp, x, y, 0.0f);
}

int ptdb_insert_3d(PTDB *db, int64_t timestamp, float x, float y, float z)
{
    return insert_point_common(db, 3, timestamp, x, y, z);
}

int ptdb_write_2d(PTDB *db, int64_t timestamp, float x, float y)
{
    return ptdb_insert_2d(db, timestamp, x, y);
}

int ptdb_write_3d(PTDB *db, int64_t timestamp, float x, float y, float z)
{
    return ptdb_insert_3d(db, timestamp, x, y, z);
}

int ptdb_insert_point(PTDB *db, const void *point)
{
    if (!db || !point) return PTDB_ERR_IO;

    if (db->dim == 2)
    {
        const Point2D *p = (const Point2D *)point;
        return ptdb_insert_2d(db, p->timestamp, p->x, p->y);
    }
    if (db->dim == 3)
    {
        const Point3D *p = (const Point3D *)point;
        return ptdb_insert_3d(db, p->timestamp, p->x, p->y, p->z);
    }
    return PTDB_ERR_IO;
}

int ptdb_poll(PTDB *db, int64_t current_time)
{
    if (!db) return PTDB_ERR_IO;
    if (db->store) return lifecycle_store_poll(db->store, current_time);
    if (db->buffered_count == 0) return PTDB_OK;

    if (current_time >= db->first_point_timestamp &&
        ((uint64_t)current_time - (uint64_t)db->first_point_timestamp) >= (uint64_t)db->config.max_time_window_ms)
    {
        return (ptdb_flush(db) == PTDB_OK) ? 1 : PTDB_ERR_IO;
    }
    return PTDB_OK;
}
