/*
 * codec.c — Gorilla Delta-of-Delta (DoD) timestamp compression codec.
 *
 * Compressed chunk payload layout:
 *   [4B: ts_bytes] [ts_bytes: delta_1 (8B) + DoD bit-stream] [count * (8B|12B) coords]
 */
#include "codec.h"
#include "format.h"
#include <string.h>

typedef struct {
    uint8_t *buf;
    size_t   cap;
    size_t   byte_pos;
    uint8_t  bit_pos;
} BitWriter;

typedef struct {
    const uint8_t *buf;
    size_t         len;
    size_t         byte_pos;
    uint8_t        bit_pos;
} BitReader;

static void bw_write_bit(BitWriter *bw, uint8_t bit)
{
    if (bw->byte_pos >= bw->cap) return;
    if (bit) bw->buf[bw->byte_pos] |= (uint8_t)(1U << (7 - bw->bit_pos));
    bw->bit_pos++;
    if (bw->bit_pos == 8)
    {
        bw->byte_pos++;
        bw->bit_pos = 0;
    }
}

static void bw_write_bits(BitWriter *bw, uint64_t val, uint8_t num_bits)
{
    for (int i = (int)num_bits - 1; i >= 0; i--)
    {
        bw_write_bit(bw, (uint8_t)((val >> i) & 1ULL));
    }
}

static int br_read_bit(BitReader *br, uint8_t *bit_out)
{
    if (br->byte_pos >= br->len) return -1;
    *bit_out = (uint8_t)((br->buf[br->byte_pos] >> (7 - br->bit_pos)) & 1U);
    br->bit_pos++;
    if (br->bit_pos == 8)
    {
        br->byte_pos++;
        br->bit_pos = 0;
    }
    return 0;
}

static int br_read_bits(BitReader *br, uint8_t num_bits, uint64_t *val_out)
{
    uint64_t val = 0;
    for (uint8_t i = 0; i < num_bits; i++)
    {
        uint8_t bit = 0;
        if (br_read_bit(br, &bit) != 0) return -1;
        val = (val << 1) | (uint64_t)bit;
    }
    *val_out = val;
    return 0;
}

size_t codec_max_compressed_size(uint8_t dim, uint16_t count)
{
    size_t coord_bytes = (dim == 2) ? 8 : 12;
    size_t max_ts_bytes = 8 + (((size_t)count * 68 + 7) / 8);
    return 4 + max_ts_bytes + ((size_t)count * coord_bytes);
}

size_t codec_compress_chunk(uint8_t dim, uint16_t count,
                            const uint8_t *in_points, size_t point_stride,
                            uint8_t *out_buf, size_t out_cap)
{
    if (count == 0 || !in_points || !out_buf) return 0;

    size_t coord_bytes = (dim == 2) ? 8 : 12;
    if (out_cap < 4 + ((size_t)count * coord_bytes)) return 0;

    uint32_t ts_bytes = 0;
    if (count >= 2)
    {
        if (out_cap < 12) return 0;
        int64_t t0 = (int64_t)get_le64(in_points + 0);
        int64_t t1 = (int64_t)get_le64(in_points + point_stride);
        uint64_t prev_delta = (uint64_t)(t1 - t0);
        put_le64(out_buf + 4, prev_delta);

        BitWriter bw = {
            .buf = out_buf + 12,
            .cap = out_cap - 12,
            .byte_pos = 0,
            .bit_pos = 0
        };
        if (bw.cap > 0) memset(bw.buf, 0, bw.cap);

        int64_t prev_ts = t1;
        for (uint16_t i = 2; i < count; i++)
        {
            int64_t cur_ts = (int64_t)get_le64(in_points + ((size_t)i * point_stride));
            uint64_t delta = (uint64_t)(cur_ts - prev_ts);
            int64_t dod = (int64_t)(delta - prev_delta);

            if (dod == 0)
            {
                bw_write_bit(&bw, 0);
            }
            else if (dod >= -63 && dod <= 64)
            {
                bw_write_bits(&bw, 0x02, 2);
                bw_write_bits(&bw, (uint64_t)(dod + 63), 7);
            }
            else if (dod >= -255 && dod <= 256)
            {
                bw_write_bits(&bw, 0x06, 3);
                bw_write_bits(&bw, (uint64_t)(dod + 255), 9);
            }
            else if (dod >= -2047 && dod <= 2048)
            {
                bw_write_bits(&bw, 0x0E, 4);
                bw_write_bits(&bw, (uint64_t)(dod + 2047), 12);
            }
            else
            {
                bw_write_bits(&bw, 0x0F, 4);
                bw_write_bits(&bw, (uint64_t)dod, 64);
            }

            prev_delta = delta;
            prev_ts = cur_ts;
        }

        size_t dod_bytes = bw.byte_pos + (bw.bit_pos > 0 ? 1 : 0);
        ts_bytes = (uint32_t)(8 + dod_bytes);
    }

    size_t total_len = 4 + (size_t)ts_bytes + ((size_t)count * coord_bytes);
    if (total_len > out_cap) return 0;

    put_le32(out_buf, ts_bytes);

    uint8_t *coord_dst = out_buf + 4 + ts_bytes;
    for (uint16_t i = 0; i < count; i++)
    {
        memcpy(coord_dst + ((size_t)i * coord_bytes),
               in_points + ((size_t)i * point_stride) + 8,
               coord_bytes);
    }

    return total_len;
}

