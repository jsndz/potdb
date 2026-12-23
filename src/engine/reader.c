
#include "format.h"
#include "index.h"
#include "spatial_index.h"
#include "lifecycle.h"
#include "codec.h"
#include "error.h"
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

struct ptdb_reader {
    PTDBStoreReader *store_reader;
    int fd;
    char *filepath;
    uint8_t dim;
    uint8_t time_unit;
    uint8_t compression_mode;
    size_t point_stride;
    size_t chunk_header_size;
    void *points_buffer;
    size_t points_buffer_capacity;
    uint8_t *comp_buffer;
    size_t comp_buffer_capacity;

    IndexEntry *idx_entries;
    size_t idx_count;
    bool idx_loaded;
    off_t idx_stat_size;
    time_t idx_stat_mtime;
    ino_t idx_stat_ino;

    SpatialIndex sidx;
    bool sidx_loaded;
    off_t sidx_stat_size;
    time_t sidx_stat_mtime;
    ino_t sidx_stat_ino;
};

PTDBReader *ptdb_reader_open(const char *filepath)
{
    if (!filepath) return NULL;
    if (lifecycle_is_store(filepath))
    {
        PTDBStoreReader *sr = lifecycle_store_reader_open(filepath);
        if (!sr) return NULL;
        PTDBReader *reader = (PTDBReader *)calloc(1, sizeof(PTDBReader));
        if (!reader)
        {
            lifecycle_store_reader_close(sr);
            return NULL;
        }
        reader->fd = -1;
        reader->store_reader = sr;
        return reader;
    }

    int fd = open(filepath, O_RDONLY);
    if (fd == -1)
    {
        log_sys("ptdb_reader_open: open");
        return NULL;
    }

    uint8_t raw_hdr[FILE_HEADER_SIZE];
    if (read(fd, raw_hdr, FILE_HEADER_SIZE) != (ssize_t)FILE_HEADER_SIZE)
    {
        log_sys("ptdb_reader_open: read header");
        close(fd);
        return NULL;
    }

    FileHeader header;
    deserialize_file_header(&header, raw_hdr);

    if (header.magic != PTDB_FILE_MAGIC)
    {
        log_errf("Invalid file magic in '%s'", filepath);
        close(fd);
        return NULL;
    }
    if (header.version != PTDB_VERSION)
    {
        log_errf("Unsupported version %u in '%s' (expected %u)", header.version, filepath, PTDB_VERSION);
        close(fd);
        return NULL;
    }
    if (header.dim < 2 || header.dim > PTDB_MAX_CHANNELS)
    {
        log_errf("Invalid dimension %u in '%s'", header.dim, filepath);
        close(fd);
        return NULL;
    }

    PTDBReader *reader = (PTDBReader *)calloc(1, sizeof(PTDBReader));
    if (!reader)
    {
        log_sys("ptdb_reader_open: malloc");
        close(fd);
        return NULL;
    }

    reader->fd = fd;
    reader->filepath = strdup(filepath);
    if (!reader->filepath)
    {
        log_sys("ptdb_reader_open: strdup filepath");
        free(reader);
        close(fd);
        return NULL;
    }
    reader->dim = header.dim;
    reader->time_unit = header.time_unit;
    reader->compression_mode = (uint8_t)(header.reserved & 0xFFU);
    if (reader->compression_mode != PTDB_COMPRESS_NONE &&
        reader->compression_mode != PTDB_COMPRESS_DOD)
    {
        log_errf("Unsupported compression mode %u in '%s'", reader->compression_mode, filepath);
        free(reader->filepath);
        free(reader);
        close(fd);
        return NULL;
    }
    reader->point_stride = ptdb_point_stride(reader->dim);
    reader->chunk_header_size = CHUNK_HEADER_SIZE;
    return reader;
}

uint8_t ptdb_reader_get_dim(const PTDBReader *reader)
{
    if (!reader) return 0;
    return reader->store_reader ? lifecycle_store_reader_get_dim(reader->store_reader) : reader->dim;
}

