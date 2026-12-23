#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include "ptdb.h"
#include "core/format.h"
#include "core/parse.h"

static void print_database(const char *filepath)
{
    PTDBReader *reader = ptdb_reader_open(filepath);
    if (!reader)
    {
        return;
    }

    uint8_t dim = ptdb_reader_get_dim(reader);
    uint32_t chunk_idx = 0;
    uint32_t total_points = 0;

    if (dim == 2)
    {
        ChunkHeader2D ch;
        void *points = NULL;
        uint32_t count = 0;

        while (ptdb_reader_next_chunk(reader, &ch, &points, &count) == 1)
        {
            printf("--- Chunk %u [2D] ---\n", chunk_idx++);
            printf("  Points: %u | Time: [%ld .. %ld]\n",
                   count, (long)ch.start_time, (long)ch.end_time);
            printf("  MBR: X: [%.4f .. %.4f], Y: [%.4f .. %.4f]\n",
                   ch.min_x, ch.max_x, ch.min_y, ch.max_y);
            printf("  CRC32: 0x%08X (Verified)\n", ch.checksum);

            for (uint32_t i = 0; i < count; i++)
            {
                Point2D pt;
                ptdb_get_point_2d(points, i, &pt);
                printf("  (%ld, %.4f, %.4f)\n", (long)pt.timestamp, pt.x, pt.y);
            }
            total_points += count;
        }
    }
    else
    {
        ChunkHeader3D ch;
        void *points = NULL;
        uint32_t count = 0;

        while (ptdb_reader_next_chunk(reader, &ch, &points, &count) == 1)
        {
            printf("--- Chunk %u [3D] ---\n", chunk_idx++);
            printf("  Points: %u | Time: [%ld .. %ld]\n",
                   count, (long)ch.start_time, (long)ch.end_time);
            printf("  MBR: X: [%.4f .. %.4f], Y: [%.4f .. %.4f], Z: [%.4f .. %.4f]\n",
                   ch.min_x, ch.max_x, ch.min_y, ch.max_y, ch.min_z, ch.max_z);
            printf("  CRC32: 0x%08X (Verified)\n", ch.checksum);

            for (uint32_t i = 0; i < count; i++)
            {
                Point3D pt;
                ptdb_get_point_3d(points, i, &pt);
                printf("  (%ld, %.4f, %.4f, %.4f)\n",
                       (long)pt.timestamp, pt.x, pt.y, pt.z);
            }
            total_points += count;
        }
    }

    printf("Total Chunks: %u, Total Points: %u\n", chunk_idx, total_points);
    ptdb_reader_close(reader);
}

void print_cb(const Point2D *p, void *ud){
    (void)ud;
    printf("(%ld, %.4f, %.4f)\n", (long)p->timestamp, p->x, p->y);
}
void print_cb3(const Point3D *p, void *ud) {
    (void)ud;
    printf("(%ld, %.4f, %.4f, %.4f)\n", (long)p->timestamp, p->x, p->y, p->z);
}
static const char *time_unit_name(uint8_t u)
{
    switch (u)
    {
        case PTDB_TIME_UNIT_MS:  return "ms";
        case PTDB_TIME_UNIT_SEC: return "s";
        case PTDB_TIME_UNIT_US:  return "us";
        case PTDB_TIME_UNIT_NS:  return "ns";
        default:                 return "unknown";
    }
}

