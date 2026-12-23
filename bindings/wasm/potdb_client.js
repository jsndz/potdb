/*
 * Thin ES-module JS client for potDB WASM.
 *
 * Works in both the browser main thread and Web Workers.
 * Uses Emscripten IDBFS for persistent storage and SoA typed-array views
 * over bindings/wasm/wasm_api.c with zero C struct packing in JS.
 */

export const PTDB_TIME_UNIT = {
  MS: 1,
  SEC: 2,
  US: 3,
  NS: 4,
};

export const PTDB_SYNC = {
  ALWAYS: 0,
  NONE: 1,
  PERIODIC: 2,
};

export const PTDB_COMPRESS = {
  NONE: 0,
  DOD: 1,
};

export class PotDBClient {
  constructor(module) {
    this.mod = module;
    this.fs = module.FS;
    this.idbMounted = false;
  }

  static async load(createPotDB) {
    const mod = await createPotDB();
    return new PotDBClient(mod);
  }

  mountIDBFS(dir = "/data") {
    try {
      this.fs.mkdir(dir);
    } catch (_) {
      // Directory already exists.
    }
    this.fs.mount(this.fs.filesystems.IDBFS, {}, dir);
    this.idbMounted = true;
  }

  restore() {
    return new Promise((resolve, reject) => {
      if (!this.idbMounted) return reject(new Error("Call mountIDBFS() first"));
      this.fs.syncfs(true, (err) => (err ? reject(err) : resolve()));
    });
  }

  persist() {
    return new Promise((resolve, reject) => {
      if (!this.idbMounted) return reject(new Error("Call mountIDBFS() first"));
      this.fs.syncfs(false, (err) => (err ? reject(err) : resolve()));
    });
  }

  initDB(path, dim = 2, timeUnit = PTDB_TIME_UNIT.SEC, compression = PTDB_COMPRESS.DOD) {
    return this.mod.ccall(
      "ptdb_init_ex",
      "number",
      ["string", "number", "number", "number"],
      [path, dim, timeUnit, compression]
    );
  }

  openWriter(path, opts = {}) {
    const {
      maxPoints = 500,
      maxTimeWindowMs = 5000,
      syncMode = PTDB_SYNC.NONE,
      enableSpatialIndex = true,
    } = opts;
    return this.mod.ccall(
      "ptdb_wasm_open",
      "number",
      ["string", "number", "number", "number", "number"],
      [path, maxPoints, maxTimeWindowMs, syncMode, enableSpatialIndex ? 1 : 0]
    );
  }

  insertBatch2D(db, timestamps, xs, ys) {
    const n = timestamps.length;
    const tArr = timestamps instanceof BigInt64Array ? timestamps : BigInt64Array.from(timestamps, BigInt);
    const xArr = xs instanceof Float32Array ? xs : Float32Array.from(xs);
    const yArr = ys instanceof Float32Array ? ys : Float32Array.from(ys);

    const tPtr = this.mod._malloc(n * 8);
    const xPtr = this.mod._malloc(n * 4);
    const yPtr = this.mod._malloc(n * 4);
    try {
      this.mod.HEAP64.set(tArr, tPtr >> 3);
      this.mod.HEAPF32.set(xArr, xPtr >> 2);
      this.mod.HEAPF32.set(yArr, yPtr >> 2);
      return this.mod._ptdb_wasm_insert_batch_2d(db, tPtr, xPtr, yPtr, n);
    } finally {
      this.mod._free(tPtr);
      this.mod._free(xPtr);
      this.mod._free(yPtr);
    }
  }

  insertBatch3D(db, timestamps, xs, ys, zs) {
    const n = timestamps.length;
    const tArr = timestamps instanceof BigInt64Array ? timestamps : BigInt64Array.from(timestamps, BigInt);
    const xArr = xs instanceof Float32Array ? xs : Float32Array.from(xs);
    const yArr = ys instanceof Float32Array ? ys : Float32Array.from(ys);
    const zArr = zs instanceof Float32Array ? zs : Float32Array.from(zs);

    const tPtr = this.mod._malloc(n * 8);
    const xPtr = this.mod._malloc(n * 4);
    const yPtr = this.mod._malloc(n * 4);
    const zPtr = this.mod._malloc(n * 4);
    try {
      this.mod.HEAP64.set(tArr, tPtr >> 3);
      this.mod.HEAPF32.set(xArr, xPtr >> 2);
      this.mod.HEAPF32.set(yArr, yPtr >> 2);
      this.mod.HEAPF32.set(zArr, zPtr >> 2);
      return this.mod._ptdb_wasm_insert_batch_3d(db, tPtr, xPtr, yPtr, zPtr, n);
    } finally {
      this.mod._free(tPtr);
      this.mod._free(xPtr);
      this.mod._free(yPtr);
      this.mod._free(zPtr);
    }
  }

  insertBatchND(db, timestamps, valuesFlat, dim) {
    const n = timestamps.length;
    const tArr = timestamps instanceof BigInt64Array ? timestamps : BigInt64Array.from(timestamps, BigInt);
    const vArr = valuesFlat instanceof Float32Array ? valuesFlat : Float32Array.from(valuesFlat);
    if (vArr.length < n * dim) {
      throw new RangeError(`Expected at least ${n * dim} channel values, got ${vArr.length}`);
    }

    const tPtr = this.mod._malloc(n * 8);
    const vPtr = this.mod._malloc(n * dim * 4);
    try {
      this.mod.HEAP64.set(tArr, tPtr >> 3);
      this.mod.HEAPF32.set(vArr.subarray(0, n * dim), vPtr >> 2);
      return this.mod._ptdb_wasm_insert_batch_nd(db, tPtr, vPtr, n, dim);
    } finally {
      this.mod._free(tPtr);
      this.mod._free(vPtr);
    }
  }

