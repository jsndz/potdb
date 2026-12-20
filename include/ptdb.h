#ifndef PTDB_H
#define PTDB_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#define PTDB_FILE_MAGIC  0x42445450  /* "PTDB" in little-endian */
#define PTDB_CHUNK_MAGIC 0x4348      /* "CH" */
#define PTDB_VERSION     1

#define PTDB_DEFAULT_MAX_POINTS           500
#define PTDB_DEFAULT_MAX_TIME_WINDOW_MS   5000

#define PTDB_TIME_UNIT_MS  1
#define PTDB_TIME_UNIT_SEC 2
#define PTDB_TIME_UNIT_US  3
#define PTDB_TIME_UNIT_NS  4

#define PTDB_SYNC_ALWAYS   0  /* fsync() on every chunk flush (safest) */
#define PTDB_SYNC_NONE     1  /* OS page cache only (fastest) */
#define PTDB_SYNC_PERIODIC 2  /* fsync() every sync_interval_flushes chunks */

#define PTDB_DEFAULT_SYNC_MODE PTDB_SYNC_ALWAYS
#define PTDB_DEFAULT_SYNC_INTERVAL_FLUSHES 10

#define PTDB_COMPRESS_NONE 0
#define PTDB_COMPRESS_DOD  1

typedef enum {
    PTDB_OK = 0,
    PTDB_ERR_IO = -1,
    PTDB_ERR_NON_MONOTONIC = -2,
    PTDB_ERR_CHECKSUM = -2
} PTDBStatus;

#pragma pack(push, 1)

typedef struct {
    uint32_t magic;
    uint16_t version;
    uint8_t  dim;
    uint8_t  time_unit;
    uint64_t reserved;
} FileHeader;

typedef struct {
    uint16_t magic;
    uint16_t count;
    int64_t  start_time;
    int64_t  end_time;
    float    min_x, max_x;
    float    min_y, max_y;
    uint32_t payload_size;
    uint32_t checksum;
} ChunkHeader2D;

typedef struct {
    uint16_t magic;
    uint16_t count;
    int64_t  start_time;
    int64_t  end_time;
    float    min_x, max_x;
    float    min_y, max_y;
    float    min_z, max_z;
    uint32_t payload_size;
    uint32_t checksum;
} ChunkHeader3D;

#pragma pack(pop)

#define FILE_HEADER_SIZE     sizeof(FileHeader)
#define CHUNK_HEADER_2D_SIZE sizeof(ChunkHeader2D)
#define CHUNK_HEADER_3D_SIZE sizeof(ChunkHeader3D)

typedef struct {
    int64_t timestamp;
    float x, y;
} Point2D;

typedef struct {
    int64_t timestamp;
    float x, y, z;
} Point3D;

typedef struct {
    uint32_t max_points;
    uint32_t max_time_window_ms;
    uint8_t  sync_mode;
    uint32_t sync_interval_flushes;
    uint8_t  compression_mode;
    bool     enable_spatial_index;
} PTDBConfig;

typedef struct {
    int64_t min_time;
    int64_t max_time;
    float min_x, max_x;
    float min_y, max_y;
} PTDBQueryRange2D;

typedef struct {
    int64_t min_time;
    int64_t max_time;
    float min_x, max_x;
    float min_y, max_y;
    float min_z, max_z;
} PTDBQueryRange3D;

typedef void (*ptdb_point_2d_callback)(const Point2D *point, void *user_data);
typedef void (*ptdb_point_3d_callback)(const Point3D *point, void *user_data);

typedef struct ptdb_writer PTDB;

int ptdb_init(const char *filepath, uint8_t dim, uint8_t time_unit);
int ptdb_init_ex(const char *filepath, uint8_t dim, uint8_t time_unit, uint8_t compression_mode);
PTDB *ptdb_open(const char *filepath, const PTDBConfig *config);
int ptdb_close(PTDB *db);
uint8_t ptdb_get_dim(const PTDB *db);

int ptdb_insert_2d(PTDB *db, int64_t timestamp, float x, float y);
int ptdb_insert_3d(PTDB *db, int64_t timestamp, float x, float y, float z);
int ptdb_write_2d(PTDB *db, int64_t timestamp, float x, float y);
int ptdb_write_3d(PTDB *db, int64_t timestamp, float x, float y, float z);
int ptdb_insert_point(PTDB *db, const void *point);
int ptdb_flush(PTDB *db);
int ptdb_poll(PTDB *db, int64_t current_time);

typedef struct ptdb_reader PTDBReader;

PTDBReader *ptdb_reader_open(const char *filepath);
int ptdb_reader_next_chunk(PTDBReader *reader, void *header_out, void **points_out, uint32_t *count_out);
void ptdb_get_point_2d(const void *points, uint32_t index, Point2D *out);
void ptdb_get_point_3d(const void *points, uint32_t index, Point3D *out);
void ptdb_reader_close(PTDBReader *reader);
uint8_t ptdb_reader_get_dim(const PTDBReader *reader);

uint64_t ptdb_query_range_2d(PTDBReader *reader, const PTDBQueryRange2D *range, ptdb_point_2d_callback callback, void *user_data);
uint64_t ptdb_query_range_3d(PTDBReader *reader, const PTDBQueryRange3D *range, ptdb_point_3d_callback callback, void *user_data);

int ptdb_build_spatial_index(const char *filepath);

/*
 * Rewrites a closed .db file so fragmented tiny chunks are merged into full-sized chunks.
 * Preserves schema/compression, rebuilds .idx (and .sidx if present or enabled), and swaps atomically.
 */
int ptdb_compact(const char *filepath, const PTDBConfig *config);

/* Optional knobs for directory-backed segment rotation, compaction, and TTL retention (0 = disabled). */
typedef struct {
    uint64_t max_file_bytes;       /* Rotate when active segment .db file reaches this size in bytes */
    int64_t  max_file_duration_ms; /* Rotate when (timestamp - segment.min_time) reaches this duration */
    int64_t  retention_ms;            /* Drop closed segments whose max_time is older than (ref_time - retention_ms) */
    float    compact_fill_threshold;  /* Auto-compact when avg chunk fill < threshold (default 0.25) */
    bool     auto_compact_on_rotate;  /* If true, run ptdb_compact() on newly closed sparse segments */
} PTDBLifecycleConfig;

/* Opaque handle for a directory-backed multi-segment store (data_NNNNNN.db + MANIFEST). */
typedef struct ptdb_store PTDBStore;

int ptdb_store_init(const char *dir_path, uint8_t dim, uint8_t time_unit, uint8_t compression_mode);
PTDBStore *ptdb_store_open(const char *dir_path, const PTDBConfig *writer_cfg, const PTDBLifecycleConfig *lc_cfg);
int ptdb_store_insert_2d(PTDBStore *store, int64_t timestamp, float x, float y);
int ptdb_store_insert_3d(PTDBStore *store, int64_t timestamp, float x, float y, float z);
/* Unlinks expired closed segments (never deletes the active segment) and updates MANIFEST. */
int ptdb_store_enforce_retention(PTDBStore *store, int64_t reference_time);
int ptdb_store_close(PTDBStore *store);
/* Prunes segments by [min_time, max_time] from MANIFEST, then queries matching segments via PTDBReader. */
uint64_t ptdb_store_query_range_2d(const char *dir_path, const PTDBQueryRange2D *range, ptdb_point_2d_callback callback, void *user_data);
uint64_t ptdb_store_query_range_3d(const char *dir_path, const PTDBQueryRange3D *range, ptdb_point_3d_callback callback, void *user_data);

#ifdef __cplusplus
}
#endif

#endif