uint8_t ptdb_reader_get_time_unit(const PTDBReader *reader)
{
    if (!reader || reader->store_reader) return 0;
    return reader->time_unit;
}

uint8_t ptdb_reader_get_compression(const PTDBReader *reader)
{
    if (!reader || reader->store_reader) return 0;
    return reader->compression_mode;
}

int ptdb_reader_stats(PTDBReader *reader, PTDBStats *stats_out)
{
    if (!reader || !stats_out || reader->store_reader || reader->fd == -1) return PTDB_ERR_IO;

    memset(stats_out, 0, sizeof(*stats_out));
    stats_out->dim = reader->dim;
    stats_out->time_unit = reader->time_unit;
    stats_out->compression_mode = reader->compression_mode;

    off_t saved_pos = lseek(reader->fd, 0, SEEK_CUR);
    off_t file_end = lseek(reader->fd, 0, SEEK_END);
    if (file_end < (off_t)FILE_HEADER_SIZE)
    {
        if (saved_pos != -1) lseek(reader->fd, saved_pos, SEEK_SET);
        return PTDB_ERR_IO;
    }
    stats_out->file_bytes = (uint64_t)file_end;

    if (lseek(reader->fd, (off_t)FILE_HEADER_SIZE, SEEK_SET) == -1)
    {
        if (saved_pos != -1) lseek(reader->fd, saved_pos, SEEK_SET);
        return PTDB_ERR_IO;
    }

    uint8_t hdr_buf[CHUNK_HEADER_SIZE];
    ChunkHeader ch;
    int status = PTDB_OK;

    while (1)
    {
        ssize_t n = read(reader->fd, hdr_buf, CHUNK_HEADER_SIZE);
        if (n == 0) break;
        if (n != (ssize_t)CHUNK_HEADER_SIZE)
        {
            status = PTDB_ERR_IO;
            break;
        }

        deserialize_chunk_header(&ch, hdr_buf);
        if (ch.magic != PTDB_CHUNK_MAGIC)
        {
            status = PTDB_ERR_IO;
            break;
        }

        if (stats_out->chunk_count == 0)
        {
            stats_out->min_time = ch.start_time;
            stats_out->max_time = ch.end_time;
            stats_out->min_x = ch.min_x;
            stats_out->max_x = ch.max_x;
            stats_out->min_y = ch.min_y;
            stats_out->max_y = ch.max_y;
            stats_out->min_z = ch.min_z;
            stats_out->max_z = ch.max_z;
        }
        else
        {
            if (ch.start_time < stats_out->min_time) stats_out->min_time = ch.start_time;
            if (ch.end_time > stats_out->max_time) stats_out->max_time = ch.end_time;
            if (ch.min_x < stats_out->min_x) stats_out->min_x = ch.min_x;
            if (ch.max_x > stats_out->max_x) stats_out->max_x = ch.max_x;
            if (ch.min_y < stats_out->min_y) stats_out->min_y = ch.min_y;
            if (ch.max_y > stats_out->max_y) stats_out->max_y = ch.max_y;
            if (ch.min_z < stats_out->min_z) stats_out->min_z = ch.min_z;
            if (ch.max_z > stats_out->max_z) stats_out->max_z = ch.max_z;
        }

        stats_out->chunk_count++;
        stats_out->point_count += ch.count;

        if (lseek(reader->fd, (off_t)ch.payload_size, SEEK_CUR) == -1)
        {
            status = PTDB_ERR_IO;
            break;
        }
    }

    if (saved_pos != -1) lseek(reader->fd, saved_pos, SEEK_SET);
    return status;
}