static int print_stats(const char *filepath)
{
    int fd = open(filepath, O_RDONLY);
    if (fd == -1)
    {
        perror("stats: open");
        return 1;
    }

    uint8_t raw_hdr[FILE_HEADER_SIZE];
    ssize_t hr = read(fd, raw_hdr, FILE_HEADER_SIZE);
    close(fd);
    if (hr != (ssize_t)FILE_HEADER_SIZE)
    {
        fprintf(stderr, "Error: Failed to read header from '%s'.\n", filepath);
        return 1;
    }

    FileHeader fh;
    deserialize_file_header(&fh, raw_hdr);
    if (fh.magic != PTDB_FILE_MAGIC || (fh.dim != 2 && fh.dim != 3))
    {
        fprintf(stderr, "Error: Invalid potDB file '%s'.\n", filepath);
        return 1;
    }

    struct stat st_db, st_idx, st_sidx;
    char idx_path[1040], sidx_path[1040];
    snprintf(idx_path, sizeof(idx_path), "%s.idx", filepath);
    snprintf(sidx_path, sizeof(sidx_path), "%s.sidx", filepath);

    long long db_size = (stat(filepath, &st_db) == 0) ? (long long)st_db.st_size : -1;
    bool has_idx = (stat(idx_path, &st_idx) == 0);
    bool has_sidx = (stat(sidx_path, &st_sidx) == 0);

    uint8_t comp_mode = (uint8_t)(fh.reserved & 0xFFU);
    printf("File:        %s (%lld bytes)\n", filepath, db_size);
    printf("Header:      v%u | %uD | time_unit=%u (%s) | compression=%s\n",
           fh.version, fh.dim, fh.time_unit, time_unit_name(fh.time_unit),
           (comp_mode == PTDB_COMPRESS_DOD) ? "DOD+XOR" : "NONE");
    printf("Indexes:     .idx=");
    if (has_idx) printf("%lld bytes", (long long)st_idx.st_size);
    else printf("absent");
    printf(" | .sidx=");
    if (has_sidx) printf("%lld bytes\n", (long long)st_sidx.st_size);
    else printf("absent\n");

    PTDBReader *reader = ptdb_reader_open(filepath);
    if (!reader) return 1;

    uint64_t chunks = 0;
    uint64_t total_points = 0;
    int64_t min_time = 0, max_time = 0;
    bool has_points = false;
    void *pts = NULL;
    uint32_t cnt = 0;
    int rc;

    if (fh.dim == 2)
    {
        ChunkHeader2D ch;
        while ((rc = ptdb_reader_next_chunk(reader, &ch, &pts, &cnt)) == 1)
        {
            chunks++;
            total_points += cnt;
            if (!has_points || ch.start_time < min_time) min_time = ch.start_time;
            if (!has_points || ch.end_time > max_time) max_time = ch.end_time;
            has_points = true;
        }
    }
    else
    {
        ChunkHeader3D ch;
        while ((rc = ptdb_reader_next_chunk(reader, &ch, &pts, &cnt)) == 1)
        {
            chunks++;
            total_points += cnt;
            if (!has_points || ch.start_time < min_time) min_time = ch.start_time;
            if (!has_points || ch.end_time > max_time) max_time = ch.end_time;
            has_points = true;
        }
    }
    ptdb_reader_close(reader);

    printf("Chunks:      %lu (%lu points)\n", (unsigned long)chunks, (unsigned long)total_points);
    if (has_points)
    {
        printf("Time Range:  [%ld .. %ld]\n", (long)min_time, (long)max_time);
    }
    else
    {
        printf("Time Range:  (empty)\n");
    }

    if (rc < 0)
    {
        printf("Integrity:   ERROR after %lu verified chunk(s)\n", (unsigned long)chunks);
        return 1;
    }
    printf("Integrity:   OK (%lu/%lu chunks verified)\n", (unsigned long)chunks, (unsigned long)chunks);
    return 0;
}

static bool parse_sync_flag(const char *arg, uint8_t *mode_out)
{
    if (strcmp(arg, "--sync=always") == 0)
    {
        *mode_out = PTDB_SYNC_ALWAYS;
        return true;
    }
    if (strcmp(arg, "--sync=periodic") == 0)
    {
        *mode_out = PTDB_SYNC_PERIODIC;
        return true;
    }
    if (strcmp(arg, "--sync=none") == 0)
    {
        *mode_out = PTDB_SYNC_NONE;
        return true;
    }
    return false;
}

