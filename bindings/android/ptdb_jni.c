/*
 * Thin JNI bridge for embedding potDB in Android / Kotlin apps.
 *
 * Package: com.potdb.PotDBNative
 * Avoids exposing padded C structs to Kotlin and uses Structure-of-Arrays (SoA)
 * primitive arrays for batch inserts and range queries (zero per-point allocation).
 */

#include <jni.h>
#include <stdint.h>
#include <stdlib.h>
#include "ptdb.h"

typedef struct {
    jlong *timestamps;
    jfloat *xs;
    jfloat *ys;
    jint count;
    jint max_points;
} JniQuery2DCtx;

typedef struct {
    jlong *timestamps;
    jfloat *xs;
    jfloat *ys;
    jfloat *zs;
    jint count;
    jint max_points;
} JniQuery3DCtx;

static void jni_query_2d_cb(const Point2D *pt, void *user_data)
{
    JniQuery2DCtx *ctx = (JniQuery2DCtx *)user_data;
    if (ctx->count < ctx->max_points)
    {
        jint idx = ctx->count++;
        ctx->timestamps[idx] = (jlong)pt->timestamp;
        ctx->xs[idx] = (jfloat)pt->x;
        ctx->ys[idx] = (jfloat)pt->y;
    }
}

typedef struct {
    jlong *timestamps;
    jfloat *values;
    jint dim;
    jint count;
    jint max_points;
} JniQueryNDCtx;

static void jni_query_nd_cb(int64_t timestamp, const float *values, uint8_t dim, void *user_data)
{
    JniQueryNDCtx *ctx = (JniQueryNDCtx *)user_data;
    if (ctx->count < ctx->max_points && (jint)dim == ctx->dim)
    {
        jint idx = ctx->count++;
        ctx->timestamps[idx] = (jlong)timestamp;
        size_t base = (size_t)idx * (size_t)ctx->dim;
        for (jint a = 0; a < ctx->dim; a++)
        {
            ctx->values[base + (size_t)a] = (jfloat)values[a];
        }
    }
}

static void jni_query_3d_cb(const Point3D *pt, void *user_data)
{
    JniQuery3DCtx *ctx = (JniQuery3DCtx *)user_data;
    if (ctx->count < ctx->max_points)
    {
        jint idx = ctx->count++;
        ctx->timestamps[idx] = (jlong)pt->timestamp;
        ctx->xs[idx] = (jfloat)pt->x;
        ctx->ys[idx] = (jfloat)pt->y;
        ctx->zs[idx] = (jfloat)pt->z;
    }
}

JNIEXPORT jint JNICALL
Java_com_potdb_PotDBNative_nativeInit(JNIEnv *env, jclass clazz,
                                      jstring filepath, jint dim,
                                      jint time_unit, jint compression)
{
    (void)clazz;
    if (!filepath) return PTDB_ERR_IO;
    const char *path = (*env)->GetStringUTFChars(env, filepath, NULL);
    if (!path) return PTDB_ERR_IO;

    int rc = ptdb_init_ex(path, (uint8_t)dim, (uint8_t)time_unit, (uint8_t)compression);
    (*env)->ReleaseStringUTFChars(env, filepath, path);
    return (jint)rc;
}

JNIEXPORT jlong JNICALL
Java_com_potdb_PotDBNative_nativeOpenWriter(JNIEnv *env, jclass clazz,
                                            jstring filepath, jint max_points,
                                            jint max_time_window_ms, jint sync_mode,
                                            jint sync_interval_flushes,
                                            jboolean enable_spatial_index)
{
    (void)clazz;
    if (!filepath) return 0;
    const char *path = (*env)->GetStringUTFChars(env, filepath, NULL);
    if (!path) return 0;

    PTDBConfig cfg = {
        .max_points = (uint32_t)max_points,
        .max_time_window_ms = (uint32_t)max_time_window_ms,
        .sync_mode = (uint8_t)sync_mode,
        .sync_interval_flushes = (uint32_t)sync_interval_flushes,
        .compression_mode = PTDB_COMPRESS_NONE,
        .enable_spatial_index = (enable_spatial_index == JNI_TRUE)
    };
    PTDB *db = ptdb_open(path, &cfg);
    (*env)->ReleaseStringUTFChars(env, filepath, path);
    return (jlong)(intptr_t)db;
}