int ptdb_reader_verify(PTDBReader *reader)
{
    if (!reader || reader->store_reader || reader->fd == -1) return PTDB_ERR_IO;

    off_t saved_pos = lseek(reader->fd, 0, SEEK_CUR);
    if (lseek(reader->fd, (off_t)FILE_HEADER_SIZE, SEEK_SET) == -1)
    {
        if (saved_pos != -1) lseek(reader->fd, saved_pos, SEEK_SET);
        return PTDB_ERR_IO;
    }

    uint8_t hdr_buf[CHUNK_HEADER_SIZE];
    ChunkHeader ch;
    uint8_t *payload_buf = NULL;
    size_t payload_cap = 0;
    int status = PTDB_OK;

    while (1)
    {
        ssize_t n = read(reader->fd, hdr_buf, CHUNK_HEADER_SIZE);
        if (n == 0) break;
        if (n != (ssize_t)CHUNK_HEADER_SIZE)
        {
            status = PTDB_ERR_IO;
            break;
        }

        deserialize_chunk_header(&ch, hdr_buf);
        if (ch.magic != PTDB_CHUNK_MAGIC)
        {
            status = PTDB_ERR_IO;
            break;
        }

        if (ch.payload_size > payload_cap)
        {
            uint8_t *nb = (uint8_t *)realloc(payload_buf, ch.payload_size);
            if (!nb)
            {
                status = PTDB_ERR_IO;
                break;
            }
            payload_buf = nb;
            payload_cap = ch.payload_size;
        }

        if (read(reader->fd, payload_buf, ch.payload_size) != (ssize_t)ch.payload_size)
        {
            status = PTDB_ERR_IO;
            break;
        }

        uint32_t crc = crc32_update(PTDB_CRC32_INIT, hdr_buf, CHUNK_HEADER_SIZE - 4);
        crc = crc32_update(crc, payload_buf, ch.payload_size);
        if ((crc ^ PTDB_CRC32_FINAL_XOR) != ch.checksum)
        {
            status = PTDB_ERR_CHECKSUM;
            break;
        }
    }

    free(payload_buf);
    if (saved_pos != -1) lseek(reader->fd, saved_pos, SEEK_SET);
    return status;
}

