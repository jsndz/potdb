#include "writer.h"
#include "serialize.h"
#include "crc32.h"
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/file.h>
#include <errno.h>

struct PTDB {
    int fd;
    uint8_t dim;
    uint8_t time_unit;
    size_t point_stride;
    size_t chunk_header_size;
    PTDBConfig config;

    uint8_t *buffer;
    uint32_t buffered_count;
    int64_t first_point_timestamp;
    int64_t last_timestamp;
    bool has_first_point;

    float min_x, max_x;
    float min_y, max_y;
    float min_z, max_z;

    uint32_t flushes_since_sync;
};

static ssize_t ptdb_write_all(int fd, const void *buf, size_t count)
{
    const uint8_t *ptr = (const uint8_t *)buf;
    size_t total_written = 0;
    while (total_written < count)
    {
        ssize_t written = write(fd, ptr + total_written, count - total_written);
        if (written < 0)
        {
            if (errno == EINTR)
            {
                continue;
            }
            return -1;
        }
        if (written == 0)
        {
            return -1;
        }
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
        if (dir_len >= sizeof(dir_buf))
        {
            return;
        }
        memcpy(dir_buf, filepath, dir_len);
        dir_buf[dir_len] = '\0';
    }

    int dir_fd = open(dir_buf, O_RDONLY | O_DIRECTORY);
    if (dir_fd != -1)
    {
        fsync(dir_fd);
        close(dir_fd);
    }
}

int ptdb_init(const char *filepath, uint8_t dim, uint8_t time_unit)
{
    if (dim != 2 && dim != 3)
    {
        fprintf(stderr, "Error: Invalid dimension %u (must be 2 or 3)\n", dim);
        return -1;
    }

    if (time_unit == 0)
    {
        time_unit = PTDB_TIME_UNIT_MS;
    }

    int fd = open(filepath, O_RDWR | O_CREAT, S_IWUSR | S_IRUSR);
    if (fd == -1)
    {
        perror("ptdb_init: open");
        return -1;
    }

    off_t file_length = lseek(fd, 0, SEEK_END);
    if (file_length == -1)
    {
        perror("ptdb_init: lseek");
        close(fd);
        return -1;
    }

    if (file_length > 0)
    {
        fprintf(stderr, "Error: Database '%s' is already initialized (size = %ld)\n",
                filepath, (long)file_length);
        close(fd);
        return -1;
    }

    FileHeader header;
    memset(&header, 0, sizeof(FileHeader));
    header.magic = PTDB_FILE_MAGIC;
    header.version = PTDB_VERSION;
    header.dim = dim;
    header.time_unit = time_unit;
    header.reserved = 0;

    uint8_t raw_hdr[FILE_HEADER_SIZE];
    serialize_file_header(raw_hdr, &header);

    ssize_t bytes_written = ptdb_write_all(fd, raw_hdr, FILE_HEADER_SIZE);
    if (bytes_written != (ssize_t)FILE_HEADER_SIZE)
    {
        perror("ptdb_init: write header");
        close(fd);
        return -1;
    }

    if (fsync(fd) == -1)
    {
        perror("ptdb_init: fsync");
        close(fd);
        return -1;
    }

    sync_parent_directory(filepath);

    close(fd);
    return 0;
}