JNIEXPORT jint JNICALL
Java_com_potdb_PotDBNative_nativeInsert2D(JNIEnv *env, jclass clazz,
                                          jlong handle, jlong timestamp,
                                          jfloat x, jfloat y)
{
    (void)env; (void)clazz;
    PTDB *db = (PTDB *)(intptr_t)handle;
    if (!db) return PTDB_ERR_IO;
    return (jint)ptdb_insert_2d(db, (int64_t)timestamp, (float)x, (float)y);
}

JNIEXPORT jint JNICALL
Java_com_potdb_PotDBNative_nativeInsert3D(JNIEnv *env, jclass clazz,
                                          jlong handle, jlong timestamp,
                                          jfloat x, jfloat y, jfloat z)
{
    (void)env; (void)clazz;
    PTDB *db = (PTDB *)(intptr_t)handle;
    if (!db) return PTDB_ERR_IO;
    return (jint)ptdb_insert_3d(db, (int64_t)timestamp, (float)x, (float)y, (float)z);
}

JNIEXPORT jint JNICALL
Java_com_potdb_PotDBNative_nativeInsertBatch2D(JNIEnv *env, jclass clazz,
                                               jlong handle,
                                               jlongArray timestamps_arr,
                                               jfloatArray xs_arr,
                                               jfloatArray ys_arr,
                                               jint count)
{
    (void)clazz;
    PTDB *db = (PTDB *)(intptr_t)handle;
    if (!db || !timestamps_arr || !xs_arr || !ys_arr || count < 0) return PTDB_ERR_IO;
    if (count > (*env)->GetArrayLength(env, timestamps_arr) ||
        count > (*env)->GetArrayLength(env, xs_arr) ||
        count > (*env)->GetArrayLength(env, ys_arr))
    {
        return PTDB_ERR_IO;
    }

    jlong *ts = (*env)->GetLongArrayElements(env, timestamps_arr, NULL);
    jfloat *xs = (*env)->GetFloatArrayElements(env, xs_arr, NULL);
    jfloat *ys = (*env)->GetFloatArrayElements(env, ys_arr, NULL);
    if (!ts || !xs || !ys)
    {
        if (ts) (*env)->ReleaseLongArrayElements(env, timestamps_arr, ts, JNI_ABORT);
        if (xs) (*env)->ReleaseFloatArrayElements(env, xs_arr, xs, JNI_ABORT);
        if (ys) (*env)->ReleaseFloatArrayElements(env, ys_arr, ys, JNI_ABORT);
        return PTDB_ERR_IO;
    }

    int rc = PTDB_OK;
    for (jint i = 0; i < count; i++)
    {
        rc = ptdb_insert_2d(db, (int64_t)ts[i], (float)xs[i], (float)ys[i]);
        if (rc != PTDB_OK) break;
    }

    (*env)->ReleaseLongArrayElements(env, timestamps_arr, ts, JNI_ABORT);
    (*env)->ReleaseFloatArrayElements(env, xs_arr, xs, JNI_ABORT);
    (*env)->ReleaseFloatArrayElements(env, ys_arr, ys, JNI_ABORT);
    return (jint)rc;
}

JNIEXPORT jint JNICALL
Java_com_potdb_PotDBNative_nativeInsertBatch3D(JNIEnv *env, jclass clazz,
                                               jlong handle,
                                               jlongArray timestamps_arr,
                                               jfloatArray xs_arr,
                                               jfloatArray ys_arr,
                                               jfloatArray zs_arr,
                                               jint count)
{
    (void)clazz;
    PTDB *db = (PTDB *)(intptr_t)handle;
    if (!db || !timestamps_arr || !xs_arr || !ys_arr || !zs_arr || count < 0) return PTDB_ERR_IO;
    if (count > (*env)->GetArrayLength(env, timestamps_arr) ||
        count > (*env)->GetArrayLength(env, xs_arr) ||
        count > (*env)->GetArrayLength(env, ys_arr) ||
        count > (*env)->GetArrayLength(env, zs_arr))
    {
        return PTDB_ERR_IO;
    }

    jlong *ts = (*env)->GetLongArrayElements(env, timestamps_arr, NULL);
    jfloat *xs = (*env)->GetFloatArrayElements(env, xs_arr, NULL);
    jfloat *ys = (*env)->GetFloatArrayElements(env, ys_arr, NULL);
    jfloat *zs = (*env)->GetFloatArrayElements(env, zs_arr, NULL);
    if (!ts || !xs || !ys || !zs)
    {
        if (ts) (*env)->ReleaseLongArrayElements(env, timestamps_arr, ts, JNI_ABORT);
        if (xs) (*env)->ReleaseFloatArrayElements(env, xs_arr, xs, JNI_ABORT);
        if (ys) (*env)->ReleaseFloatArrayElements(env, ys_arr, ys, JNI_ABORT);
        if (zs) (*env)->ReleaseFloatArrayElements(env, zs_arr, zs, JNI_ABORT);
        return PTDB_ERR_IO;
    }

    int rc = PTDB_OK;
    for (jint i = 0; i < count; i++)
    {
        rc = ptdb_insert_3d(db, (int64_t)ts[i], (float)xs[i], (float)ys[i], (float)zs[i]);
        if (rc != PTDB_OK) break;
    }

    (*env)->ReleaseLongArrayElements(env, timestamps_arr, ts, JNI_ABORT);
    (*env)->ReleaseFloatArrayElements(env, xs_arr, xs, JNI_ABORT);
    (*env)->ReleaseFloatArrayElements(env, ys_arr, ys, JNI_ABORT);
    (*env)->ReleaseFloatArrayElements(env, zs_arr, zs, JNI_ABORT);
    return (jint)rc;
}

