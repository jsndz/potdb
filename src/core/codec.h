/*
 * codec.h — Chunk payload compression & decompression API (Gorilla DoD).
 *
 * Compresses monotonic int64_t timestamps using Gorilla Delta-of-Delta bit-packing
 * while keeping coordinates contiguous and byte-aligned.
 */
#ifndef PTDB_CODEC_H
#define PTDB_CODEC_H

#include "ptdb.h"

size_t codec_max_compressed_size(uint8_t dim, uint16_t count);

size_t codec_compress_chunk(uint8_t dim, uint16_t count,
                            const uint8_t *in_points, size_t point_stride,
                            uint8_t *out_buf, size_t out_cap);

int codec_decompress_chunk(uint8_t dim, uint16_t count, int64_t start_time,
                           const uint8_t *in_buf, size_t in_len,
                           uint8_t *out_points, size_t point_stride);

#endif