PTDB *ptdb_open(const char *filepath, const PTDBConfig *config)
{
    int fd = open(filepath, O_RDWR, S_IWUSR | S_IRUSR);
    if (fd == -1)
    {
        perror("ptdb_open: open");
        return NULL;
    }

    if (flock(fd, LOCK_EX | LOCK_NB) == -1)
    {
        if (errno == EWOULDBLOCK || errno == EAGAIN)
        {
            fprintf(stderr, "Error: Database '%s' is already locked by another writer.\n", filepath);
        }
        else
        {
            perror("ptdb_open: flock");
        }
        close(fd);
        return NULL;
    }

    off_t file_length = lseek(fd, 0, SEEK_END);
    if (file_length == -1)
    {
        perror("ptdb_open: lseek");
        close(fd);
        return NULL;
    }

    if (file_length == 0)
    {
        fprintf(stderr, "Error: Database '%s' is uninitialised.\n", filepath);
        close(fd);
        return NULL;
    }

    if (file_length < (off_t)FILE_HEADER_SIZE)
    {
        fprintf(stderr, "Error: Database '%s' is smaller than header size.\n", filepath);
        close(fd);
        return NULL;
    }

    if (lseek(fd, 0, SEEK_SET) == -1)
    {
        perror("ptdb_open: lseek to start");
        close(fd);
        return NULL;
    }

    uint8_t raw_hdr[FILE_HEADER_SIZE];
    ssize_t bytes_read = read(fd, raw_hdr, FILE_HEADER_SIZE);
    if (bytes_read != (ssize_t)FILE_HEADER_SIZE)
    {
        perror("ptdb_open: read header");
        close(fd);
        return NULL;
    }

    FileHeader header;
    deserialize_file_header(&header, raw_hdr);

    if (header.magic != PTDB_FILE_MAGIC)
    {
        fprintf(stderr, "Error: Invalid file magic 0x%08X (expected 0x%08X)\n",
                header.magic, PTDB_FILE_MAGIC);
        close(fd);
        return NULL;
    }

    if (header.version != PTDB_VERSION)
    {
        fprintf(stderr, "Error: Unsupported version %u (expected %u)\n",
                header.version, PTDB_VERSION);
        close(fd);
        return NULL;
    }

    if (header.dim != 2 && header.dim != 3)
    {
        fprintf(stderr, "Error: Invalid dimension in header: %u\n", header.dim);
        close(fd);
        return NULL;
    }

    PTDB *db = (PTDB *)calloc(1, sizeof(PTDB));
    if (!db)
    {
        perror("ptdb_open: malloc PTDB");
        close(fd);
        return NULL;
    }

    db->fd = fd;
    db->dim = header.dim;
    db->time_unit = header.time_unit;
    db->point_stride = (db->dim == 2) ? sizeof(Point2D) : sizeof(Point3D);
    db->chunk_header_size = (db->dim == 2) ? sizeof(ChunkHeader2D) : sizeof(ChunkHeader3D);

    db->config.max_points = (config && config->max_points > 0) ? config->max_points : PTDB_DEFAULT_MAX_POINTS;
    if (db->config.max_points > 65535)
    {
        db->config.max_points = 65535;
    }
    db->config.max_time_window_ms = (config && config->max_time_window_ms > 0) ? config->max_time_window_ms : PTDB_DEFAULT_MAX_TIME_WINDOW_MS;
    db->config.sync_mode = config ? config->sync_mode : PTDB_DEFAULT_SYNC_MODE;
    if (db->config.sync_mode != PTDB_SYNC_ALWAYS &&
        db->config.sync_mode != PTDB_SYNC_NONE &&
        db->config.sync_mode != PTDB_SYNC_PERIODIC)
    {
        db->config.sync_mode = PTDB_DEFAULT_SYNC_MODE;
    }
    db->config.sync_interval_flushes = (config && config->sync_interval_flushes > 0) ? config->sync_interval_flushes : PTDB_DEFAULT_SYNC_INTERVAL_FLUSHES;
    db->flushes_since_sync = 0;

    db->buffer = (uint8_t *)calloc(db->config.max_points, db->point_stride);
    if (!db->buffer)
    {
        perror("ptdb_open: calloc RAM buffer");
        free(db);
        close(fd);
        return NULL;
    }

    off_t last_valid_offset = (off_t)FILE_HEADER_SIZE;
    int64_t last_chunk_end_time = INT64_MIN;
    bool found_valid_chunk = false;

    if (lseek(fd, (off_t)FILE_HEADER_SIZE, SEEK_SET) == -1)
    {
        perror("ptdb_open: lseek to header end");
        free(db->buffer);
        free(db);
        close(fd);
        return NULL;
    }

    while (1)
    {
        off_t chunk_start = lseek(fd, 0, SEEK_CUR);
        if (chunk_start == -1)
        {
            break;
        }

        uint8_t hdr_buf[64];
        ssize_t h_read = read(fd, hdr_buf, db->chunk_header_size);
        if (h_read == 0)
        {
            break;
        }
        if (h_read != (ssize_t)db->chunk_header_size)
        {
            break;
        }

        uint16_t magic = get_le16(hdr_buf + 0);
        if (magic != PTDB_CHUNK_MAGIC)
        {
            break;
        }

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

        if (payload_size != (uint32_t)count * (uint32_t)db->point_stride)
        {
            break;
        }

        uint8_t *chk_buf = NULL;
        bool allocated = false;
        if (payload_size <= db->config.max_points * db->point_stride)
        {
            chk_buf = db->buffer;
        }
        else
        {
            chk_buf = (uint8_t *)calloc(1, payload_size);
            if (!chk_buf)
            {
                break;
            }
            allocated = true;
        }

        ssize_t p_read = read(fd, chk_buf, payload_size);
        if (p_read != (ssize_t)payload_size)
        {
            if (allocated)
            {
                free(chk_buf);
            }
            break;
        }

        uint32_t crc = ptdb_crc32_update(0xFFFFFFFF, hdr_buf, db->chunk_header_size - 4);
        crc = ptdb_crc32_update(crc, chk_buf, payload_size);
        uint32_t computed_crc = crc ^ 0xFFFFFFFF;
        if (allocated)
        {
            free(chk_buf);
        }

        if (computed_crc != checksum)
        {
            break;
        }

        last_valid_offset = chunk_start + (off_t)db->chunk_header_size + (off_t)payload_size;
        last_chunk_end_time = end_time;
        found_valid_chunk = true;
    }

    if (file_length > last_valid_offset)
    {
        if (ftruncate(fd, last_valid_offset) == -1)
        {
            perror("ptdb_open: ftruncate torn chunk");
            free(db->buffer);
            free(db);
            close(fd);
            return NULL;
        }
    }

    if (lseek(fd, last_valid_offset, SEEK_SET) == -1)
    {
        perror("ptdb_open: lseek to last valid offset");
        free(db->buffer);
        free(db);
        close(fd);
        return NULL;
    }

    db->buffered_count = 0;
    db->has_first_point = false;
    db->last_timestamp = found_valid_chunk ? last_chunk_end_time : INT64_MIN;

    return db;
}