JNIEXPORT jint JNICALL
Java_com_potdb_PotDBNative_nativeFlush(JNIEnv *env, jclass clazz, jlong handle)
{
    (void)env; (void)clazz;
    PTDB *db = (PTDB *)(intptr_t)handle;
    return db ? (jint)ptdb_flush(db) : PTDB_ERR_IO;
}

JNIEXPORT jint JNICALL
Java_com_potdb_PotDBNative_nativeCloseWriter(JNIEnv *env, jclass clazz, jlong handle)
{
    (void)env; (void)clazz;
    PTDB *db = (PTDB *)(intptr_t)handle;
    return db ? (jint)ptdb_close(db) : PTDB_OK;
}

JNIEXPORT jint JNICALL
Java_com_potdb_PotDBNative_nativeBuildSpatialIndex(JNIEnv *env, jclass clazz, jstring filepath)
{
    (void)clazz;
    if (!filepath) return PTDB_ERR_IO;
    const char *path = (*env)->GetStringUTFChars(env, filepath, NULL);
    if (!path) return PTDB_ERR_IO;

    int rc = ptdb_build_spatial_index(path);
    (*env)->ReleaseStringUTFChars(env, filepath, path);
    return (jint)rc;
}

JNIEXPORT jint JNICALL
Java_com_potdb_PotDBNative_nativeCompact(JNIEnv *env, jclass clazz, jstring filepath)
{
    (void)clazz;
    if (!filepath) return PTDB_ERR_IO;
    const char *path = (*env)->GetStringUTFChars(env, filepath, NULL);
    if (!path) return PTDB_ERR_IO;

    int rc = ptdb_compact(path, NULL);
    (*env)->ReleaseStringUTFChars(env, filepath, path);
    return (jint)rc;
}

JNIEXPORT jlong JNICALL
Java_com_potdb_PotDBNative_nativeOpenReader(JNIEnv *env, jclass clazz, jstring filepath)
{
    (void)clazz;
    if (!filepath) return 0;
    const char *path = (*env)->GetStringUTFChars(env, filepath, NULL);
    if (!path) return 0;

    PTDBReader *reader = ptdb_reader_open(path);
    (*env)->ReleaseStringUTFChars(env, filepath, path);
    return (jlong)(intptr_t)reader;
}

JNIEXPORT void JNICALL
Java_com_potdb_PotDBNative_nativeCloseReader(JNIEnv *env, jclass clazz, jlong handle)
{
    (void)env; (void)clazz;
    PTDBReader *reader = (PTDBReader *)(intptr_t)handle;
    if (reader) ptdb_reader_close(reader);
}