int ptdb_reader_next_chunk(PTDBReader *reader, void *header_out, void **points_out, uint32_t *count_out)
{
    if (!reader || reader->store_reader) return PTDB_ERR_IO;

    uint8_t header_buf[CHUNK_HEADER_SIZE];
    ssize_t h_read = read(reader->fd, header_buf, CHUNK_HEADER_SIZE);
    if (h_read == 0) return 0;
    if (h_read != (ssize_t)CHUNK_HEADER_SIZE)
    {
        log_errf("Truncated chunk header read (%zd / %zu bytes)",
                 h_read, CHUNK_HEADER_SIZE);
        return PTDB_ERR_IO;
    }

    ChunkHeader ch;
    deserialize_chunk_header(&ch, header_buf);
    if (ch.magic != PTDB_CHUNK_MAGIC)
    {
        log_errf("Corrupted chunk magic: 0x%04X (expected 0x%04X)", ch.magic, PTDB_CHUNK_MAGIC);
        return PTDB_ERR_IO;
    }

    uint16_t count = ch.count;
    int64_t start_time = ch.start_time;
    uint32_t payload_size = ch.payload_size;
    uint32_t expected_checksum = ch.checksum;
    if (header_out) memcpy(header_out, &ch, sizeof(ChunkHeader));

    size_t decoded_bytes = (size_t)count * reader->point_stride;
    if (decoded_bytes > reader->points_buffer_capacity)
    {
        void *new_buf = realloc(reader->points_buffer, decoded_bytes);
        if (!new_buf)
        {
            log_sys("ptdb_reader_next_chunk: realloc");
            return PTDB_ERR_IO;
        }
        reader->points_buffer = new_buf;
        reader->points_buffer_capacity = decoded_bytes;
    }

    if (reader->compression_mode == PTDB_COMPRESS_NONE)
    {
        if (payload_size != (uint32_t)decoded_bytes)
        {
            log_errf("Invalid chunk payload size %u (expected %zu)", payload_size, decoded_bytes);
            return PTDB_ERR_IO;
        }
        ssize_t p_read = read(reader->fd, reader->points_buffer, payload_size);
        if (p_read != (ssize_t)payload_size)
        {
            log_errf("Truncated chunk payload (%zd / %u bytes)", p_read, payload_size);
            return PTDB_ERR_IO;
        }
        uint32_t crc = crc32_update(PTDB_CRC32_INIT, header_buf, reader->chunk_header_size - 4);
        crc = crc32_update(crc, reader->points_buffer, payload_size);
        uint32_t computed_checksum = crc ^ PTDB_CRC32_FINAL_XOR;
        if (computed_checksum != expected_checksum)
        {
            log_errf("Checksum mismatch in chunk (expected 0x%08X, got 0x%08X)",
                     expected_checksum, computed_checksum);
            return PTDB_ERR_CHECKSUM;
        }
    }
    else
    {
        if (count == 0 || payload_size < codec_min_compressed_size(reader->dim) ||
            payload_size > codec_max_compressed_size(reader->dim, count))
        {
            log_errf("Invalid compressed chunk payload size %u", payload_size);
            return PTDB_ERR_IO;
        }
        if (payload_size > reader->comp_buffer_capacity)
        {
            uint8_t *new_cbuf = (uint8_t *)realloc(reader->comp_buffer, payload_size);
            if (!new_cbuf)
            {
                log_sys("ptdb_reader_next_chunk: realloc comp");
                return PTDB_ERR_IO;
            }
            reader->comp_buffer = new_cbuf;
            reader->comp_buffer_capacity = payload_size;
        }
        ssize_t p_read = read(reader->fd, reader->comp_buffer, payload_size);
        if (p_read != (ssize_t)payload_size)
        {
            log_errf("Truncated chunk payload (%zd / %u bytes)", p_read, payload_size);
            return PTDB_ERR_IO;
        }
        uint32_t crc = crc32_update(PTDB_CRC32_INIT, header_buf, reader->chunk_header_size - 4);
        crc = crc32_update(crc, reader->comp_buffer, payload_size);
        uint32_t computed_checksum = crc ^ PTDB_CRC32_FINAL_XOR;
        if (computed_checksum != expected_checksum)
        {
            log_errf("Checksum mismatch in chunk (expected 0x%08X, got 0x%08X)",
                     expected_checksum, computed_checksum);
            return PTDB_ERR_CHECKSUM;
        }
        if (codec_decompress_chunk(reader->dim, count, start_time,
                                   reader->comp_buffer, payload_size,
                                   (uint8_t *)reader->points_buffer, reader->point_stride) != 0)
        {
            log_err("Failed to decompress chunk payload");
            return PTDB_ERR_IO;
        }
    }

    if (points_out) *points_out = reader->points_buffer;
    if (count_out) *count_out = count;
    return 1;
}

void ptdb_get_point_2d(const void *points, uint32_t index, Point2D *out)
{
    if (!points || !out) return;
    memset(out, 0, sizeof(Point2D));
    const uint8_t *ptr = (const uint8_t *)points + (index * sizeof(Point2D));
    out->timestamp = (int64_t)get_le64(ptr + 0);
    out->x = get_le_float(ptr + 8);
    out->y = get_le_float(ptr + 12);
}

void ptdb_get_point_3d(const void *points, uint32_t index, Point3D *out)
{
    if (!points || !out) return;
    memset(out, 0, sizeof(Point3D));
    const uint8_t *ptr = (const uint8_t *)points + (index * sizeof(Point3D));
    out->timestamp = (int64_t)get_le64(ptr + 0);
    out->x = get_le_float(ptr + 8);
    out->y = get_le_float(ptr + 12);
    out->z = get_le_float(ptr + 16);
}

void ptdb_get_point_nd(const void *points, uint32_t index, uint8_t dim, int64_t *timestamp_out, float *values_out)
{
    if (!points || !timestamp_out || !values_out || dim < 2 || dim > PTDB_MAX_CHANNELS) return;
    size_t stride = ptdb_point_stride(dim);
    const uint8_t *ptr = (const uint8_t *)points + ((size_t)index * stride);
    *timestamp_out = (int64_t)get_le64(ptr + 0);
    for (uint8_t axis = 0; axis < dim; axis++)
    {
        values_out[axis] = get_le_float(ptr + 8 + ((size_t)axis * 4));
    }
}