uint8_t ptdb_get_dim(const PTDB *db)
{
    return db ? db->dim : 0;
}

int ptdb_flush(PTDB *db)
{
    if (!db || db->buffered_count == 0)
    {
        return 0;
    }

    off_t chunk_start = lseek(db->fd, 0, SEEK_END);
    if (chunk_start == -1)
    {
        perror("ptdb_flush: lseek");
        return -1;
    }

    uint32_t payload_size = db->buffered_count * (uint32_t)db->point_stride;

    if (db->dim == 2)
    {
        ChunkHeader2D header;
        memset(&header, 0, sizeof(ChunkHeader2D));
        header.magic = PTDB_CHUNK_MAGIC;
        header.count = (uint16_t)db->buffered_count;
        header.start_time = db->first_point_timestamp;
        header.end_time = db->last_timestamp;
        header.min_x = db->min_x;
        header.max_x = db->max_x;
        header.min_y = db->min_y;
        header.max_y = db->max_y;
        header.payload_size = payload_size;
        header.checksum = 0;

        uint8_t raw_hdr[CHUNK_HEADER_2D_SIZE];
        serialize_chunk_header_2d(raw_hdr, &header);

        uint32_t crc = ptdb_crc32_update(0xFFFFFFFF, raw_hdr, CHUNK_HEADER_2D_SIZE - 4);
        crc = ptdb_crc32_update(crc, db->buffer, payload_size);
        header.checksum = crc ^ 0xFFFFFFFF;
        put_le32(raw_hdr + 40, header.checksum);

        ssize_t h_written = ptdb_write_all(db->fd, raw_hdr, CHUNK_HEADER_2D_SIZE);
        if (h_written != (ssize_t)CHUNK_HEADER_2D_SIZE)
        {
            perror("ptdb_flush: write 2D header");
            if (ftruncate(db->fd, chunk_start) == -1)
            {
                perror("ptdb_flush: ftruncate header rollback");
            }
            lseek(db->fd, chunk_start, SEEK_SET);
            return -1;
        }
    }
    else
    {
        ChunkHeader3D header;
        memset(&header, 0, sizeof(ChunkHeader3D));
        header.magic = PTDB_CHUNK_MAGIC;
        header.count = (uint16_t)db->buffered_count;
        header.start_time = db->first_point_timestamp;
        header.end_time = db->last_timestamp;
        header.min_x = db->min_x;
        header.max_x = db->max_x;
        header.min_y = db->min_y;
        header.max_y = db->max_y;
        header.min_z = db->min_z;
        header.max_z = db->max_z;
        header.payload_size = payload_size;
        header.checksum = 0;

        uint8_t raw_hdr[CHUNK_HEADER_3D_SIZE];
        serialize_chunk_header_3d(raw_hdr, &header);

        uint32_t crc = ptdb_crc32_update(0xFFFFFFFF, raw_hdr, CHUNK_HEADER_3D_SIZE - 4);
        crc = ptdb_crc32_update(crc, db->buffer, payload_size);
        header.checksum = crc ^ 0xFFFFFFFF;
        put_le32(raw_hdr + 48, header.checksum);

        ssize_t h_written = ptdb_write_all(db->fd, raw_hdr, CHUNK_HEADER_3D_SIZE);
        if (h_written != (ssize_t)CHUNK_HEADER_3D_SIZE)
        {
            perror("ptdb_flush: write 3D header");
            if (ftruncate(db->fd, chunk_start) == -1)
            {
                perror("ptdb_flush: ftruncate header rollback");
            }
            lseek(db->fd, chunk_start, SEEK_SET);
            return -1;
        }
    }

    ssize_t b_written = ptdb_write_all(db->fd, db->buffer, payload_size);
    if (b_written != (ssize_t)payload_size)
    {
        perror("ptdb_flush: write payload");
        if (ftruncate(db->fd, chunk_start) == -1)
        {
            perror("ptdb_flush: ftruncate payload rollback");
        }
        lseek(db->fd, chunk_start, SEEK_SET);
        return -1;
    }

    if (db->config.sync_mode == PTDB_SYNC_ALWAYS)
    {
        if (fsync(db->fd) == -1)
        {
            perror("ptdb_flush: fsync");
            return -1;
        }
        db->flushes_since_sync = 0;
    }
    else if (db->config.sync_mode == PTDB_SYNC_PERIODIC)
    {
        db->flushes_since_sync++;
        if (db->flushes_since_sync >= db->config.sync_interval_flushes)
        {
            if (fsync(db->fd) == -1)
            {
                perror("ptdb_flush: fsync periodic");
                return -1;
            }
            db->flushes_since_sync = 0;
        }
    }

    db->buffered_count = 0;
    db->has_first_point = false;

    return 0;
}