JNIEXPORT jint JNICALL
Java_com_potdb_PotDBNative_nativeQuery2D(JNIEnv *env, jclass clazz,
                                         jlong handle,
                                         jlong min_time, jlong max_time,
                                         jfloat min_x, jfloat max_x,
                                         jfloat min_y, jfloat max_y,
                                         jlongArray out_ts_arr,
                                         jfloatArray out_xs_arr,
                                         jfloatArray out_ys_arr,
                                         jint max_points)
{
    (void)clazz;
    PTDBReader *reader = (PTDBReader *)(intptr_t)handle;
    if (!reader || !out_ts_arr || !out_xs_arr || !out_ys_arr || max_points <= 0) return 0;
    if (max_points > (*env)->GetArrayLength(env, out_ts_arr) ||
        max_points > (*env)->GetArrayLength(env, out_xs_arr) ||
        max_points > (*env)->GetArrayLength(env, out_ys_arr))
    {
        return 0;
    }

    jlong *ts = (*env)->GetLongArrayElements(env, out_ts_arr, NULL);
    jfloat *xs = (*env)->GetFloatArrayElements(env, out_xs_arr, NULL);
    jfloat *ys = (*env)->GetFloatArrayElements(env, out_ys_arr, NULL);
    if (!ts || !xs || !ys)
    {
        if (ts) (*env)->ReleaseLongArrayElements(env, out_ts_arr, ts, JNI_ABORT);
        if (xs) (*env)->ReleaseFloatArrayElements(env, out_xs_arr, xs, JNI_ABORT);
        if (ys) (*env)->ReleaseFloatArrayElements(env, out_ys_arr, ys, JNI_ABORT);
        return 0;
    }

    PTDBQueryRange2D range = {
        .min_time = (int64_t)min_time, .max_time = (int64_t)max_time,
        .min_x = (float)min_x, .max_x = (float)max_x,
        .min_y = (float)min_y, .max_y = (float)max_y
    };
    JniQuery2DCtx ctx = {
        .timestamps = ts, .xs = xs, .ys = ys,
        .count = 0, .max_points = max_points
    };
    ptdb_query_range_2d(reader, &range, jni_query_2d_cb, &ctx);

    (*env)->ReleaseLongArrayElements(env, out_ts_arr, ts, 0);
    (*env)->ReleaseFloatArrayElements(env, out_xs_arr, xs, 0);
    (*env)->ReleaseFloatArrayElements(env, out_ys_arr, ys, 0);
    return ctx.count;
}

JNIEXPORT jint JNICALL
Java_com_potdb_PotDBNative_nativeQuery3D(JNIEnv *env, jclass clazz,
                                         jlong handle,
                                         jlong min_time, jlong max_time,
                                         jfloat min_x, jfloat max_x,
                                         jfloat min_y, jfloat max_y,
                                         jfloat min_z, jfloat max_z,
                                         jlongArray out_ts_arr,
                                         jfloatArray out_xs_arr,
                                         jfloatArray out_ys_arr,
                                         jfloatArray out_zs_arr,
                                         jint max_points)
{
    (void)clazz;
    PTDBReader *reader = (PTDBReader *)(intptr_t)handle;
    if (!reader || !out_ts_arr || !out_xs_arr || !out_ys_arr || !out_zs_arr || max_points <= 0) return 0;
    if (max_points > (*env)->GetArrayLength(env, out_ts_arr) ||
        max_points > (*env)->GetArrayLength(env, out_xs_arr) ||
        max_points > (*env)->GetArrayLength(env, out_ys_arr) ||
        max_points > (*env)->GetArrayLength(env, out_zs_arr))
    {
        return 0;
    }

    jlong *ts = (*env)->GetLongArrayElements(env, out_ts_arr, NULL);
    jfloat *xs = (*env)->GetFloatArrayElements(env, out_xs_arr, NULL);
    jfloat *ys = (*env)->GetFloatArrayElements(env, out_ys_arr, NULL);
    jfloat *zs = (*env)->GetFloatArrayElements(env, out_zs_arr, NULL);
    if (!ts || !xs || !ys || !zs)
    {
        if (ts) (*env)->ReleaseLongArrayElements(env, out_ts_arr, ts, JNI_ABORT);
        if (xs) (*env)->ReleaseFloatArrayElements(env, out_xs_arr, xs, JNI_ABORT);
        if (ys) (*env)->ReleaseFloatArrayElements(env, out_ys_arr, ys, JNI_ABORT);
        if (zs) (*env)->ReleaseFloatArrayElements(env, out_zs_arr, zs, JNI_ABORT);
        return 0;
    }

    PTDBQueryRange3D range = {
        .min_time = (int64_t)min_time, .max_time = (int64_t)max_time,
        .min_x = (float)min_x, .max_x = (float)max_x,
        .min_y = (float)min_y, .max_y = (float)max_y,
        .min_z = (float)min_z, .max_z = (float)max_z
    };
    JniQuery3DCtx ctx = {
        .timestamps = ts, .xs = xs, .ys = ys, .zs = zs,
        .count = 0, .max_points = max_points
    };
    ptdb_query_range_3d(reader, &range, jni_query_3d_cb, &ctx);

    (*env)->ReleaseLongArrayElements(env, out_ts_arr, ts, 0);
    (*env)->ReleaseFloatArrayElements(env, out_xs_arr, xs, 0);
    (*env)->ReleaseFloatArrayElements(env, out_ys_arr, ys, 0);
    (*env)->ReleaseFloatArrayElements(env, out_zs_arr, zs, 0);
    return ctx.count;
}

