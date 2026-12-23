package com.potdb

import java.io.Closeable

object PotDBConst {
    const val TIME_UNIT_MS = 1
    const val TIME_UNIT_SEC = 2
    const val TIME_UNIT_US = 3
    const val TIME_UNIT_NS = 4

    const val SYNC_ALWAYS = 0
    const val SYNC_NONE = 1
    const val SYNC_PERIODIC = 2

    const val COMPRESS_NONE = 0
    const val COMPRESS_DOD = 1

    const val MAX_CHANNELS = 32

    const val OK = 0
    const val ERR_IO = -1
    const val ERR_NON_MONOTONIC = -2
    const val ERR_CHECKSUM = -3
}

data class QueryRange2D(
    val minTime: Long,
    val maxTime: Long,
    val minX: Float,
    val maxX: Float,
    val minY: Float,
    val maxY: Float,
)

data class QueryRange3D(
    val minTime: Long,
    val maxTime: Long,
    val minX: Float,
    val maxX: Float,
    val minY: Float,
    val maxY: Float,
    val minZ: Float,
    val maxZ: Float,
)

class QueryResult2D(
    val count: Int,
    val timestamps: LongArray,
    val xs: FloatArray,
    val ys: FloatArray,
)

class QueryResult3D(
    val count: Int,
    val timestamps: LongArray,
    val xs: FloatArray,
    val ys: FloatArray,
    val zs: FloatArray,
)

class QueryResultND(
    val count: Int,
    val dim: Int,
    val timestamps: LongArray,
    val values: FloatArray,
)

data class PotDBStats(
    val dim: Int,
    val timeUnit: Int,
    val compressionMode: Int,
    val fileBytes: Long,
    val chunkCount: Long,
    val pointCount: Long,
    val minTime: Long,
    val maxTime: Long,
    val minX: Float,
    val maxX: Float,
    val minY: Float,
    val maxY: Float,
    val minZ: Float,
    val maxZ: Float,
)

internal object PotDBNative {
    init {
        System.loadLibrary("ptdb_jni")
    }

    external fun nativeInit(filepath: String, dim: Int, timeUnit: Int, compression: Int): Int

    external fun nativeOpenWriter(
        filepath: String,
        maxPoints: Int,
        maxTimeWindowMs: Int,
        syncMode: Int,
        syncIntervalFlushes: Int,
        enableSpatialIndex: Boolean,
    ): Long

    external fun nativeInsert2D(handle: Long, timestamp: Long, x: Float, y: Float): Int
    external fun nativeInsert3D(handle: Long, timestamp: Long, x: Float, y: Float, z: Float): Int
    external fun nativeInsertND(handle: Long, timestamp: Long, values: FloatArray, dim: Int): Int
    external fun nativeInsertBatch2D(handle: Long, timestamps: LongArray, xs: FloatArray, ys: FloatArray, count: Int): Int
    external fun nativeInsertBatch3D(handle: Long, timestamps: LongArray, xs: FloatArray, ys: FloatArray, zs: FloatArray, count: Int): Int
    external fun nativeInsertBatchND(handle: Long, timestamps: LongArray, valuesFlat: FloatArray, count: Int, dim: Int): Int
    external fun nativeGetWriterDim(handle: Long): Int
    external fun nativeGetReaderDim(handle: Long): Int
    external fun nativeGetReaderTimeUnit(handle: Long): Int
    external fun nativeGetReaderCompression(handle: Long): Int
    external fun nativeReaderStats(handle: Long, outMeta: LongArray, outBounds: FloatArray): Int
    external fun nativeReaderVerify(handle: Long): Int
    external fun nativeFlush(handle: Long): Int
    external fun nativeCloseWriter(handle: Long): Int

    external fun nativeBuildSpatialIndex(filepath: String): Int
    external fun nativeCompact(filepath: String): Int

    external fun nativeOpenReader(filepath: String): Long
    external fun nativeCloseReader(handle: Long)

    external fun nativeQuery2D(
        handle: Long,
        minTime: Long, maxTime: Long,
        minX: Float, maxX: Float,
        minY: Float, maxY: Float,
        outTs: LongArray, outXs: FloatArray, outYs: FloatArray,
        maxPoints: Int,
    ): Int

    external fun nativeQuery3D(
        handle: Long,
        minTime: Long, maxTime: Long,
        minX: Float, maxX: Float,
        minY: Float, maxY: Float,
        minZ: Float, maxZ: Float,
        outTs: LongArray, outXs: FloatArray, outYs: FloatArray, outZs: FloatArray,
        maxPoints: Int,
    ): Int

    external fun nativeQueryND(
        handle: Long,
        minTime: Long, maxTime: Long,
        minX: Float, maxX: Float,
        minY: Float, maxY: Float,
        minZ: Float, maxZ: Float,
        outTs: LongArray, outValuesFlat: FloatArray,
        maxPoints: Int, dim: Int,
    ): Int
}

object PotDB {
    fun init(
        filepath: String,
        dim: Int = 2,
        timeUnit: Int = PotDBConst.TIME_UNIT_SEC,
        compression: Int = PotDBConst.COMPRESS_DOD,
    ): Int = PotDBNative.nativeInit(filepath, dim, timeUnit, compression)

    fun buildSpatialIndex(filepath: String): Int = PotDBNative.nativeBuildSpatialIndex(filepath)

    fun compact(filepath: String): Int = PotDBNative.nativeCompact(filepath)
}