void ptdb_reader_close(PTDBReader *reader)
{
    if (!reader) return;
    if (reader->store_reader)
    {
        lifecycle_store_reader_close(reader->store_reader);
        reader->store_reader = NULL;
        free(reader);
        return;
    }

    free(reader->idx_entries);
    reader->idx_entries = NULL;
    reader->idx_count = 0;
    reader->idx_loaded = false;

    if (reader->sidx_loaded)
    {
        spatial_index_free(&reader->sidx);
        reader->sidx_loaded = false;
    }

    free(reader->filepath);
    reader->filepath = NULL;
    free(reader->comp_buffer);
    reader->comp_buffer = NULL;
    free(reader->points_buffer);
    reader->points_buffer = NULL;

    if (reader->fd != -1)
    {
        close(reader->fd);
        reader->fd = -1;
    }
    free(reader);
}

typedef struct {
    uint8_t dim;
    int64_t min_time, max_time;
    float min_x, max_x;
    float min_y, max_y;
    float min_z, max_z;
    ptdb_point_2d_callback cb2;
    ptdb_point_3d_callback cb3;
    ptdb_point_nd_callback cbn;
    void *user_data;
} QueryFilter;

typedef struct {
    uint16_t count;
    int64_t start_time, end_time;
    float min_x, max_x;
    float min_y, max_y;
    float min_z, max_z;
    uint32_t payload_size;
    uint32_t checksum;
} ChunkMeta;

static bool ensure_reader_buffer(void **buf, size_t *cap, uint32_t needed)
{
    if (needed <= *cap) return true;
    void *new_buf = realloc(*buf, needed);
    if (!new_buf) return false;
    *buf = new_buf;
    *cap = needed;
    return true;
}

static bool refresh_spatial_index(PTDBReader *reader)
{
    char sidx_path[1024];
    if (!reader->filepath ||
        snprintf(sidx_path, sizeof(sidx_path), "%s.sidx", reader->filepath) >= (int)sizeof(sidx_path))
    {
        return false;
    }

    struct stat st;
    if (stat(sidx_path, &st) != 0)
    {
        if (reader->sidx_loaded)
        {
            spatial_index_free(&reader->sidx);
            reader->sidx_loaded = false;
        }
        return false;
    }

    if (reader->sidx_loaded &&
        st.st_size == reader->sidx_stat_size &&
        st.st_mtime == reader->sidx_stat_mtime &&
        st.st_ino == reader->sidx_stat_ino)
    {
        return true;
    }

    if (reader->sidx_loaded)
    {
        spatial_index_free(&reader->sidx);
        reader->sidx_loaded = false;
    }

    if (spatial_index_load(reader->filepath, &reader->sidx) != 0) return false;

    reader->sidx_loaded = true;
    reader->sidx_stat_size = st.st_size;
    reader->sidx_stat_mtime = st.st_mtime;
    reader->sidx_stat_ino = st.st_ino;
    return true;
}

static bool refresh_time_index(PTDBReader *reader)
{
    char idx_path[1024];
    if (!reader->filepath ||
        snprintf(idx_path, sizeof(idx_path), "%s.idx", reader->filepath) >= (int)sizeof(idx_path))
    {
        return false;
    }

    struct stat st;
    if (stat(idx_path, &st) != 0)
    {
        free(reader->idx_entries);
        reader->idx_entries = NULL;
        reader->idx_count = 0;
        reader->idx_loaded = false;
        return false;
    }

    if (reader->idx_loaded &&
        st.st_size == reader->idx_stat_size &&
        st.st_mtime == reader->idx_stat_mtime &&
        st.st_ino == reader->idx_stat_ino)
    {
        return true;
    }

    free(reader->idx_entries);
    reader->idx_entries = NULL;
    reader->idx_count = 0;
    reader->idx_loaded = false;

    if (index_load(reader->filepath, &reader->idx_entries, &reader->idx_count) != 0) return false;

    reader->idx_loaded = true;
    reader->idx_stat_size = st.st_size;
    reader->idx_stat_mtime = st.st_mtime;
    reader->idx_stat_ino = st.st_ino;
    return true;
}