JNIEXPORT jint JNICALL
Java_com_potdb_PotDBNative_nativeGetWriterDim(JNIEnv *env, jclass clazz, jlong handle)
{
    (void)env; (void)clazz;
    PTDB *db = (PTDB *)(intptr_t)handle;
    return db ? (jint)ptdb_get_dim(db) : 0;
}

JNIEXPORT jint JNICALL
Java_com_potdb_PotDBNative_nativeGetReaderDim(JNIEnv *env, jclass clazz, jlong handle)
{
    (void)env; (void)clazz;
    PTDBReader *reader = (PTDBReader *)(intptr_t)handle;
    return reader ? (jint)ptdb_reader_get_dim(reader) : 0;
}

JNIEXPORT jint JNICALL
Java_com_potdb_PotDBNative_nativeInsertND(JNIEnv *env, jclass clazz,
                                          jlong handle, jlong timestamp,
                                          jfloatArray values_arr, jint dim)
{
    (void)clazz;
    PTDB *db = (PTDB *)(intptr_t)handle;
    if (!db || !values_arr || dim < 2 || dim > PTDB_MAX_CHANNELS) return PTDB_ERR_IO;
    if (dim > (*env)->GetArrayLength(env, values_arr)) return PTDB_ERR_IO;

    jfloat *vals = (*env)->GetFloatArrayElements(env, values_arr, NULL);
    if (!vals) return PTDB_ERR_IO;

    int rc = ptdb_insert_nd(db, (int64_t)timestamp, (const float *)vals, (uint8_t)dim);
    (*env)->ReleaseFloatArrayElements(env, values_arr, vals, JNI_ABORT);
    return (jint)rc;
}

JNIEXPORT jint JNICALL
Java_com_potdb_PotDBNative_nativeInsertBatchND(JNIEnv *env, jclass clazz,
                                               jlong handle,
                                               jlongArray timestamps_arr,
                                               jfloatArray values_flat_arr,
                                               jint count, jint dim)
{
    (void)clazz;
    PTDB *db = (PTDB *)(intptr_t)handle;
    if (!db || !timestamps_arr || !values_flat_arr || count < 0 || dim < 2 || dim > PTDB_MAX_CHANNELS)
    {
        return PTDB_ERR_IO;
    }
    if (count > (*env)->GetArrayLength(env, timestamps_arr)) return PTDB_ERR_IO;
    if ((int64_t)count * (int64_t)dim > (int64_t)(*env)->GetArrayLength(env, values_flat_arr))
    {
        return PTDB_ERR_IO;
    }

    jlong *ts = (*env)->GetLongArrayElements(env, timestamps_arr, NULL);
    jfloat *vals = (*env)->GetFloatArrayElements(env, values_flat_arr, NULL);
    if (!ts || !vals)
    {
        if (ts) (*env)->ReleaseLongArrayElements(env, timestamps_arr, ts, JNI_ABORT);
        if (vals) (*env)->ReleaseFloatArrayElements(env, values_flat_arr, vals, JNI_ABORT);
        return PTDB_ERR_IO;
    }

    int rc = PTDB_OK;
    for (jint i = 0; i < count; i++)
    {
        rc = ptdb_insert_nd(db, (int64_t)ts[i],
                            (const float *)(vals + ((size_t)i * (size_t)dim)),
                            (uint8_t)dim);
        if (rc != PTDB_OK) break;
    }

    (*env)->ReleaseLongArrayElements(env, timestamps_arr, ts, JNI_ABORT);
    (*env)->ReleaseFloatArrayElements(env, values_flat_arr, vals, JNI_ABORT);
    return (jint)rc;
}

