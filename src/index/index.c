
#include "index.h"
#include "error.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

static int build_idx_path(const char *db_path, char *out, size_t out_sz)
{
    int n = snprintf(out, out_sz, "%s.idx", db_path);
    return (n > 0 && (size_t)n < out_sz) ? 0 : -1;
}

static int idx_write_all(int fd, const void *buf, size_t count)
{
    const uint8_t *ptr = (const uint8_t *)buf;
    size_t written_total = 0;
    while (written_total < count)
    {
        ssize_t w = write(fd, ptr + written_total, count - written_total);
        if (w < 0)
        {
            if (errno == EINTR) continue;
            return -1;
        }
        if (w == 0) return -1;
        written_total += (size_t)w;
    }
    return 0;
}

static int write_index_header(int idx_fd)
{
    IndexHeader hdr = {
        .magic = PTDB_INDEX_MAGIC,
        .version = PTDB_INDEX_VERSION,
        .flags = 0
    };
    uint8_t raw[INDEX_HEADER_SIZE];
    serialize_index_header(raw, &hdr);
    return idx_write_all(idx_fd, raw, INDEX_HEADER_SIZE);
}

int index_init(const char *db_path)
{
    char idx_path[1024];
    if (build_idx_path(db_path, idx_path, sizeof(idx_path)) != 0) return -1;

    int fd = open(idx_path, O_RDWR | O_CREAT | O_TRUNC, S_IWUSR | S_IRUSR);
    if (fd == -1)
    {
        log_sys("index_init: open");
        return -1;
    }

    if (write_index_header(fd) != 0 || fsync(fd) == -1)
    {
        log_sys("index_init: write/fsync");
        close(fd);
        return -1;
    }

    close(fd);
    return 0;
}

static bool is_index_in_sync(int idx_fd, int db_fd, uint8_t dim, off_t valid_db_end)
{
    off_t idx_size = lseek(idx_fd, 0, SEEK_END);
    if (idx_size < (off_t)INDEX_HEADER_SIZE) return false;
    if (((idx_size - (off_t)INDEX_HEADER_SIZE) % (off_t)INDEX_ENTRY_SIZE) != 0) return false;

    if (lseek(idx_fd, 0, SEEK_SET) == -1) return false;
    uint8_t raw_hdr[INDEX_HEADER_SIZE];
    if (read(idx_fd, raw_hdr, INDEX_HEADER_SIZE) != (ssize_t)INDEX_HEADER_SIZE) return false;

    IndexHeader hdr;
    deserialize_index_header(&hdr, raw_hdr);
    if (hdr.magic != PTDB_INDEX_MAGIC || hdr.version != PTDB_INDEX_VERSION) return false;

    size_t entries = (size_t)(idx_size - (off_t)INDEX_HEADER_SIZE) / INDEX_ENTRY_SIZE;
    if (valid_db_end <= (off_t)FILE_HEADER_SIZE) return entries == 0;
    if (entries == 0) return false;

    if (lseek(idx_fd, idx_size - (off_t)INDEX_ENTRY_SIZE, SEEK_SET) == -1) return false;
    uint8_t raw_last[INDEX_ENTRY_SIZE];
    if (read(idx_fd, raw_last, INDEX_ENTRY_SIZE) != (ssize_t)INDEX_ENTRY_SIZE) return false;

    IndexEntry last;
    deserialize_index_entry(&last, raw_last);

    const size_t ch_size = (dim == 2) ? CHUNK_HEADER_2D_SIZE : CHUNK_HEADER_3D_SIZE;
    if (lseek(db_fd, (off_t)last.chunk_offset, SEEK_SET) == -1) return false;

    uint8_t ch_buf[64];
    if (read(db_fd, ch_buf, ch_size) != (ssize_t)ch_size) return false;

    uint32_t payload_size = 0;
    if (dim == 2)
    {
        ChunkHeader2D ch;
        deserialize_chunk_header_2d(&ch, ch_buf);
        payload_size = ch.payload_size;
    }
    else
    {
        ChunkHeader3D ch;
        deserialize_chunk_header_3d(&ch, ch_buf);
        payload_size = ch.payload_size;
    }

    off_t expected_end = (off_t)last.chunk_offset + (off_t)ch_size + (off_t)payload_size;
    return expected_end == valid_db_end;
}

static int rebuild_index_from_db(int idx_fd, int db_fd, uint8_t dim, off_t valid_db_end)
{
    if (ftruncate(idx_fd, 0) == -1 || lseek(idx_fd, 0, SEEK_SET) == -1) return -1;
    if (write_index_header(idx_fd) != 0) return -1;

    if (lseek(db_fd, (off_t)FILE_HEADER_SIZE, SEEK_SET) == -1) return -1;

    const size_t ch_size = (dim == 2) ? CHUNK_HEADER_2D_SIZE : CHUNK_HEADER_3D_SIZE;
    uint8_t ch_buf[64];

    while (1)
    {
        off_t offset = lseek(db_fd, 0, SEEK_CUR);
        if (offset == -1 || offset >= valid_db_end) break;

        if (read(db_fd, ch_buf, ch_size) != (ssize_t)ch_size) break;

        int64_t start_time = 0, end_time = 0;
        uint32_t payload_size = 0;
        if (dim == 2)
        {
            ChunkHeader2D ch;
            deserialize_chunk_header_2d(&ch, ch_buf);
            if (ch.magic != PTDB_CHUNK_MAGIC) break;
            start_time = ch.start_time;
            end_time = ch.end_time;
            payload_size = ch.payload_size;
        }
        else
        {
            ChunkHeader3D ch;
            deserialize_chunk_header_3d(&ch, ch_buf);
            if (ch.magic != PTDB_CHUNK_MAGIC) break;
            start_time = ch.start_time;
            end_time = ch.end_time;
            payload_size = ch.payload_size;
        }

        if ((off_t)payload_size > valid_db_end - offset - (off_t)ch_size) break;
        if (index_append(idx_fd, start_time, end_time, (uint64_t)offset, false) != 0) return -1;
        if (lseek(db_fd, (off_t)payload_size, SEEK_CUR) == -1) break;
    }

    return 0;
}