  queryBoxND(reader, range, dim, maxPoints = 100000) {
    const tPtr = this.mod._malloc(maxPoints * 8);
    const vPtr = this.mod._malloc(maxPoints * dim * 4);
    try {
      const count = this.mod._ptdb_wasm_query_nd(
        reader,
        BigInt(range.minTime),
        BigInt(range.maxTime),
        range.minX,
        range.maxX,
        range.minY,
        range.maxY,
        range.minZ ?? 0,
        range.maxZ ?? 0,
        tPtr,
        vPtr,
        maxPoints,
        dim
      );
      return {
        count,
        dim,
        timestamps: this.mod.HEAP64.slice(tPtr >> 3, (tPtr >> 3) + count),
        values: this.mod.HEAPF32.slice(vPtr >> 2, (vPtr >> 2) + count * dim),
      };
    } finally {
      this.mod._free(tPtr);
      this.mod._free(vPtr);
    }
  }

  flush(db) {
    return this.mod._ptdb_flush(db);
  }

  closeWriter(db) {
    return this.mod._ptdb_close(db);
  }

  buildSpatialIndex(path) {
    return this.mod.ccall("ptdb_build_spatial_index", "number", ["string"], [path]);
  }

  compact(path) {
    return this.mod.ccall("ptdb_compact", "number", ["string", "number"], [path, 0]);
  }

  openReader(path) {
    return this.mod.ccall("ptdb_reader_open", "number", ["string"], [path]);
  }

  closeReader(reader) {
    this.mod._ptdb_reader_close(reader);
  }

  getTimeUnit(reader) {
    return this.mod._ptdb_reader_get_time_unit(reader);
  }

  getCompression(reader) {
    return this.mod._ptdb_reader_get_compression(reader);
  }

  verify(reader) {
    return this.mod._ptdb_reader_verify(reader);
  }

  getStats(reader) {
    const metaPtr = this.mod._malloc(8 * 8);
    const boundsPtr = this.mod._malloc(6 * 4);
    try {
      const rc = this.mod._ptdb_wasm_stats(reader, metaPtr, boundsPtr);
      if (rc !== 0) return null;
      const meta = this.mod.HEAP64.subarray(metaPtr >> 3, (metaPtr >> 3) + 8);
      const b = this.mod.HEAPF32.subarray(boundsPtr >> 2, (boundsPtr >> 2) + 6);
      return {
        dim: Number(meta[0]),
        timeUnit: Number(meta[1]),
        compressionMode: Number(meta[2]),
        fileBytes: Number(meta[3]),
        chunkCount: Number(meta[4]),
        pointCount: Number(meta[5]),
        minTime: meta[6],
        maxTime: meta[7],
        minX: b[0],
        maxX: b[1],
        minY: b[2],
        maxY: b[3],
        minZ: b[4],
        maxZ: b[5],
      };
    } finally {
      this.mod._free(metaPtr);
      this.mod._free(boundsPtr);
    }
  }

  queryBox2D(reader, range, maxPoints = 100000) {
    const tPtr = this.mod._malloc(maxPoints * 8);
    const xPtr = this.mod._malloc(maxPoints * 4);
    const yPtr = this.mod._malloc(maxPoints * 4);
    try {
      const count = this.mod._ptdb_wasm_query_2d(
        reader,
        BigInt(range.minTime),
        BigInt(range.maxTime),
        range.minX,
        range.maxX,
        range.minY,
        range.maxY,
        tPtr,
        xPtr,
        yPtr,
        maxPoints
      );
      return {
        count,
        timestamps: this.mod.HEAP64.slice(tPtr >> 3, (tPtr >> 3) + count),
        xs: this.mod.HEAPF32.slice(xPtr >> 2, (xPtr >> 2) + count),
        ys: this.mod.HEAPF32.slice(yPtr >> 2, (yPtr >> 2) + count),
      };
    } finally {
      this.mod._free(tPtr);
      this.mod._free(xPtr);
      this.mod._free(yPtr);
    }
  }

  queryBox3D(reader, range, maxPoints = 100000) {
    const tPtr = this.mod._malloc(maxPoints * 8);
    const xPtr = this.mod._malloc(maxPoints * 4);
    const yPtr = this.mod._malloc(maxPoints * 4);
    const zPtr = this.mod._malloc(maxPoints * 4);
    try {
      const count = this.mod._ptdb_wasm_query_3d(
        reader,
        BigInt(range.minTime),
        BigInt(range.maxTime),
        range.minX,
        range.maxX,
        range.minY,
        range.maxY,
        range.minZ,
        range.maxZ,
        tPtr,
        xPtr,
        yPtr,
        zPtr,
        maxPoints
      );
      return {
        count,
        timestamps: this.mod.HEAP64.slice(tPtr >> 3, (tPtr >> 3) + count),
        xs: this.mod.HEAPF32.slice(xPtr >> 2, (xPtr >> 2) + count),
        ys: this.mod.HEAPF32.slice(yPtr >> 2, (yPtr >> 2) + count),
        zs: this.mod.HEAPF32.slice(zPtr >> 2, (zPtr >> 2) + count),
      };
    } finally {
      this.mod._free(tPtr);
      this.mod._free(xPtr);
      this.mod._free(yPtr);
      this.mod._free(zPtr);
    }
  }

  exportFile(path) {
    return this.fs.readFile(path);
  }

  importFile(path, bytes) {
    this.fs.writeFile(path, bytes);
  }
}
