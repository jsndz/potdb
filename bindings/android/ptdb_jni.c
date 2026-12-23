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