int ptdb_insert_2d(PTDB *db, int64_t timestamp, float x, float y)
{
    if (!db)
    {
        return -1;
    }

    if (db->dim != 2)
    {
        fprintf(stderr, "Error: Schema mismatch. Database is %uD, cannot insert 2D point.\n", db->dim);
        return -1;
    }

    if (db->last_timestamp != INT64_MIN && timestamp < db->last_timestamp)
    {
        fprintf(stderr, "Error: Non-monotonic timestamp: %ld < %ld\n", (long)timestamp, (long)db->last_timestamp);
        return -2;
    }

    if (db->buffered_count > 0 && db->has_first_point)
    {
        if ((timestamp - db->first_point_timestamp) >= (int64_t)db->config.max_time_window_ms)
        {
            if (ptdb_flush(db) != 0)
            {
                return -1;
            }
        }
    }

    uint8_t *dest = db->buffer + (db->buffered_count * db->point_stride);
    put_le64(dest + 0, (uint64_t)timestamp);
    put_le_float(dest + 8, x);
    put_le_float(dest + 12, y);

    if (db->buffered_count == 0)
    {
        db->first_point_timestamp = timestamp;
        db->has_first_point = true;
        db->min_x = db->max_x = x;
        db->min_y = db->max_y = y;
    }
    else
    {
        if (x < db->min_x) db->min_x = x;
        if (x > db->max_x) db->max_x = x;
        if (y < db->min_y) db->min_y = y;
        if (y > db->max_y) db->max_y = y;
    }

    db->last_timestamp = timestamp;
    db->buffered_count++;

    if (db->buffered_count >= db->config.max_points)
    {
        if (ptdb_flush(db) != 0)
        {
            return -1;
        }
    }

    return 0;
}