static bool read_chunk_meta(int fd, uint8_t *hdr_buf, size_t hdr_size, ChunkMeta *m)
{
    if (read(fd, hdr_buf, hdr_size) != (ssize_t)hdr_size) return false;

    ChunkHeader ch;
    deserialize_chunk_header(&ch, hdr_buf);
    m->count = ch.count;
    m->start_time = ch.start_time;
    m->end_time = ch.end_time;
    m->min_x = ch.min_x; m->max_x = ch.max_x;
    m->min_y = ch.min_y; m->max_y = ch.max_y;
    m->min_z = ch.min_z; m->max_z = ch.max_z;
    m->payload_size = ch.payload_size;
    m->checksum = ch.checksum;

    return ch.magic == PTDB_CHUNK_MAGIC;
}

static bool chunk_overlaps_query(const ChunkMeta *m, const QueryFilter *q)
{
    bool time_ok = (m->end_time >= q->min_time && m->start_time <= q->max_time);
    bool xy_ok = (m->max_x >= q->min_x && m->min_x <= q->max_x &&
                  m->max_y >= q->min_y && m->min_y <= q->max_y);
    bool z_ok = (q->dim == 2) || (m->max_z >= q->min_z && m->min_z <= q->max_z);
    return time_ok && xy_ok && z_ok;
}

static uint64_t emit_matching_points(const uint8_t *payload, uint16_t count, const QueryFilter *q)
{
    uint64_t matched = 0;

    if (q->cbn)
    {
        float vals[PTDB_MAX_CHANNELS];
        for (uint32_t i = 0; i < count; i++)
        {
            int64_t ts = 0;
            ptdb_get_point_nd(payload, i, q->dim, &ts, vals);
            bool in_range = ts >= q->min_time && ts <= q->max_time &&
                            vals[0] >= q->min_x && vals[0] <= q->max_x &&
                            vals[1] >= q->min_y && vals[1] <= q->max_y &&
                            (q->dim == 2 || (vals[2] >= q->min_z && vals[2] <= q->max_z));
            if (in_range)
            {
                q->cbn(ts, vals, q->dim, q->user_data);
                matched++;
            }
        }
        return matched;
    }

    if (q->dim == 2)
    {
        for (uint32_t i = 0; i < count; i++)
        {
            Point2D pt;
            ptdb_get_point_2d(payload, i, &pt);
            bool in_range = pt.timestamp >= q->min_time && pt.timestamp <= q->max_time &&
                            pt.x >= q->min_x && pt.x <= q->max_x &&
                            pt.y >= q->min_y && pt.y <= q->max_y;
            if (in_range)
            {
                q->cb2(&pt, q->user_data);
                matched++;
            }
        }
        return matched;
    }

    for (uint32_t i = 0; i < count; i++)
    {
        Point3D pt;
        ptdb_get_point_3d(payload, i, &pt);
        bool in_range = pt.timestamp >= q->min_time && pt.timestamp <= q->max_time &&
                        pt.x >= q->min_x && pt.x <= q->max_x &&
                        pt.y >= q->min_y && pt.y <= q->max_y &&
                        pt.z >= q->min_z && pt.z <= q->max_z;
        if (in_range)
        {
            q->cb3(&pt, q->user_data);
            matched++;
        }
    }
    return matched;
}

