#include "format.h"
#include "error.h"
#include <fcntl.h>
#include <stdio.h>
#include <unistd.h>

/* Reads and validates the 16-byte FileHeader so compaction preserves dim, time_unit, and compression mode. */
static int read_db_file_header(const char *filepath, FileHeader *out)
{
    int fd = open(filepath, O_RDONLY);
    if (fd == -1) return -1;

    uint8_t raw[FILE_HEADER_SIZE];
    ssize_t r = read(fd, raw, FILE_HEADER_SIZE);
    close(fd);
    if (r != (ssize_t)FILE_HEADER_SIZE) return -1;

    deserialize_file_header(out, raw);
    if (out->magic != PTDB_FILE_MAGIC || out->version != PTDB_VERSION ||
        (out->dim != 2 && out->dim != 3))
    {
        return -1;
    }
    return 0;
}

static void cleanup_temp_files(const char *tmp_db, const char *tmp_idx, const char *tmp_sidx)
{
    unlink(tmp_db);
    unlink(tmp_idx);
    unlink(tmp_sidx);
}

/*
 * Standalone compaction:
 *   1. Read the source FileHeader and check whether a .sidx spatial index already exists.
 *   2. Initialize a temporary database (<filepath>.compact.tmp) with the same schema/compression.
 *   3. Set max_time_window_ms = UINT32_MAX so old sparse points pack into full max_points chunks
 *      instead of being re-flushed early by the time window.
 *   4. Stream every point from PTDBReader into the temp writer (rebuilding .idx and optional .sidx).
 *   5. Atomically rename() the temp files over the original files so crashes never corrupt data.
 */
int ptdb_compact(const char *filepath, const PTDBConfig *config)
{
    if (!filepath) return PTDB_ERR_IO;

    FileHeader fh;
    if (read_db_file_header(filepath, &fh) != 0)
    {
        log_errf("ptdb_compact: invalid or missing database '%s'", filepath);
        return PTDB_ERR_IO;
    }

    char idx_path[1024], sidx_path[1024];
    char tmp_db[1040], tmp_idx[1050], tmp_sidx[1050];
    if (snprintf(idx_path, sizeof(idx_path), "%s.idx", filepath) >= (int)sizeof(idx_path) ||
        snprintf(sidx_path, sizeof(sidx_path), "%s.sidx", filepath) >= (int)sizeof(sidx_path) ||
        snprintf(tmp_db, sizeof(tmp_db), "%s.compact.tmp", filepath) >= (int)sizeof(tmp_db) ||
        snprintf(tmp_idx, sizeof(tmp_idx), "%s.idx", tmp_db) >= (int)sizeof(tmp_idx) ||
        snprintf(tmp_sidx, sizeof(tmp_sidx), "%s.sidx", tmp_db) >= (int)sizeof(tmp_sidx))
    {
        return PTDB_ERR_IO;
    }

    cleanup_temp_files(tmp_db, tmp_idx, tmp_sidx);

    /* Remember if .sidx existed so compaction doesn't accidentally drop an existing spatial index. */
    bool had_sidx = (access(sidx_path, F_OK) == 0);
    uint8_t comp_mode = (uint8_t)(fh.reserved & 0xFFU);
    if (ptdb_init_ex(tmp_db, fh.dim, fh.time_unit, comp_mode) != PTDB_OK)
    {
        cleanup_temp_files(tmp_db, tmp_idx, tmp_sidx);
        return PTDB_ERR_IO;
    }

    PTDBConfig wcfg = {0};
    if (config) wcfg = *config;
    if (wcfg.max_points == 0) wcfg.max_points = PTDB_DEFAULT_MAX_POINTS;
    /*
     * Use the largest possible time window during compaction so points originally flushed
     * seconds apart are merged together into full max_points chunks.
     */
    wcfg.max_time_window_ms = UINT32_MAX;
    wcfg.enable_spatial_index = had_sidx || (config && config->enable_spatial_index);

    PTDB *writer = ptdb_open(tmp_db, &wcfg);
    PTDBReader *reader = ptdb_reader_open(filepath);
    if (!writer || !reader)
    {
        if (reader) ptdb_reader_close(reader);
        if (writer) ptdb_close(writer);
        cleanup_temp_files(tmp_db, tmp_idx, tmp_sidx);
        return PTDB_ERR_IO;
    }

    int status = PTDB_OK;
    void *pts = NULL;
    uint32_t cnt = 0;
    int rc;
    while ((rc = ptdb_reader_next_chunk(reader, NULL, &pts, &cnt)) == 1)
    {
        for (uint32_t i = 0; i < cnt; i++)
        {
            if (fh.dim == 2)
            {
                Point2D p;
                ptdb_get_point_2d(pts, i, &p);
                if (ptdb_insert_2d(writer, p.timestamp, p.x, p.y) != PTDB_OK)
                {
                    status = PTDB_ERR_IO;
                    break;
                }
            }
            else
            {
                Point3D p;
                ptdb_get_point_3d(pts, i, &p);
                if (ptdb_insert_3d(writer, p.timestamp, p.x, p.y, p.z) != PTDB_OK)
                {
                    status = PTDB_ERR_IO;
                    break;
                }
            }
        }
        if (status != PTDB_OK) break;
    }
    if (rc < 0) status = PTDB_ERR_IO;

    ptdb_reader_close(reader);
    if (ptdb_close(writer) != PTDB_OK) status = PTDB_ERR_IO;

    if (status != PTDB_OK)
    {
        cleanup_temp_files(tmp_db, tmp_idx, tmp_sidx);
        return PTDB_ERR_IO;
    }

    /* Atomically replace the original .db and .idx files only after the temp writer succeeded. */
    if (rename(tmp_db, filepath) == -1 || rename(tmp_idx, idx_path) == -1)
    {
        log_sys("ptdb_compact: rename");
        cleanup_temp_files(tmp_db, tmp_idx, tmp_sidx);
        return PTDB_ERR_IO;
    }

    if (wcfg.enable_spatial_index)
    {
        if (rename(tmp_sidx, sidx_path) == -1)
        {
            log_sys("ptdb_compact: rename sidx");
            unlink(tmp_sidx);
            return PTDB_ERR_IO;
        }
    }
    else
    {
        unlink(tmp_sidx);
    }

    return PTDB_OK;
}
