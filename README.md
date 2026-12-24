<div align="center">
  <img src="logo.svg" alt="potDB Logo" width="100" height="100" />
  <h1>potDB (PTDB)</h1>
  <p><strong>Lightweight, Append-Only On-Disk Spatial Time-Series Database in Pure C99</strong></p>
  <p>
    <a href="https://github.com/jaisondz/potdb/actions"><img src="https://img.shields.io/badge/CI-Passing-brightgreen.svg" alt="CI Status" /></a>
    <a href="LICENSE"><img src="https://img.shields.io/badge/License-MIT-blue.svg" alt="License: MIT" /></a>
    <img src="https://img.shields.io/badge/Standard-C99-orange.svg" alt="Standard: C99" />
    <img src="https://img.shields.io/badge/Dependencies-Zero%20(POSIX)-success.svg" alt="Zero Dependencies" />
  </p>
</div>

**potDB** is a lightweight, append-only spatial time-series storage engine written in standard POSIX C99. It is designed for recording, streaming, and querying high-frequency 2D, 3D, and multi-channel telemetry (up to **32 channels**, `PTDB_VERSION = 2`):

```text
timestamp -> (x, y)  |  (x, y, z)  |  (v[0], v[1], ..., v[dim - 1])   (2 <= dim <= 32)
```

---

## Key Features

- **Multi-Channel Schema (`v2`, 2..32 Channels)**: Unified 52-byte `ChunkHeader` supports 2D, 3D, and up to `PTDB_MAX_CHANNELS` (32) float channels per timestamp. The first 3 channels (`x, y, z`) are spatially indexed while extra channels are stored and compressed alongside them.
- **Chunked Append-Only Architecture**: Samples accumulate in an in-memory buffer and flush sequentially as immutable chunks. No in-place overwrites, eliminating lock contention and file fragmentation.
- **Strict Byte-Level Serialization**: Little-endian encoders and decoders prevent unaligned memory faults (`SIGBUS`) and ensure cross-platform portability across ARM and x86.
- **Configurable Durability Modes**:
  - `PTDB_SYNC_ALWAYS` *(Default)*: Calls `fsync()` on every chunk flush for maximum durability.
  - `PTDB_SYNC_PERIODIC`: Amortizes `fsync()` every *N* flushes (e.g., every 10 or 20) to balance throughput with crash resilience.
  - `PTDB_SYNC_NONE`: Bypasses `fsync()`, delegating writeback to the OS Page Cache for maximum ingestion rates.
- **Optional Compression (`PTDB_COMPRESS_DOD`)**: Delta-of-Delta (DoD) timestamp encoding paired with XOR floating-point coordinate compression (with automatic raw fallback).
- **Sidecar Indexes**:
  - **Time Index (`.db.idx`)**: Binary-searchable `(start_time, end_time) -> offset` index with automatic rebuild on mismatch.
  - **STR R-Tree Spatial Index (`.db.sidx`)**: Bottom-up Sort-Tile-Recursive R-Tree over chunk MBRs for fast bounding-box queries, plus tail scanning for live writes.
- **Lifecycle Management**: Single-file compaction (`ptdb_compact`) and directory-backed multi-segment stores with size/duration rotation and TTL retention (`ptdb_store_init`, `ptdb_enforce_retention`).
- **Data Integrity & Crash Recovery**: Every chunk is verified with a thread-safe, precomputed IEEE 802.3 CRC-32 checksum. Torn writes are detected and truncated via `ftruncate()` on reopen. Exclusive writer locking via `flock()`.
- **Zero Third-Party Dependencies**: Pure POSIX C99 with ready-to-use **Android (Kotlin/JNI `.aar`)** and **Web (WASM)** bindings.

---

## Repository Layout

```text
include/ptdb.h         # Public C ABI
src/
  core/                # Binary format, CRC-32, DoD+XOR codec
  index/               # Sidecar time (.idx) and STR R-Tree spatial (.sidx) indexes
  engine/              # Chunked writer & reader
  lifecycle/           # Compaction, segment rotation, retention (MANIFEST)
  main.c               # CLI tool
bindings/
  android/             # Gradle Android Library (potdb-android-*.aar) + JNI/Kotlin
  wasm/                # @potdb/wasm (potdb.wasm, potdb.js, potdb_client.js)
examples/quickstart.c  # Minimal C API example
tests/                 # Unit, edge-case, and stress test suites
bench/                 # Standardized benchmark scripts
```

---

## Quickstart

### Build & Test

```bash
# Build the CLI binary (potdb) and static library (build/libptdb.a)
make

# Build shared library (build/libptdb.so)
make shared

# Run the test suites
make test
make edge
make stress
make all_tests

# Build WebAssembly bundle (requires Emscripten)
make wasm

# Run standardized benchmark (isolated to 4GB RAM & 2 vCPU cores)
make bench

# Compare latest benchmark against baseline
make bench-compare

# Clean build artifacts
make clean
```

