/*
 * WASM-only flat-argument & batch shim for potDB.
 *
 * Avoids forcing JavaScript callers to manually pack padded C structs
 * (PTDBConfig, PTDBQueryRange2D/3D, Point2D/3D) into WASM linear memory.
 * Output queries use Structure-of-Arrays (SoA) buffers that map directly
 * to BigInt64Array and Float32Array views.
 */

#include "ptdb.h"
#include <stddef.h>
#include <stdint.h>

PTDB *ptdb_wasm_open(const char *filepath,
                     uint32_t max_points,
                     uint32_t max_time_window_ms,
                     uint8_t sync_mode,
                     uint8_t enable_spatial_index)
{
    PTDBConfig cfg = {
        .max_points = max_points,
        .max_time_window_ms = max_time_window_ms,
        .sync_mode = sync_mode,
        .sync_interval_flushes = PTDB_DEFAULT_SYNC_INTERVAL_FLUSHES,
        .compression_mode = PTDB_COMPRESS_NONE,
        .enable_spatial_index = (enable_spatial_index != 0)
    };
    return ptdb_open(filepath, &cfg);
}

int ptdb_wasm_insert_batch_2d(PTDB *db,
                              const int64_t *timestamps,
                              const float *xs,
                              const float *ys,
                              uint32_t count)
{
    if (!db || !timestamps || !xs || !ys) return PTDB_ERR_IO;
    for (uint32_t i = 0; i < count; i++)
    {
        int rc = ptdb_insert_2d(db, timestamps[i], xs[i], ys[i]);
        if (rc != PTDB_OK) return rc;
    }
    return PTDB_OK;
}

int ptdb_wasm_insert_batch_3d(PTDB *db,
                              const int64_t *timestamps,
                              const float *xs,
                              const float *ys,
                              const float *zs,
                              uint32_t count)
{
    if (!db || !timestamps || !xs || !ys || !zs) return PTDB_ERR_IO;
    for (uint32_t i = 0; i < count; i++)
    {
        int rc = ptdb_insert_3d(db, timestamps[i], xs[i], ys[i], zs[i]);
        if (rc != PTDB_OK) return rc;
    }
    return PTDB_OK;
}

typedef struct {
    int64_t *timestamps;
    float *xs;
    float *ys;
    uint32_t count;
    uint32_t max_points;
} WasmQuery2DCtx;

typedef struct {
    int64_t *timestamps;
    float *xs;
    float *ys;
    float *zs;
    uint32_t count;
    uint32_t max_points;
} WasmQuery3DCtx;

static void wasm_query_2d_cb(const Point2D *pt, void *user_data)
{
    WasmQuery2DCtx *ctx = (WasmQuery2DCtx *)user_data;
    if (ctx->count < ctx->max_points)
    {
        uint32_t idx = ctx->count++;
        ctx->timestamps[idx] = pt->timestamp;
        ctx->xs[idx] = pt->x;
        ctx->ys[idx] = pt->y;
    }
}

static void wasm_query_3d_cb(const Point3D *pt, void *user_data)
{
    WasmQuery3DCtx *ctx = (WasmQuery3DCtx *)user_data;
    if (ctx->count < ctx->max_points)
    {
        uint32_t idx = ctx->count++;
        ctx->timestamps[idx] = pt->timestamp;
        ctx->xs[idx] = pt->x;
        ctx->ys[idx] = pt->y;
        ctx->zs[idx] = pt->z;
    }
}

uint32_t ptdb_wasm_query_2d(PTDBReader *reader,
                            int64_t min_time, int64_t max_time,
                            float min_x, float max_x,
                            float min_y, float max_y,
                            int64_t *out_timestamps,
                            float *out_xs,
                            float *out_ys,
                            uint32_t max_points)
{
    if (!reader || !out_timestamps || !out_xs || !out_ys || max_points == 0) return 0;

    PTDBQueryRange2D range = {
        .min_time = min_time, .max_time = max_time,
        .min_x = min_x, .max_x = max_x,
        .min_y = min_y, .max_y = max_y
    };
    WasmQuery2DCtx ctx = {
        .timestamps = out_timestamps,
        .xs = out_xs,
        .ys = out_ys,
        .count = 0,
        .max_points = max_points
    };
    ptdb_query_range_2d(reader, &range, wasm_query_2d_cb, &ctx);
    return ctx.count;
}