int index_open_or_rebuild(const char *db_path, int db_fd, uint8_t dim, off_t valid_db_end)
{
    char idx_path[1024];
    if (build_idx_path(db_path, idx_path, sizeof(idx_path)) != 0) return -1;

    int idx_fd = open(idx_path, O_RDWR | O_CREAT, S_IWUSR | S_IRUSR);
    if (idx_fd == -1) return -1;

    if (!is_index_in_sync(idx_fd, db_fd, dim, valid_db_end))
    {
        if (rebuild_index_from_db(idx_fd, db_fd, dim, valid_db_end) != 0)
        {
            close(idx_fd);
            return -1;
        }
    }

    lseek(idx_fd, 0, SEEK_END);
    lseek(db_fd, valid_db_end, SEEK_SET);
    return idx_fd;
}

int index_append(int idx_fd, int64_t start_time, int64_t end_time, uint64_t chunk_offset, bool do_sync)
{
    if (idx_fd == -1) return 0;

    IndexEntry entry = {
        .start_time = start_time,
        .end_time = end_time,
        .chunk_offset = chunk_offset
    };
    uint8_t raw[INDEX_ENTRY_SIZE];
    serialize_index_entry(raw, &entry);

    if (idx_write_all(idx_fd, raw, INDEX_ENTRY_SIZE) != 0) return -1;
    if (do_sync && fsync(idx_fd) == -1) return -1;
    return 0;
}

int index_load(const char *db_path, IndexEntry **entries_out, size_t *count_out)
{
    *entries_out = NULL;
    *count_out = 0;

    char idx_path[1024];
    if (build_idx_path(db_path, idx_path, sizeof(idx_path)) != 0) return -1;

    int fd = open(idx_path, O_RDONLY);
    if (fd == -1) return -1;

    off_t size = lseek(fd, 0, SEEK_END);
    if (size < (off_t)INDEX_HEADER_SIZE ||
        ((size - (off_t)INDEX_HEADER_SIZE) % (off_t)INDEX_ENTRY_SIZE) != 0)
    {
        close(fd);
        return -1;
    }

    if (lseek(fd, 0, SEEK_SET) == -1)
    {
        close(fd);
        return -1;
    }

    uint8_t raw_hdr[INDEX_HEADER_SIZE];
    if (read(fd, raw_hdr, INDEX_HEADER_SIZE) != (ssize_t)INDEX_HEADER_SIZE)
    {
        close(fd);
        return -1;
    }

    IndexHeader hdr;
    deserialize_index_header(&hdr, raw_hdr);
    if (hdr.magic != PTDB_INDEX_MAGIC || hdr.version != PTDB_INDEX_VERSION)
    {
        close(fd);
        return -1;
    }

    size_t count = (size_t)(size - (off_t)INDEX_HEADER_SIZE) / INDEX_ENTRY_SIZE;
    if (count == 0)
    {
        close(fd);
        return 0;
    }

    size_t raw_bytes = count * INDEX_ENTRY_SIZE;
    uint8_t *raw_buf = (uint8_t *)malloc(raw_bytes);
    IndexEntry *entries = (IndexEntry *)malloc(count * sizeof(IndexEntry));
    if (!raw_buf || !entries)
    {
        free(raw_buf);
        free(entries);
        close(fd);
        return -1;
    }

    size_t total_read = 0;
    while (total_read < raw_bytes)
    {
        ssize_t r = read(fd, raw_buf + total_read, raw_bytes - total_read);
        if (r <= 0)
        {
            free(raw_buf);
            free(entries);
            close(fd);
            return -1;
        }
        total_read += (size_t)r;
    }
    close(fd);

    for (size_t i = 0; i < count; i++)
    {
        deserialize_index_entry(&entries[i], raw_buf + (i * INDEX_ENTRY_SIZE));
    }

    free(raw_buf);
    *entries_out = entries;
    *count_out = count;
    return 0;
}

uint64_t index_find_offset(const IndexEntry *entries, size_t count, int64_t min_time)
{
    if (!entries || count == 0) return UINT64_MAX;

    size_t lo = 0;
    size_t hi = count;
    while (lo < hi)
    {
        size_t mid = lo + (hi - lo) / 2;
        if (entries[mid].end_time < min_time)
            lo = mid + 1;
        else
            hi = mid;
    }

    return (lo < count) ? entries[lo].chunk_offset : UINT64_MAX;
}