JNIEXPORT jint JNICALL
Java_com_potdb_PotDBNative_nativeQueryND(JNIEnv *env, jclass clazz,
                                         jlong handle,
                                         jlong min_time, jlong max_time,
                                         jfloat min_x, jfloat max_x,
                                         jfloat min_y, jfloat max_y,
                                         jfloat min_z, jfloat max_z,
                                         jlongArray out_ts_arr,
                                         jfloatArray out_values_flat_arr,
                                         jint max_points, jint dim)
{
    (void)clazz;
    PTDBReader *reader = (PTDBReader *)(intptr_t)handle;
    if (!reader || !out_ts_arr || !out_values_flat_arr || max_points <= 0 || dim < 2 || dim > PTDB_MAX_CHANNELS)
    {
        return 0;
    }
    if (max_points > (*env)->GetArrayLength(env, out_ts_arr)) return 0;
    if ((int64_t)max_points * (int64_t)dim > (int64_t)(*env)->GetArrayLength(env, out_values_flat_arr))
    {
        return 0;
    }

    jlong *ts = (*env)->GetLongArrayElements(env, out_ts_arr, NULL);
    jfloat *vals = (*env)->GetFloatArrayElements(env, out_values_flat_arr, NULL);
    if (!ts || !vals)
    {
        if (ts) (*env)->ReleaseLongArrayElements(env, out_ts_arr, ts, JNI_ABORT);
        if (vals) (*env)->ReleaseFloatArrayElements(env, out_values_flat_arr, vals, JNI_ABORT);
        return 0;
    }

    PTDBQueryRange3D range = {
        .min_time = (int64_t)min_time, .max_time = (int64_t)max_time,
        .min_x = (float)min_x, .max_x = (float)max_x,
        .min_y = (float)min_y, .max_y = (float)max_y,
        .min_z = (float)min_z, .max_z = (float)max_z
    };
    JniQueryNDCtx ctx = {
        .timestamps = ts, .values = vals, .dim = dim,
        .count = 0, .max_points = max_points
    };
    ptdb_query_range_nd(reader, &range, jni_query_nd_cb, &ctx);

    (*env)->ReleaseLongArrayElements(env, out_ts_arr, ts, 0);
    (*env)->ReleaseFloatArrayElements(env, out_values_flat_arr, vals, 0);
    return ctx.count;
}

JNIEXPORT jint JNICALL
Java_com_potdb_PotDBNative_nativeGetReaderTimeUnit(JNIEnv *env, jclass clazz, jlong handle)
{
    (void)env; (void)clazz;
    PTDBReader *reader = (PTDBReader *)(intptr_t)handle;
    return reader ? (jint)ptdb_reader_get_time_unit(reader) : 0;
}

JNIEXPORT jint JNICALL
Java_com_potdb_PotDBNative_nativeGetReaderCompression(JNIEnv *env, jclass clazz, jlong handle)
{
    (void)env; (void)clazz;
    PTDBReader *reader = (PTDBReader *)(intptr_t)handle;
    return reader ? (jint)ptdb_reader_get_compression(reader) : 0;
}

JNIEXPORT jint JNICALL
Java_com_potdb_PotDBNative_nativeReaderStats(JNIEnv *env, jclass clazz, jlong handle,
                                             jlongArray out_meta_arr,
                                             jfloatArray out_bounds_arr)
{
    (void)clazz;
    PTDBReader *reader = (PTDBReader *)(intptr_t)handle;
    if (!reader || !out_meta_arr || !out_bounds_arr) return PTDB_ERR_IO;
    if ((*env)->GetArrayLength(env, out_meta_arr) < 8 ||
        (*env)->GetArrayLength(env, out_bounds_arr) < 6)
    {
        return PTDB_ERR_IO;
    }

    PTDBStats s;
    int rc = ptdb_reader_stats(reader, &s);
    if (rc != PTDB_OK) return (jint)rc;

    jlong meta[8] = {
        (jlong)s.dim,
        (jlong)s.time_unit,
        (jlong)s.compression_mode,
        (jlong)s.file_bytes,
        (jlong)s.chunk_count,
        (jlong)s.point_count,
        (jlong)s.min_time,
        (jlong)s.max_time
    };
    jfloat bounds[6] = {
        (jfloat)s.min_x, (jfloat)s.max_x,
        (jfloat)s.min_y, (jfloat)s.max_y,
        (jfloat)s.min_z, (jfloat)s.max_z
    };
    (*env)->SetLongArrayRegion(env, out_meta_arr, 0, 8, meta);
    (*env)->SetFloatArrayRegion(env, out_bounds_arr, 0, 6, bounds);
    return PTDB_OK;
}

JNIEXPORT jint JNICALL
Java_com_potdb_PotDBNative_nativeReaderVerify(JNIEnv *env, jclass clazz, jlong handle)
{
    (void)env; (void)clazz;
    PTDBReader *reader = (PTDBReader *)(intptr_t)handle;
    return reader ? (jint)ptdb_reader_verify(reader) : PTDB_ERR_IO;
}