---

## CLI Usage

```bash
# Initialize a 2D, 3D, or multi-channel (2..32) database
./potdb positions_2d.db init 2
./potdb positions_3d.db init 3
./potdb imu_6ch.db init 6

# Insert a point (optional --sync=always|periodic|none)
./potdb positions_2d.db --sync=periodic insert 1700000000 12.34 56.78
./potdb imu_6ch.db insert 1700000000 1.0 2.0 3.0 0.1 0.2 0.3

# Stream points from stdin
cat << 'EOF' | ./potdb positions_2d.db
1700000000 10.0 20.0
1700000010 10.5 20.5
1700000020 11.0 21.0
EOF

# Spatiotemporal range query: query <min_time> <max_time> <min_x> <max_x> <min_y> <max_y> [min_z max_z]
./potdb positions_2d.db query 1700000000 1700003600 10.0 50.0 -20.0 20.0

# Inspect header, indexes, chunk count, and verify CRC-32 integrity
./potdb positions_2d.db stats

# Dump all chunks and points
./potdb positions_2d.db dump

# Compact fragmented chunks into full-sized chunks
./potdb positions_2d.db compact
```

---

## C API Quick Example

Include [`include/ptdb.h`](include/ptdb.h) and link `build/libptdb.a` (see also [`examples/quickstart.c`](examples/quickstart.c)):

```c
#include "ptdb.h"

int main(void) {
    // 1. Initialize file schema
    ptdb_init("telemetry.db", 2, PTDB_TIME_UNIT_MS);

    // 2. Open writer with configuration
    PTDBConfig config = {
        .max_points = 500,
        .max_time_window_ms = 5000,
        .sync_mode = PTDB_SYNC_ALWAYS
    };
    PTDB *db = ptdb_open("telemetry.db", &config);

    // 3. Ingest points
    ptdb_insert_2d(db, 1700000000, 12.34f, 56.78f);
    ptdb_insert_2d(db, 1700000001, 12.35f, 56.79f);

    // 4. Close database (flushes remaining buffer and syncs)
    ptdb_close(db);

    return 0;
}
```

---

## Bindings & Releases

Prebuilt artifacts are automatically built and published on every `v*` tag:

- **Android (Kotlin / JNI)** — Published to **Maven Central** (`io.github.jsndz:potdb-android`) and attached to GitHub Releases as `potdb-android-<version>.aar` (`arm64-v8a`, `armeabi-v7a`, `x86_64`, 16 KB page-size aligned for Android 15+). See [`bindings/android/README.md`](bindings/android/README.md).
  ```kotlin
  dependencies {
      implementation("io.github.jsndz:potdb-android:0.2.0")
  }
  ```
- **Web (WebAssembly)** — `potdb-wasm-<version>.tar.gz` (`@potdb/wasm`, ~59 KB `.wasm`, ES-module loader with `IDBFS` persistence). See [`wasm.md`](wasm.md) and [`bindings/wasm/potdb_client.js`](bindings/wasm/potdb_client.js).
- **Architecture & Channels (`v2`)** — See [`explain.md`](explain.md) for the module-by-module walkthrough.

---

## Performance Highlights

*Benchmarks executed on AMD Ryzen 7 7840HS, NVMe PCIe Gen 4 SSD, Linux:*

| Chunk Buffer (`max_points`) | `SYNC_ALWAYS` (`fsync`) | `SYNC_PERIODIC` (*N*=10) | `SYNC_NONE` (Page Cache) |
| :--- | :--- | :--- | :--- |
| **500** *(Default)* | 96,668 pts/sec | 813,048 pts/sec | **4,365,202 pts/sec** |
| **1,000** | 188,119 pts/sec | 1,385,184 pts/sec | **4,611,279 pts/sec** |
| **5,000** | 774,522 pts/sec | 3,252,558 pts/sec | **5,492,982 pts/sec** |

- **Sequential Scan & Validation**: **17.2 Million points/sec** (263 MB/sec) with full on-the-fly CRC-32 verification.
- **In-Memory Accessor Latency**: **~10.7 ns/point** for 2D points.

---

## Community & Contributing

- **Contributing Guide**: [`CONTRIBUTING.md`](CONTRIBUTING.md)
- **Code of Conduct**: [`CODE_OF_CONDUCT.md`](CODE_OF_CONDUCT.md)
- **Security Policy**: [`SECURITY.md`](SECURITY.md)
- **Changelog**: [`CHANGELOG.md`](CHANGELOG.md)

---

## License

potDB is open-source software licensed under the **[MIT License](LICENSE)**.  
Copyright (c) 2026 Jaison.