static bool process_chunk_payload(PTDBReader *reader, const QueryFilter *q,
                                  const uint8_t *hdr_buf, const ChunkMeta *m,
                                  uint64_t *matched_points)
{
    uint32_t decoded_bytes = (uint32_t)m->count * (uint32_t)reader->point_stride;
    if (!ensure_reader_buffer(&reader->points_buffer, &reader->points_buffer_capacity, decoded_bytes))
    {
        return false;
    }

    if (reader->compression_mode == PTDB_COMPRESS_NONE)
    {
        if (m->payload_size != decoded_bytes) return false;
        if (read(reader->fd, reader->points_buffer, m->payload_size) != (ssize_t)m->payload_size) return false;

        uint32_t crc = crc32_update(PTDB_CRC32_INIT, hdr_buf, reader->chunk_header_size - 4);
        crc = crc32_update(crc, reader->points_buffer, m->payload_size);
        if ((crc ^ PTDB_CRC32_FINAL_XOR) != m->checksum) return false;
    }
    else
    {
        if (m->count == 0 || m->payload_size < codec_min_compressed_size(q->dim) ||
            m->payload_size > codec_max_compressed_size(q->dim, m->count)) return false;

        void *comp_void = reader->comp_buffer;
        if (!ensure_reader_buffer(&comp_void, &reader->comp_buffer_capacity, m->payload_size)) return false;
        reader->comp_buffer = (uint8_t *)comp_void;

        if (read(reader->fd, reader->comp_buffer, m->payload_size) != (ssize_t)m->payload_size) return false;

        uint32_t crc = crc32_update(PTDB_CRC32_INIT, hdr_buf, reader->chunk_header_size - 4);
        crc = crc32_update(crc, reader->comp_buffer, m->payload_size);
        if ((crc ^ PTDB_CRC32_FINAL_XOR) != m->checksum) return false;

        if (codec_decompress_chunk(q->dim, m->count, m->start_time,
                                   reader->comp_buffer, m->payload_size,
                                   (uint8_t *)reader->points_buffer, reader->point_stride) != 0)
        {
            return false;
        }
    }

    *matched_points += emit_matching_points((const uint8_t *)reader->points_buffer, m->count, q);
    return true;
}

static uint64_t query_range_common(PTDBReader *reader, const QueryFilter *q)
{
    if (!reader || reader->fd == -1 || reader->dim != q->dim) return 0;

    uint8_t hdr_buf[64];
    uint64_t matched_points = 0;
    ChunkMeta m;

    if (refresh_spatial_index(reader))
    {
        SpatialBox box = {
            .dim = q->dim,
            .min_x = q->min_x, .max_x = q->max_x,
            .min_y = q->min_y, .max_y = q->max_y,
            .min_z = q->min_z, .max_z = q->max_z
        };
        uint64_t *offsets = NULL;
        size_t offset_count = spatial_index_query(&reader->sidx, &box, &offsets);
        off_t tail_start = (off_t)reader->sidx.header.indexed_db_end;

        for (size_t i = 0; i < offset_count; i++)
        {
            if (lseek(reader->fd, (off_t)offsets[i], SEEK_SET) == -1) break;
            if (!read_chunk_meta(reader->fd, hdr_buf, reader->chunk_header_size, &m)) break;
            if (m.start_time > q->max_time) break;
            if (m.end_time < q->min_time) continue;

            if (!process_chunk_payload(reader, q, hdr_buf, &m, &matched_points)) break;
        }
        free(offsets);

        off_t file_end = lseek(reader->fd, 0, SEEK_END);
        if (file_end > tail_start && lseek(reader->fd, tail_start, SEEK_SET) != -1)
        {
            while (read_chunk_meta(reader->fd, hdr_buf, reader->chunk_header_size, &m))
            {
                if (m.start_time > q->max_time) break;
                if (!chunk_overlaps_query(&m, q))
                {
                    lseek(reader->fd, m.payload_size, SEEK_CUR);
                    continue;
                }
                if (!process_chunk_payload(reader, q, hdr_buf, &m, &matched_points)) break;
            }
        }

        return matched_points;
    }

    if (refresh_time_index(reader))
    {
        uint64_t start_off = index_find_offset(reader->idx_entries, reader->idx_count, q->min_time);
        if (start_off == UINT64_MAX) return 0;
        if (lseek(reader->fd, (off_t)start_off, SEEK_SET) == -1) return 0;
    }
    else
    {
        if (lseek(reader->fd, (off_t)FILE_HEADER_SIZE, SEEK_SET) == -1) return 0;
    }

    while (read_chunk_meta(reader->fd, hdr_buf, reader->chunk_header_size, &m))
    {
        if (m.start_time > q->max_time) break;

        if (!chunk_overlaps_query(&m, q))
        {
            lseek(reader->fd, m.payload_size, SEEK_CUR);
            continue;
        }

        if (!process_chunk_payload(reader, q, hdr_buf, &m, &matched_points)) break;
    }

    return matched_points;
}