int codec_decompress_chunk(uint8_t dim, uint16_t count, int64_t start_time,
                           const uint8_t *in_buf, size_t in_len,
                           uint8_t *out_points, size_t point_stride)
{
    if (count == 0 || !in_buf || !out_points || in_len < 4) return -1;

    uint32_t ts_bytes = get_le32(in_buf);
    size_t coord_bytes = (dim == 2) ? 8 : 12;
    if (4 + (size_t)ts_bytes + ((size_t)count * coord_bytes) != in_len) return -1;

    put_le64(out_points + 0, (uint64_t)start_time);

    if (count >= 2)
    {
        if (ts_bytes < 8) return -1;
        uint64_t prev_delta = get_le64(in_buf + 4);
        int64_t prev_ts = start_time + (int64_t)prev_delta;
        put_le64(out_points + point_stride, (uint64_t)prev_ts);

        BitReader br = {
            .buf = in_buf + 12,
            .len = ts_bytes - 8,
            .byte_pos = 0,
            .bit_pos = 0
        };

        for (uint16_t i = 2; i < count; i++)
        {
            uint8_t b = 0;
            int64_t dod = 0;

            if (br_read_bit(&br, &b) != 0) return -1;
            if (b != 0)
            {
                if (br_read_bit(&br, &b) != 0) return -1;
                if (b == 0)
                {
                    uint64_t v = 0;
                    if (br_read_bits(&br, 7, &v) != 0) return -1;
                    dod = (int64_t)v - 63;
                }
                else
                {
                    if (br_read_bit(&br, &b) != 0) return -1;
                    if (b == 0)
                    {
                        uint64_t v = 0;
                        if (br_read_bits(&br, 9, &v) != 0) return -1;
                        dod = (int64_t)v - 255;
                    }
                    else
                    {
                        if (br_read_bit(&br, &b) != 0) return -1;
                        if (b == 0)
                        {
                            uint64_t v = 0;
                            if (br_read_bits(&br, 12, &v) != 0) return -1;
                            dod = (int64_t)v - 2047;
                        }
                        else
                        {
                            uint64_t v = 0;
                            if (br_read_bits(&br, 64, &v) != 0) return -1;
                            dod = (int64_t)v;
                        }
                    }
                }
            }

            uint64_t delta = prev_delta + (uint64_t)dod;
            int64_t cur_ts = prev_ts + (int64_t)delta;
            put_le64(out_points + ((size_t)i * point_stride), (uint64_t)cur_ts);

            prev_delta = delta;
            prev_ts = cur_ts;
        }
    }

    const uint8_t *coord_src = in_buf + 4 + ts_bytes;
    for (uint16_t i = 0; i < count; i++)
    {
        uint8_t *dst = out_points + ((size_t)i * point_stride);
        memcpy(dst + 8, coord_src + ((size_t)i * coord_bytes), coord_bytes);
        if (point_stride > 8 + coord_bytes)
        {
            memset(dst + 8 + coord_bytes, 0, point_stride - (8 + coord_bytes));
        }
    }

    return 0;
}
