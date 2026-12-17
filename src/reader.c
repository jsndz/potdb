
#include "format.h"
#include "index.h"
#include "codec.h"
#include "error.h"
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

struct ptdb_reader {
    int fd;
    uint8_t dim;
    uint8_t time_unit;
    uint8_t compression_mode;
    size_t point_stride;
    size_t chunk_header_size;
    void *points_buffer;
    size_t points_buffer_capacity;
    uint8_t *comp_buffer;
    size_t comp_buffer_capacity;
};

PTDBReader *ptdb_reader_open(const char *filepath)
{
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
    if (header.dim != 2 && header.dim != 3)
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
    reader->dim = header.dim;
    reader->time_unit = header.time_unit;
    reader->compression_mode = (uint8_t)(header.reserved & 0xFFU);
    if (reader->compression_mode != PTDB_COMPRESS_NONE &&
        reader->compression_mode != PTDB_COMPRESS_DOD)
    {
        log_errf("Unsupported compression mode %u in '%s'", reader->compression_mode, filepath);
        free(reader);
        close(fd);
        return NULL;
    }
    reader->point_stride = (reader->dim == 2) ? sizeof(Point2D) : sizeof(Point3D);
    reader->chunk_header_size = (reader->dim == 2) ? sizeof(ChunkHeader2D) : sizeof(ChunkHeader3D);
    return reader;
}

uint8_t ptdb_reader_get_dim(const PTDBReader *reader)
{
    return reader ? reader->dim : 0;
}