class PotDBWriter(
    filepath: String,
    maxPoints: Int = 500,
    maxTimeWindowMs: Int = 5000,
    syncMode: Int = PotDBConst.SYNC_PERIODIC,
    syncIntervalFlushes: Int = 10,
    enableSpatialIndex: Boolean = true,
) : Closeable {
    private var handle: Long = PotDBNative.nativeOpenWriter(
        filepath, maxPoints, maxTimeWindowMs, syncMode, syncIntervalFlushes, enableSpatialIndex
    )

    init {
        check(handle != 0L) { "Failed to open potDB writer at $filepath" }
    }

    val dim: Int
        get() = if (handle != 0L) PotDBNative.nativeGetWriterDim(handle) else 0

    fun insert2D(timestamp: Long, x: Float, y: Float): Int =
        PotDBNative.nativeInsert2D(handle, timestamp, x, y)

    fun insert3D(timestamp: Long, x: Float, y: Float, z: Float): Int =
        PotDBNative.nativeInsert3D(handle, timestamp, x, y, z)

    fun insertND(timestamp: Long, values: FloatArray): Int =
        PotDBNative.nativeInsertND(handle, timestamp, values, values.size)

    fun insertBatch2D(timestamps: LongArray, xs: FloatArray, ys: FloatArray): Int {
        val count = minOf(timestamps.size, xs.size, ys.size)
        return PotDBNative.nativeInsertBatch2D(handle, timestamps, xs, ys, count)
    }

    fun insertBatch3D(timestamps: LongArray, xs: FloatArray, ys: FloatArray, zs: FloatArray): Int {
        val count = minOf(timestamps.size, xs.size, ys.size, zs.size)
        return PotDBNative.nativeInsertBatch3D(handle, timestamps, xs, ys, zs, count)
    }

    fun insertBatchND(timestamps: LongArray, valuesFlat: FloatArray, dim: Int): Int {
        require(dim in 2..PotDBConst.MAX_CHANNELS) { "Invalid dimension: $dim" }
        val count = minOf(timestamps.size, valuesFlat.size / dim)
        return PotDBNative.nativeInsertBatchND(handle, timestamps, valuesFlat, count, dim)
    }

    fun flush(): Int = PotDBNative.nativeFlush(handle)

    override fun close() {
        if (handle != 0L) {
            PotDBNative.nativeCloseWriter(handle)
            handle = 0L
        }
    }
}

class PotDBReader(filepath: String) : Closeable {
    private var handle: Long = PotDBNative.nativeOpenReader(filepath)

    init {
        check(handle != 0L) { "Failed to open potDB reader at $filepath" }
    }

    fun query2D(range: QueryRange2D, maxPoints: Int = 100_000): QueryResult2D {
        val ts = LongArray(maxPoints)
        val xs = FloatArray(maxPoints)
        val ys = FloatArray(maxPoints)
        val count = PotDBNative.nativeQuery2D(
            handle,
            range.minTime, range.maxTime,
            range.minX, range.maxX,
            range.minY, range.maxY,
            ts, xs, ys, maxPoints,
        )
        return QueryResult2D(count, ts, xs, ys)
    }

    fun query3D(range: QueryRange3D, maxPoints: Int = 100_000): QueryResult3D {
        val ts = LongArray(maxPoints)
        val xs = FloatArray(maxPoints)
        val ys = FloatArray(maxPoints)
        val zs = FloatArray(maxPoints)
        val count = PotDBNative.nativeQuery3D(
            handle,
            range.minTime, range.maxTime,
            range.minX, range.maxX,
            range.minY, range.maxY,
            range.minZ, range.maxZ,
            ts, xs, ys, zs, maxPoints,
        )
        return QueryResult3D(count, ts, xs, ys, zs)
    }

    val dim: Int
        get() = if (handle != 0L) PotDBNative.nativeGetReaderDim(handle) else 0

    val timeUnit: Int
        get() = if (handle != 0L) PotDBNative.nativeGetReaderTimeUnit(handle) else 0

    val compression: Int
        get() = if (handle != 0L) PotDBNative.nativeGetReaderCompression(handle) else 0

    fun stats(): PotDBStats? {
        if (handle == 0L) return null
        val meta = LongArray(8)
        val bounds = FloatArray(6)
        if (PotDBNative.nativeReaderStats(handle, meta, bounds) != PotDBConst.OK) return null
        return PotDBStats(
            dim = meta[0].toInt(),
            timeUnit = meta[1].toInt(),
            compressionMode = meta[2].toInt(),
            fileBytes = meta[3],
            chunkCount = meta[4],
            pointCount = meta[5],
            minTime = meta[6],
            maxTime = meta[7],
            minX = bounds[0],
            maxX = bounds[1],
            minY = bounds[2],
            maxY = bounds[3],
            minZ = bounds[4],
            maxZ = bounds[5],
        )
    }

    fun verify(): Int =
        if (handle != 0L) PotDBNative.nativeReaderVerify(handle) else PotDBConst.ERR_IO

    fun queryND(range: QueryRange3D, maxPoints: Int = 100_000): QueryResultND {
        val d = dim
        require(d in 2..32) { "Invalid database dimension: $d" }
        val ts = LongArray(maxPoints)
        val vals = FloatArray(maxPoints * d)
        val count = PotDBNative.nativeQueryND(
            handle,
            range.minTime, range.maxTime,
            range.minX, range.maxX,
            range.minY, range.maxY,
            range.minZ, range.maxZ,
            ts, vals, maxPoints, d,
        )
        return QueryResultND(count, d, ts, vals)
    }

    override fun close() {
        if (handle != 0L) {
            PotDBNative.nativeCloseReader(handle)
            handle = 0L
        }
    }
}