uint32_t ptdb_wasm_query_3d(PTDBReader *reader,
                            int64_t min_time, int64_t max_time,
                            float min_x, float max_x,
                            float min_y, float max_y,
                            float min_z, float max_z,
                            int64_t *out_timestamps,
                            float *out_xs,
                            float *out_ys,
                            float *out_zs,
                            uint32_t max_points)
{
    if (!reader || !out_timestamps || !out_xs || !out_ys || !out_zs || max_points == 0) return 0;

    PTDBQueryRange3D range = {
        .min_time = min_time, .max_time = max_time,
        .min_x = min_x, .max_x = max_x,
        .min_y = min_y, .max_y = max_y,
        .min_z = min_z, .max_z = max_z
    };
    WasmQuery3DCtx ctx = {
        .timestamps = out_timestamps,
        .xs = out_xs,
        .ys = out_ys,
        .zs = out_zs,
        .count = 0,
        .max_points = max_points
    };
    ptdb_query_range_3d(reader, &range, wasm_query_3d_cb, &ctx);
    return ctx.count;
}

int ptdb_wasm_insert_batch_nd(PTDB *db,
                              const int64_t *timestamps,
                              const float *values_flat,
                              uint32_t count,
                              uint8_t dim)
{
    if (!db || !timestamps || !values_flat || dim < 2 || dim > PTDB_MAX_CHANNELS) return PTDB_ERR_IO;
    for (uint32_t i = 0; i < count; i++)
    {
        int rc = ptdb_insert_nd(db, timestamps[i], values_flat + ((size_t)i * (size_t)dim), dim);
        if (rc != PTDB_OK) return rc;
    }
    return PTDB_OK;
}

typedef struct {
    int64_t *timestamps;
    float *values;
    uint8_t dim;
    uint32_t count;
    uint32_t max_points;
} WasmQueryNDCtx;

static void wasm_query_nd_cb(int64_t timestamp, const float *values, uint8_t dim, void *user_data)
{
    WasmQueryNDCtx *ctx = (WasmQueryNDCtx *)user_data;
    if (ctx->count < ctx->max_points && dim == ctx->dim)
    {
        uint32_t idx = ctx->count++;
        ctx->timestamps[idx] = timestamp;
        size_t base = (size_t)idx * (size_t)ctx->dim;
        for (uint8_t a = 0; a < ctx->dim; a++)
        {
            ctx->values[base + (size_t)a] = values[a];
        }
    }
}

uint32_t ptdb_wasm_query_nd(PTDBReader *reader,
                            int64_t min_time, int64_t max_time,
                            float min_x, float max_x,
                            float min_y, float max_y,
                            float min_z, float max_z,
                            int64_t *out_timestamps,
                            float *out_values_flat,
                            uint32_t max_points,
                            uint8_t dim)
{
    if (!reader || !out_timestamps || !out_values_flat || max_points == 0 || dim < 2 || dim > PTDB_MAX_CHANNELS)
    {
        return 0;
    }

    PTDBQueryRange3D range = {
        .min_time = min_time, .max_time = max_time,
        .min_x = min_x, .max_x = max_x,
        .min_y = min_y, .max_y = max_y,
        .min_z = min_z, .max_z = max_z
    };
    WasmQueryNDCtx ctx = {
        .timestamps = out_timestamps,
        .values = out_values_flat,
        .dim = dim,
        .count = 0,
        .max_points = max_points
    };
    ptdb_query_range_nd(reader, &range, wasm_query_nd_cb, &ctx);
    return ctx.count;
}

int ptdb_wasm_stats(PTDBReader *reader, int64_t *out_meta, float *out_bounds)
{
    if (!reader || !out_meta || !out_bounds) return PTDB_ERR_IO;
    PTDBStats s;
    int rc = ptdb_reader_stats(reader, &s);
    if (rc != PTDB_OK) return rc;

    out_meta[0] = (int64_t)s.dim;
    out_meta[1] = (int64_t)s.time_unit;
    out_meta[2] = (int64_t)s.compression_mode;
    out_meta[3] = (int64_t)s.file_bytes;
    out_meta[4] = (int64_t)s.chunk_count;
    out_meta[5] = (int64_t)s.point_count;
    out_meta[6] = s.min_time;
    out_meta[7] = s.max_time;

    out_bounds[0] = s.min_x;
    out_bounds[1] = s.max_x;
    out_bounds[2] = s.min_y;
    out_bounds[3] = s.max_y;
    out_bounds[4] = s.min_z;
    out_bounds[5] = s.max_z;
    return PTDB_OK;
}