int ptdb_reader_next_chunk(PTDBReader *reader, void *header_out, void **points_out, uint32_t *count_out)
{
    if (!reader) return PTDB_ERR_IO;

    uint8_t header_buf[64];
    ssize_t h_read = read(reader->fd, header_buf, reader->chunk_header_size);
    if (h_read == 0) return 0;
    if (h_read != (ssize_t)reader->chunk_header_size)
    {
        log_errf("Truncated chunk header read (%zd / %zu bytes)",
                 h_read, reader->chunk_header_size);
        return PTDB_ERR_IO;
    }

    uint16_t magic = get_le16(header_buf + 0);
    if (magic != PTDB_CHUNK_MAGIC)
    {
        log_errf("Corrupted chunk magic: 0x%04X (expected 0x%04X)", magic, PTDB_CHUNK_MAGIC);
        return PTDB_ERR_IO;
    }

    uint16_t count;
    int64_t start_time;
    uint32_t payload_size;
    uint32_t expected_checksum;

    if (reader->dim == 2)
    {
        ChunkHeader2D ch;
        deserialize_chunk_header_2d(&ch, header_buf);
        count = ch.count;
        start_time = ch.start_time;
        payload_size = ch.payload_size;
        expected_checksum = ch.checksum;
        if (header_out) memcpy(header_out, &ch, sizeof(ChunkHeader2D));
    }
    else
    {
        ChunkHeader3D ch;
        deserialize_chunk_header_3d(&ch, header_buf);
        count = ch.count;
        start_time = ch.start_time;
        payload_size = ch.payload_size;
        expected_checksum = ch.checksum;
        if (header_out) memcpy(header_out, &ch, sizeof(ChunkHeader3D));
    }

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
        uint32_t coord_bytes = (reader->dim == 2) ? 8U : 12U;
        if (count == 0 || payload_size < 4U + ((uint32_t)count * coord_bytes) ||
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

void ptdb_reader_close(PTDBReader *reader)
{
    if (!reader) return;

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

static int open_query_file(const char *filepath, uint8_t expected_dim, uint8_t *comp_mode_out)
{
    int fd = open(filepath, O_RDONLY);
    if (fd == -1) return -1;

    uint8_t raw_hdr[FILE_HEADER_SIZE];
    if (read(fd, raw_hdr, FILE_HEADER_SIZE) != (ssize_t)FILE_HEADER_SIZE)
    {
        close(fd);
        return -1;
    }

    FileHeader fh;
    deserialize_file_header(&fh, raw_hdr);
    uint8_t comp_mode = (uint8_t)(fh.reserved & 0xFFU);
    if (fh.magic != PTDB_FILE_MAGIC || fh.dim != expected_dim ||
        (comp_mode != PTDB_COMPRESS_NONE && comp_mode != PTDB_COMPRESS_DOD))
    {
        close(fd);
        return -1;
    }
    *comp_mode_out = comp_mode;
    return fd;
}

static bool read_chunk_meta(int fd, uint8_t dim, uint8_t *hdr_buf, size_t hdr_size, ChunkMeta *m)
{
    if (read(fd, hdr_buf, hdr_size) != (ssize_t)hdr_size) return false;

    uint16_t magic = 0;
    if (dim == 2)
    {
        ChunkHeader2D ch;
        deserialize_chunk_header_2d(&ch, hdr_buf);
        magic = ch.magic;
        m->count = ch.count;
        m->start_time = ch.start_time;
        m->end_time = ch.end_time;
        m->min_x = ch.min_x; m->max_x = ch.max_x;
        m->min_y = ch.min_y; m->max_y = ch.max_y;
        m->min_z = 0.0f;     m->max_z = 0.0f;
        m->payload_size = ch.payload_size;
        m->checksum = ch.checksum;
    }
    else
    {
        ChunkHeader3D ch;
        deserialize_chunk_header_3d(&ch, hdr_buf);
        magic = ch.magic;
        m->count = ch.count;
        m->start_time = ch.start_time;
        m->end_time = ch.end_time;
        m->min_x = ch.min_x; m->max_x = ch.max_x;
        m->min_y = ch.min_y; m->max_y = ch.max_y;
        m->min_z = ch.min_z; m->max_z = ch.max_z;
        m->payload_size = ch.payload_size;
        m->checksum = ch.checksum;
    }

    return magic == PTDB_CHUNK_MAGIC;
}

static bool chunk_overlaps_query(const ChunkMeta *m, const QueryFilter *q)
{
    bool time_ok = (m->end_time >= q->min_time && m->start_time <= q->max_time);
    bool xy_ok = (m->max_x >= q->min_x && m->min_x <= q->max_x &&
                  m->max_y >= q->min_y && m->min_y <= q->max_y);
    bool z_ok = (q->dim == 2) || (m->max_z >= q->min_z && m->min_z <= q->max_z);
    return time_ok && xy_ok && z_ok;
}

static bool ensure_payload_buffer(uint8_t **buf, size_t *cap, uint32_t needed)
{
    if (needed <= *cap) return true;
    uint8_t *new_buf = (uint8_t *)realloc(*buf, needed);
    if (!new_buf) return false;
    *buf = new_buf;
    *cap = needed;
    return true;
}

static uint64_t emit_matching_points(const uint8_t *payload, uint16_t count, const QueryFilter *q)
{
    uint64_t matched = 0;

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

static uint64_t query_range_common(const char *filepath, const QueryFilter *q)
{
    uint8_t comp_mode = PTDB_COMPRESS_NONE;
    int fd = open_query_file(filepath, q->dim, &comp_mode);
    if (fd == -1) return 0;

    IndexEntry *idx_entries = NULL;
    size_t idx_count = 0;
    if (index_load(filepath, &idx_entries, &idx_count) == 0)
    {
        uint64_t start_off = index_find_offset(idx_entries, idx_count, q->min_time);
        free(idx_entries);
        if (start_off == UINT64_MAX)
        {
            close(fd);
            return 0;
        }
        lseek(fd, (off_t)start_off, SEEK_SET);
    }

    const size_t hdr_size = (q->dim == 2) ? CHUNK_HEADER_2D_SIZE : CHUNK_HEADER_3D_SIZE;
    const size_t point_size = (q->dim == 2) ? sizeof(Point2D) : sizeof(Point3D);

    uint8_t hdr_buf[64];
    uint8_t *payload_buf = NULL;
    size_t payload_cap = 0;
    uint8_t *comp_buf = NULL;
    size_t comp_cap = 0;
    uint64_t matched_points = 0;

    ChunkMeta m;
    while (read_chunk_meta(fd, q->dim, hdr_buf, hdr_size, &m))
    {
        if (m.start_time > q->max_time) break;

        if (!chunk_overlaps_query(&m, q))
        {
            lseek(fd, m.payload_size, SEEK_CUR);
            continue;
        }

        uint32_t decoded_bytes = (uint32_t)m.count * (uint32_t)point_size;
        if (!ensure_payload_buffer(&payload_buf, &payload_cap, decoded_bytes)) break;

        if (comp_mode == PTDB_COMPRESS_NONE)
        {
            if (m.payload_size != decoded_bytes) break;
            if (read(fd, payload_buf, m.payload_size) != (ssize_t)m.payload_size) break;

            uint32_t crc = crc32_update(PTDB_CRC32_INIT, hdr_buf, hdr_size - 4);
            crc = crc32_update(crc, payload_buf, m.payload_size);
            if ((crc ^ PTDB_CRC32_FINAL_XOR) != m.checksum) break;
        }
        else
        {
            uint32_t coord_bytes = (q->dim == 2) ? 8U : 12U;
            if (m.count == 0 || m.payload_size < 4U + ((uint32_t)m.count * coord_bytes) ||
                m.payload_size > codec_max_compressed_size(q->dim, m.count)) break;
            if (!ensure_payload_buffer(&comp_buf, &comp_cap, m.payload_size)) break;
            if (read(fd, comp_buf, m.payload_size) != (ssize_t)m.payload_size) break;

            uint32_t crc = crc32_update(PTDB_CRC32_INIT, hdr_buf, hdr_size - 4);
            crc = crc32_update(crc, comp_buf, m.payload_size);
            if ((crc ^ PTDB_CRC32_FINAL_XOR) != m.checksum) break;

            if (codec_decompress_chunk(q->dim, m.count, m.start_time,
                                       comp_buf, m.payload_size,
                                       payload_buf, point_size) != 0) break;
        }

        matched_points += emit_matching_points(payload_buf, m.count, q);
    }

    free(comp_buf);
    free(payload_buf);
    close(fd);
    return matched_points;
}

uint64_t ptdb_query_range_2d(const char *filepath, const PTDBQueryRange2D *range, ptdb_point_2d_callback callback, void *user_data)
{
    if (!filepath || !range || !callback) return 0;

    QueryFilter q = {
        .dim = 2,
        .min_time = range->min_time, .max_time = range->max_time,
        .min_x = range->min_x, .max_x = range->max_x,
        .min_y = range->min_y, .max_y = range->max_y,
        .cb2 = callback, .user_data = user_data
    };
    return query_range_common(filepath, &q);
}

uint64_t ptdb_query_range_3d(const char *filepath, const PTDBQueryRange3D *range, ptdb_point_3d_callback callback, void *user_data)
{
    if (!filepath || !range || !callback) return 0;

    QueryFilter q = {
        .dim = 3,
        .min_time = range->min_time, .max_time = range->max_time,
        .min_x = range->min_x, .max_x = range->max_x,
        .min_y = range->min_y, .max_y = range->max_y,
        .min_z = range->min_z, .max_z = range->max_z,
        .cb3 = callback, .user_data = user_data
    };
    return query_range_common(filepath, &q);
}
