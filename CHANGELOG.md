# Changelog

All notable changes to **potDB** will be documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.0.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

---

## [Unreleased]

---

## [0.3.0] - 2026-12-24

### Added
- **Reader inspection & integrity APIs (`include/ptdb.h`, `src/engine/reader.c`):**
  - `ptdb_reader_get_time_unit()` and `ptdb_reader_get_compression()` metadata accessors.
  - `ptdb_reader_stats()` (`PTDBStats`) — fast chunk-header-only scan returning file size, chunk/point counts, time range, and overall `x/y/z` MBR without decompressing payloads.
  - `ptdb_reader_verify()` — full CRC-32 integrity check across all chunks returning `PTDB_OK` or `PTDB_ERR_CHECKSUM`.
- **Bindings updated:** Exposed `timeUnit`, `compression`, `stats()` (`PotDBStats`), and `verify()` in Android JNI/Kotlin (`bindings/android/`) and `getTimeUnit`, `getCompression`, `getStats`, and `verify` in WASM (`bindings/wasm/`, `Makefile`).
- **Edge Test 13:** Added tests for empty/compressed stats, metadata accessors, and CRC-32 corruption detection via `ptdb_reader_verify()`.

---

## [0.2.0] - 2026-12-23

### Added
- **Multi-channel schema (`PTDB_VERSION = 2`, `PTDB_MAX_CHANNELS = 32`):** Support for `2..32` float channels per timestamp (`ptdb_insert_nd`, `ptdb_get_point_nd`, `ptdb_query_range_nd`).
- **Multi-channel rotated directory stores:** Added `lifecycle_store_insert_nd()` and `lifecycle_store_query_nd()` so directory-backed stores support all `2..32` channels.
- **Multi-channel bindings & CLI:** Added `insertBatchND` / `queryBoxND` in `bindings/wasm/` (and `Makefile` exports), ND JNI methods in `bindings/android/ptdb_jni.c`, and multi-channel support in `src/main.c`.
- **Edge Test 12:** Added multi-channel roundtrip, compaction, schema-mismatch, and `v1` rejection tests in `tests/test_edge_cases.c`.
- **Architecture guide:** Added `explain.md` documenting the `v2` channel changes across all modules.

### Changed
- **Breaking (File Format `v1` → `v2`):** Unified `ChunkHeader2D` (44 B) and `ChunkHeader3D` (52 B) into a single 52-byte `ChunkHeader` with `ptdb_point_stride(dim)`. Older `v1` files are explicitly rejected.
- Expanded Gorilla Float XOR per-axis state in `src/core/codec.c` from 3 axes to `PTDB_MAX_CHANNELS` (32).
- Simplified `src/index/index.c` and `src/index/spatial_index.c` to read the unified 52-byte `ChunkHeader` without `dim` branching.
- Updated `README.md` for `v2` multi-channel support.

### Fixed
- Added bounds checking in `PotDBClient.insertBatchND()` (`bindings/wasm/potdb_client.js`) to reject short value arrays before copying into WASM memory.
- Removed unused mode bits from `open(filepath, O_RDWR)` in `src/engine/writer.c` (eliminates Android NDK Clang fortify warning).

---

## [0.1.0] - 2026-12-22

Initial public release of **potDB**.

### Added
- Core sequential append-only chunk storage architecture with dual flush triggers (`max_points`, `max_time_window_ms`).
- 2D (`timestamp, x, y`) and 3D (`timestamp, x, y, z`) spatial telemetry support with explicit little-endian byte serialization.
- Two-level spatiotemporal range queries with chunk-header skipping (`ptdb_query_range_2d`, `ptdb_query_range_3d`) and buffer-based helpers (`ptdb_query_buffer_2d`, `ptdb_query_buffer_3d`).
- Three configurable durability modes: `PTDB_SYNC_ALWAYS`, `PTDB_SYNC_PERIODIC`, and `PTDB_SYNC_NONE`.
- **Sidecar Time Index (`.db.idx`):** Binary-searchable `(start_time, end_time) -> offset` index cached inside `PTDBReader` with automatic rebuild on mismatch.
- **STR R-Tree Spatial Index (`.db.sidx`):** Opt-in flat Sort-Tile-Recursive R-Tree over chunk MBRs with `indexed_db_end` tail-scan safety for concurrent live writers.
- **Compression (`PTDB_COMPRESS_DOD`):** Pure C99 Delta-of-Delta timestamp bit-packing paired with Gorilla Float XOR coordinate compression (with raw fallback).
- **Lifecycle Management:** Single-file compaction (`ptdb_compact`), directory-backed multi-segment stores with size/duration rotation, and `O(1)` TTL retention (`MANIFEST` + `unlink()`).
- **Data Integrity & Crash Recovery:** Streaming IEEE 802.3 CRC-32 checksums covering chunk header and payload, `sync_parent_directory` durability on `ptdb_init`, torn-chunk repair (`ftruncate`) on `ptdb_open`, exclusive writer `flock()`, and `ptdb_poll()`.
- **Platform Bindings & Releases:** Android (Kotlin/JNI `.aar`, 16 KB page-size aligned) and WebAssembly (`@potdb/wasm`, ES module + `IDBFS`) bindings with GitHub Release workflows, plus `make shared` (`build/libptdb.so`).
- **CLI & Verification:** `stats`/`inspect`, `compact`, and `--sync=always|periodic|none` flags; unit, edge-case, and stress test suites; and standardized benchmark harness.

### Fixed
- Separated colliding error codes: `PTDB_ERR_NON_MONOTONIC = -2` and `PTDB_ERR_CHECKSUM = -3`.
- Resolved memory leaks across engine error and close paths.
- Guarded directory `fsync(dir_fd)` under `#ifndef __EMSCRIPTEN__` for WASM compatibility.

### Changed
- Reorganized `src/` into layered modules: `core/`, `index/`, `engine/`, `lifecycle/`.