int main(int argc, char *argv[])
{
    if (argc < 2)
    {
        fprintf(stderr,
                "Usage: %s <file> [--sync=always|periodic|none] "
                "[init <dim> [time_unit] | insert <ts> <x> <y> [z] | query ... | stats | inspect | compact | dump]\n",
                argv[0]);
        exit(EXIT_FAILURE);
    }

    char *db_filename = argv[1];
    uint8_t sync_mode = PTDB_DEFAULT_SYNC_MODE;
    char **pos_argv = (char **)malloc((size_t)argc * sizeof(char *));
    if (!pos_argv) return 1;

    int pos_argc = 0;
    pos_argv[pos_argc++] = argv[0];
    pos_argv[pos_argc++] = argv[1];
    for (int i = 2; i < argc; i++)
    {
        if (strncmp(argv[i], "--sync=", 7) == 0)
        {
            if (!parse_sync_flag(argv[i], &sync_mode))
            {
                fprintf(stderr, "Error: Invalid sync mode '%s' (expected always|periodic|none)\n", argv[i] + 7);
                free(pos_argv);
                return 1;
            }
            continue;
        }
        pos_argv[pos_argc++] = argv[i];
    }

    argc = pos_argc;
    argv = pos_argv;

    PTDBConfig writer_cfg = {
        .sync_mode = sync_mode
    };

    int ret_code = 0;
    if (argc >= 3 && (strcmp(argv[2], "stats") == 0 || strcmp(argv[2], "inspect") == 0))
    {
        ret_code = print_stats(db_filename);
        goto cleanup;
    }

    if (argc >= 3 && strcmp(argv[2], "init") == 0)
    {
        uint8_t dim = 2;
        uint8_t time_unit = PTDB_TIME_UNIT_MS;

        if (argc >= 4 && !parse_u8(argv[3], &dim))
        {
            fprintf(stderr, "Error: Invalid dimension '%s'\n", argv[3]);
            ret_code = 1;
            goto cleanup;
        }
        if (argc >= 5 && !parse_u8(argv[4], &time_unit))
        {
            fprintf(stderr, "Error: Invalid time_unit '%s'\n", argv[4]);
            ret_code = 1;
            goto cleanup;
        }

        if (dim != 2 && dim != 3)
        {
            fprintf(stderr, "Error: Dimension must be 2 or 3 (got %u)\n", dim);
            ret_code = 1;
            goto cleanup;
        }

        if (ptdb_init(db_filename, dim, time_unit) != 0)
        {
            ret_code = 1;
            goto cleanup;
        }
        printf("Database '%s' initialized successfully (dim: %uD, time_unit: %u).\n",
               db_filename, dim, time_unit);
        goto cleanup;
    }

    if (argc >= 3 && (strcmp(argv[2], "select") == 0 || strcmp(argv[2], "dump") == 0))
    {
        print_database(db_filename);
        goto cleanup;
    }

    /* Rewrites a closed database file to merge fragmented tiny chunks into full-sized chunks. */
    if (argc >= 3 && strcmp(argv[2], "compact") == 0)
    {
        if (ptdb_compact(db_filename, NULL) != PTDB_OK)
        {
            fprintf(stderr, "Compaction failed for '%s'.\n", db_filename);
            ret_code = 1;
            goto cleanup;
        }
        printf("Compacted '%s' successfully.\n", db_filename);
        goto cleanup;
    }

    if (argc >= 3 && strcmp(argv[2], "query") == 0)
    {
        PTDBReader *reader = ptdb_reader_open(db_filename);
        if (!reader)
        {
            ret_code = 1;
            goto cleanup;
        }
        uint8_t dim = ptdb_reader_get_dim(reader);
        ptdb_reader_close(reader);

        if (dim == 2)
        {
            if (argc < 9)
            {
                fprintf(stderr, "Usage: %s %s query <min_time> <max_time> <min_x> <max_x> <min_y> <max_y>\n", argv[0], argv[1]);
                ret_code = 1;
                goto cleanup;
            }
            PTDBQueryRange2D range = {0};
            if (!parse_i64(argv[3], &range.min_time) || !parse_i64(argv[4], &range.max_time) ||
                !parse_float(argv[5], &range.min_x)  || !parse_float(argv[6], &range.max_x)  ||
                !parse_float(argv[7], &range.min_y)  || !parse_float(argv[8], &range.max_y))
            {
                fprintf(stderr, "Error: Invalid numeric argument in 2D query.\n");
                ret_code = 1;
                goto cleanup;
            }
         
            PTDBReader *qr = ptdb_reader_open(db_filename);
            if (!qr) { ret_code = 1; goto cleanup; }
            uint64_t matched = ptdb_query_range_2d(qr, &range, print_cb, NULL);
            ptdb_reader_close(qr);
            printf("Matched points: %lu\n", (unsigned long)matched);
            goto cleanup;
        }
        else
        {
            if (argc < 11)
            {
                fprintf(stderr, "Usage: %s %s query <min_time> <max_time> <min_x> <max_x> <min_y> <max_y> <min_z> <max_z>\n", argv[0], argv[1]);
                ret_code = 1;
                goto cleanup;
            }
            PTDBQueryRange3D range = {0};
            if (!parse_i64(argv[3], &range.min_time) || !parse_i64(argv[4], &range.max_time) ||
                !parse_float(argv[5], &range.min_x)  || !parse_float(argv[6], &range.max_x)  ||
                !parse_float(argv[7], &range.min_y)  || !parse_float(argv[8], &range.max_y)  ||
                !parse_float(argv[9], &range.min_z)  || !parse_float(argv[10], &range.max_z))
            {
                fprintf(stderr, "Error: Invalid numeric argument in 3D query.\n");
                ret_code = 1;
                goto cleanup;
            }
         
            PTDBReader *qr = ptdb_reader_open(db_filename);
            if (!qr) { ret_code = 1; goto cleanup; }
            uint64_t matched = ptdb_query_range_3d(qr, &range, print_cb3, NULL);
            ptdb_reader_close(qr);
            printf("Matched points: %lu\n", (unsigned long)matched);
            goto cleanup;
        }
    }

    if (argc >= 3 && strcmp(argv[2], "insert") == 0)
    {
        PTDB *db = ptdb_open(db_filename, &writer_cfg);
        if (!db)
        {
            ret_code = 1;
            goto cleanup;
        }

        uint8_t dim = ptdb_get_dim(db);
        if (dim == 2)
        {
            if (argc < 6)
            {
                fprintf(stderr, "Usage: %s %s insert <timestamp> <x> <y>\n", argv[0], argv[1]);
                ptdb_close(db);
                ret_code = 1;
                goto cleanup;
            }

            int64_t timestamp = 0;
            float x = 0.0f, y = 0.0f;
            if (!parse_i64(argv[3], &timestamp) || !parse_float(argv[4], &x) || !parse_float(argv[5], &y))
            {
                fprintf(stderr, "Error: Invalid numeric argument in 2D insert.\n");
                ptdb_close(db);
                ret_code = 1;
                goto cleanup;
            }

            if (ptdb_insert_2d(db, timestamp, x, y) != 0)
            {
                ptdb_close(db);
                ret_code = 1;
                goto cleanup;
            }
            printf("Inserted 2D point (%ld, %.4f, %.4f)\n", (long)timestamp, x, y);
        }
        else if (dim == 3)
        {
            if (argc < 7)
            {
                fprintf(stderr, "Usage: %s %s insert <timestamp> <x> <y> <z>\n", argv[0], argv[1]);
                ptdb_close(db);
                ret_code = 1;
                goto cleanup;
            }

            int64_t timestamp = 0;
            float x = 0.0f, y = 0.0f, z = 0.0f;
            if (!parse_i64(argv[3], &timestamp) || !parse_float(argv[4], &x) ||
                !parse_float(argv[5], &y)        || !parse_float(argv[6], &z))
            {
                fprintf(stderr, "Error: Invalid numeric argument in 3D insert.\n");
                ptdb_close(db);
                ret_code = 1;
                goto cleanup;
            }

            if (ptdb_insert_3d(db, timestamp, x, y, z) != 0)
            {
                ptdb_close(db);
                ret_code = 1;
                goto cleanup;
            }
            printf("Inserted 3D point (%ld, %.4f, %.4f, %.4f)\n", (long)timestamp, x, y, z);
        }

        ptdb_close(db);
        goto cleanup;
    }

    PTDB *db = ptdb_open(db_filename, &writer_cfg);
    if (!db)
    {
        ret_code = 1;
        goto cleanup;
    }

    uint8_t dim = ptdb_get_dim(db);
    char *line = NULL;
    size_t len = 0;
    ssize_t read_bytes;

    while ((read_bytes = getline(&line, &len, stdin)) != -1)
    {
        while (read_bytes > 0 && (line[read_bytes - 1] == '\n' || line[read_bytes - 1] == '\r'))
        {
            line[--read_bytes] = '\0';
        }
        if (read_bytes == 0)
        {
            continue;
        }

        char *ptr = line;
        if (strncmp(ptr, "insert ", 7) == 0)
        {
            ptr += 7;
        }

        if (dim == 2)
        {
            long long timestamp;
            float x, y;
            if (sscanf(ptr, "%lld %f %f", &timestamp, &x, &y) == 3)
            {
                ptdb_insert_2d(db, (int64_t)timestamp, x, y);
            }
            else
            {
                fprintf(stderr, "Invalid 2D input: %s\n", line);
            }
        }
        else if (dim == 3)
        {
            long long timestamp;
            float x, y, z;
            if (sscanf(ptr, "%lld %f %f %f", &timestamp, &x, &y, &z) == 4)
            {
                ptdb_insert_3d(db, (int64_t)timestamp, x, y, z);
            }
            else
            {
                fprintf(stderr, "Invalid 3D input: %s\n", line);
            }
        }
    }

    free(line);
    ptdb_close(db);

cleanup:
    free(pos_argv);
    return ret_code;
}