int ptdb_insert_3d(PTDB *db, int64_t timestamp, float x, float y, float z)
{
    if (!db)
    {
        return -1;
    }

    if (db->dim != 3)
    {
        fprintf(stderr, "Error: Schema mismatch. Database is %uD, cannot insert 3D point.\n", db->dim);
        return -1;
    }

    if (db->last_timestamp != INT64_MIN && timestamp < db->last_timestamp)
    {
        fprintf(stderr, "Error: Non-monotonic timestamp: %ld < %ld\n", (long)timestamp, (long)db->last_timestamp);
        return -2;
    }

    if (db->buffered_count > 0 && db->has_first_point)
    {
        if ((timestamp - db->first_point_timestamp) >= (int64_t)db->config.max_time_window_ms)
        {
            if (ptdb_flush(db) != 0)
            {
                return -1;
            }
        }
    }

    uint8_t *dest = db->buffer + (db->buffered_count * db->point_stride);
    put_le64(dest + 0, (uint64_t)timestamp);
    put_le_float(dest + 8, x);
    put_le_float(dest + 12, y);
    put_le_float(dest + 16, z);
    if (db->point_stride > 20)
    {
        memset(dest + 20, 0, db->point_stride - 20);
    }

    if (db->buffered_count == 0)
    {
        db->first_point_timestamp = timestamp;
        db->has_first_point = true;
        db->min_x = db->max_x = x;
        db->min_y = db->max_y = y;
        db->min_z = db->max_z = z;
    }
    else
    {
        if (x < db->min_x) db->min_x = x;
        if (x > db->max_x) db->max_x = x;
        if (y < db->min_y) db->min_y = y;
        if (y > db->max_y) db->max_y = y;
        if (z < db->min_z) db->min_z = z;
        if (z > db->max_z) db->max_z = z;
    }

    db->last_timestamp = timestamp;
    db->buffered_count++;

    if (db->buffered_count >= db->config.max_points)
    {
        if (ptdb_flush(db) != 0)
        {
            return -1;
        }
    }

    return 0;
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
    if (!db || !point)
    {
        return -1;
    }

    if (db->dim == 2)
    {
        const Point2D *p = (const Point2D *)point;
        return ptdb_insert_2d(db, p->timestamp, p->x, p->y);
    }
    else if (db->dim == 3)
    {
        const Point3D *p = (const Point3D *)point;
        return ptdb_insert_3d(db, p->timestamp, p->x, p->y, p->z);
    }

    return -1;
}

int ptdb_poll(PTDB *db, int64_t current_time)
{
    if (!db)
    {
        return -1;
    }

    if (db->buffered_count > 0 && db->has_first_point)
    {
        if ((current_time - db->first_point_timestamp) >= (int64_t)db->config.max_time_window_ms)
        {
            return (ptdb_flush(db) == 0) ? 1 : -1;
        }
    }

    return 0;
}

int ptdb_close(PTDB *db)
{
    if (!db)
    {
        return 0;
    }

    int ret = 0;

    if (db->buffered_count > 0)
    {
        if (ptdb_flush(db) != 0)
        {
            ret = -1;
        }
    }

    if (db->fd != -1 && db->config.sync_mode != PTDB_SYNC_NONE)
    {
        if (fsync(db->fd) == -1)
        {
            perror("ptdb_close: fsync");
            ret = -1;
        }
    }

    if (db->buffer)
    {
        free(db->buffer);
        db->buffer = NULL;
    }

    if (db->fd != -1)
    {
        flock(db->fd, LOCK_UN);
        if (close(db->fd) == -1)
        {
            perror("ptdb_close: close");
            ret = -1;
        }
        db->fd = -1;
    }

    free(db);
    return ret;
}