uint64_t ptdb_query_range_2d(PTDBReader *reader, const PTDBQueryRange2D *range, ptdb_point_2d_callback callback, void *user_data)
{
    if (!reader || !range || !callback) return 0;
    if (reader->store_reader) return lifecycle_store_query_2d(reader->store_reader, range, callback, user_data);

    QueryFilter q = {
        .dim = 2,
        .min_time = range->min_time, .max_time = range->max_time,
        .min_x = range->min_x, .max_x = range->max_x,
        .min_y = range->min_y, .max_y = range->max_y,
        .cb2 = callback, .user_data = user_data
    };
    return query_range_common(reader, &q);
}

uint64_t ptdb_query_range_3d(PTDBReader *reader, const PTDBQueryRange3D *range, ptdb_point_3d_callback callback, void *user_data)
{
    if (!reader || !range || !callback) return 0;
    if (reader->store_reader) return lifecycle_store_query_3d(reader->store_reader, range, callback, user_data);

    QueryFilter q = {
        .dim = 3,
        .min_time = range->min_time, .max_time = range->max_time,
        .min_x = range->min_x, .max_x = range->max_x,
        .min_y = range->min_y, .max_y = range->max_y,
        .min_z = range->min_z, .max_z = range->max_z,
        .cb3 = callback, .user_data = user_data
    };
    return query_range_common(reader, &q);
}

uint64_t ptdb_query_range_nd(PTDBReader *reader, const PTDBQueryRange3D *range, ptdb_point_nd_callback callback, void *user_data)
{
    if (!reader || !range || !callback) return 0;
    if (reader->store_reader) return lifecycle_store_query_nd(reader->store_reader, range, callback, user_data);

    QueryFilter q = {
        .dim = reader->dim,
        .min_time = range->min_time, .max_time = range->max_time,
        .min_x = range->min_x, .max_x = range->max_x,
        .min_y = range->min_y, .max_y = range->max_y,
        .min_z = range->min_z, .max_z = range->max_z,
        .cbn = callback, .user_data = user_data
    };
    return query_range_common(reader, &q);
}

typedef struct {
    Point2D *out;
    uint64_t count;
    uint64_t max_points;
} QueryBuffer2DCtx;

typedef struct {
    Point3D *out;
    uint64_t count;
    uint64_t max_points;
} QueryBuffer3DCtx;

static void query_buffer_2d_cb(const Point2D *point, void *user_data)
{
    QueryBuffer2DCtx *ctx = (QueryBuffer2DCtx *)user_data;
    if (ctx->count < ctx->max_points)
    {
        ctx->out[ctx->count++] = *point;
    }
}

static void query_buffer_3d_cb(const Point3D *point, void *user_data)
{
    QueryBuffer3DCtx *ctx = (QueryBuffer3DCtx *)user_data;
    if (ctx->count < ctx->max_points)
    {
        ctx->out[ctx->count++] = *point;
    }
}

uint64_t ptdb_query_buffer_2d(PTDBReader *reader, const PTDBQueryRange2D *range, Point2D *out_points, uint64_t max_points)
{
    if (!reader || !range || !out_points || max_points == 0) return 0;
    QueryBuffer2DCtx ctx = {
        .out = out_points,
        .count = 0,
        .max_points = max_points
    };
    ptdb_query_range_2d(reader, range, query_buffer_2d_cb, &ctx);
    return ctx.count;
}

uint64_t ptdb_query_buffer_3d(PTDBReader *reader, const PTDBQueryRange3D *range, Point3D *out_points, uint64_t max_points)
{
    if (!reader || !range || !out_points || max_points == 0) return 0;
    QueryBuffer3DCtx ctx = {
        .out = out_points,
        .count = 0,
        .max_points = max_points
    };
    ptdb_query_range_3d(reader, range, query_buffer_3d_cb, &ctx);
    return ctx.count;
}
