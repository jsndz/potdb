#include "codec.h"
#include "format.h"
#include <string.h>

#define PTDB_COORD_RAW_FLAG 0x80000000U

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

static int clz32(uint32_t x)
{
    int n = 0;
    uint32_t mask = 0x80000000U;
    while (mask != 0 && (x & mask) == 0)
    {
        n++;
        mask >>= 1;
    }
    return n;
}

static int ctz32(uint32_t x)
{
    int n = 0;
    while (n < 32 && (x & 1U) == 0)
    {
        n++;
        x >>= 1;
    }
    return n;
}

size_t codec_min_compressed_size(uint8_t dim)
{
    return 8 + ((size_t)dim * 4);
}

size_t codec_max_compressed_size(uint8_t dim, uint16_t count)
{
    size_t max_ts_bytes = 8 + (((size_t)count * 68 + 7) / 8);
    size_t max_coord_bytes = (size_t)dim * (4 + (((size_t)count * 44 + 7) / 8));
    return 4 + max_ts_bytes + 4 + max_coord_bytes;
}

static size_t compress_coords_xor(uint8_t dim, uint16_t count,
                                  const uint8_t *in_points, size_t point_stride,
                                  uint8_t *out_buf, size_t out_cap)
{

    size_t raw_bytes = (size_t)count * (size_t)dim * 4;
    if (out_cap < (size_t)dim * 4) return 0;

    BitWriter bw = {
        .buf = out_buf,
        .cap = out_cap,
        .byte_pos = 0,
        .bit_pos = 0
    };
    memset(bw.buf, 0, bw.cap);

    uint32_t prev_bits[PTDB_MAX_CHANNELS] = {0};
    int prev_leading[PTDB_MAX_CHANNELS];
    int prev_trailing[PTDB_MAX_CHANNELS];
    for (uint8_t axis = 0; axis < dim; axis++)
    {
        prev_leading[axis] = -1;
        prev_trailing[axis] = -1;
    }

    for (uint8_t axis = 0; axis < dim; axis++)
    {
        uint32_t first = get_le32(in_points + 8 + ((size_t)axis * 4));
        bw_write_bits(&bw, (uint64_t)first, 32);
        prev_bits[axis] = first;
    }

    for (uint16_t i = 1; i < count; i++)
    {

        const uint8_t *pt = in_points + ((size_t)i * point_stride) + 8;
        for (uint8_t axis = 0; axis < dim; axis++)
        {
            uint32_t cur = get_le32(pt + ((size_t)axis * 4));
            uint32_t xor_val = cur ^ prev_bits[axis];
            if (xor_val == 0)
            {

                bw_write_bit(&bw, 0);
            }
            else
            {
                bw_write_bit(&bw, 1);
                int leading = clz32(xor_val);
                int trailing = ctz32(xor_val);
                if (leading > 31) leading = 31;

                if (prev_leading[axis] >= 0 &&
                    leading >= prev_leading[axis] &&
                    trailing >= prev_trailing[axis])
                {

                    uint8_t sig_bits = (uint8_t)(32 - prev_leading[axis] - prev_trailing[axis]);
                    bw_write_bit(&bw, 0);
                    bw_write_bits(&bw, (uint64_t)(xor_val >> prev_trailing[axis]), sig_bits);
                }
                else
                {

                    uint8_t sig_bits = (uint8_t)(32 - leading - trailing);
                    bw_write_bit(&bw, 1);
                    bw_write_bits(&bw, (uint64_t)leading, 5);
                    bw_write_bits(&bw, (uint64_t)(sig_bits - 1), 5);
                    bw_write_bits(&bw, (uint64_t)(xor_val >> trailing), sig_bits);
                    prev_leading[axis] = leading;
                    prev_trailing[axis] = trailing;
                }
            }
            prev_bits[axis] = cur;

            size_t used = bw.byte_pos + (bw.bit_pos > 0 ? 1 : 0);
            if (used >= raw_bytes) return 0;
        }
    }

    size_t xor_bytes = bw.byte_pos + (bw.bit_pos > 0 ? 1 : 0);
    return (xor_bytes < raw_bytes) ? xor_bytes : 0;
}

static int decompress_coords_xor(uint8_t dim, uint16_t count,
                                 const uint8_t *in_buf, size_t in_len,
                                 uint8_t *out_points, size_t point_stride)
{
    BitReader br = {
        .buf = in_buf,
        .len = in_len,
        .byte_pos = 0,
        .bit_pos = 0
    };

    uint32_t prev_bits[PTDB_MAX_CHANNELS] = {0};
    int prev_leading[PTDB_MAX_CHANNELS];
    int prev_trailing[PTDB_MAX_CHANNELS];
    for (uint8_t axis = 0; axis < dim; axis++)
    {
        prev_leading[axis] = -1;
        prev_trailing[axis] = -1;
    }

    for (uint8_t axis = 0; axis < dim; axis++)
    {
        uint64_t v = 0;
        if (br_read_bits(&br, 32, &v) != 0) return -1;
        prev_bits[axis] = (uint32_t)v;
        put_le32(out_points + 8 + ((size_t)axis * 4), prev_bits[axis]);
    }

    for (uint16_t i = 1; i < count; i++)
    {
        uint8_t *pt = out_points + ((size_t)i * point_stride) + 8;
        for (uint8_t axis = 0; axis < dim; axis++)
        {
            uint8_t changed = 0;
            if (br_read_bit(&br, &changed) != 0) return -1;

            uint32_t cur = prev_bits[axis];
            if (changed != 0)
            {
                uint8_t new_window = 0;
                if (br_read_bit(&br, &new_window) != 0) return -1;

                if (new_window != 0)
                {

                    uint64_t lead_v = 0, sig_m1 = 0;
                    if (br_read_bits(&br, 5, &lead_v) != 0) return -1;
                    if (br_read_bits(&br, 5, &sig_m1) != 0) return -1;
                    int leading = (int)lead_v;
                    int sig_bits = (int)sig_m1 + 1;
                    int trailing = 32 - leading - sig_bits;
                    if (trailing < 0 || sig_bits < 1 || sig_bits > 32) return -1;

                    prev_leading[axis] = leading;
                    prev_trailing[axis] = trailing;
                }
                else if (prev_leading[axis] < 0 || prev_trailing[axis] < 0)
                {

                    return -1;
                }

                uint8_t sig_bits = (uint8_t)(32 - prev_leading[axis] - prev_trailing[axis]);
                if (sig_bits < 1 || sig_bits > 32) return -1;

                uint64_t sig_val = 0;
                if (br_read_bits(&br, sig_bits, &sig_val) != 0) return -1;
                uint32_t xor_val = ((uint32_t)sig_val) << prev_trailing[axis];
                cur = prev_bits[axis] ^ xor_val;
            }

            prev_bits[axis] = cur;
            put_le32(pt + ((size_t)axis * 4), cur);
        }
    }

    return 0;
}

size_t codec_compress_chunk(uint8_t dim, uint16_t count,
                            const uint8_t *in_points, size_t point_stride,
                            uint8_t *out_buf, size_t out_cap)
{
    if (count == 0 || dim < 2 || dim > PTDB_MAX_CHANNELS || !in_points || !out_buf) return 0;

    size_t raw_coord_bytes = (size_t)count * (size_t)dim * 4;
    if (out_cap < 8 + raw_coord_bytes) return 0;

    uint32_t ts_bytes = 0;
    if (count >= 2)
    {
        if (out_cap < 12) return 0;
        int64_t t0 = (int64_t)get_le64(in_points + 0);
        int64_t t1 = (int64_t)get_le64(in_points + point_stride);
        uint64_t prev_delta = (uint64_t)t1 - (uint64_t)t0;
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
            uint64_t delta = (uint64_t)cur_ts - (uint64_t)prev_ts;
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

    put_le32(out_buf, ts_bytes);

    size_t coord_hdr_off = 4 + (size_t)ts_bytes;
    if (coord_hdr_off + 4 > out_cap) return 0;

    uint8_t *coord_dst = out_buf + coord_hdr_off + 4;
    size_t coord_cap = out_cap - (coord_hdr_off + 4);

    size_t xor_bytes = compress_coords_xor(dim, count, in_points, point_stride, coord_dst, coord_cap);
    if (xor_bytes > 0)
    {
        put_le32(out_buf + coord_hdr_off, (uint32_t)xor_bytes);
        return coord_hdr_off + 4 + xor_bytes;
    }

    if (raw_coord_bytes > coord_cap) return 0;
    size_t per_pt_coords = (size_t)dim * 4;
    put_le32(out_buf + coord_hdr_off, (uint32_t)raw_coord_bytes | PTDB_COORD_RAW_FLAG);
    for (uint16_t i = 0; i < count; i++)
    {
        memcpy(coord_dst + ((size_t)i * per_pt_coords),
               in_points + ((size_t)i * point_stride) + 8,
               per_pt_coords);
    }
    return coord_hdr_off + 4 + raw_coord_bytes;
}

int codec_decompress_chunk(uint8_t dim, uint16_t count, int64_t start_time,
                           const uint8_t *in_buf, size_t in_len,
                           uint8_t *out_points, size_t point_stride)
{
    if (count == 0 || dim < 2 || dim > PTDB_MAX_CHANNELS || !in_buf || !out_points || in_len < 4) return -1;

    uint32_t ts_bytes = get_le32(in_buf);
    if (4 + (size_t)ts_bytes > in_len) return -1;

    size_t per_pt_coords = (size_t)dim * 4;
    size_t raw_coord_bytes = (size_t)count * per_pt_coords;

    put_le64(out_points + 0, (uint64_t)start_time);

    if (count >= 2)
    {
        if (ts_bytes < 8) return -1;
        uint64_t prev_delta = get_le64(in_buf + 4);
        int64_t prev_ts = (int64_t)((uint64_t)start_time + prev_delta);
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
            int64_t cur_ts = (int64_t)((uint64_t)prev_ts + delta);
            put_le64(out_points + ((size_t)i * point_stride), (uint64_t)cur_ts);

            prev_delta = delta;
            prev_ts = cur_ts;
        }
    }

    size_t coord_off = 4 + (size_t)ts_bytes;
    if (coord_off + 4 <= in_len)
    {
        uint32_t coord_hdr = get_le32(in_buf + coord_off);
        bool is_raw = (coord_hdr & PTDB_COORD_RAW_FLAG) != 0;
        uint32_t coord_len = coord_hdr & ~PTDB_COORD_RAW_FLAG;

        if (coord_off + 4 + (size_t)coord_len == in_len)
        {
            const uint8_t *coord_src = in_buf + coord_off + 4;
            if (!is_raw)
            {

                if (decompress_coords_xor(dim, count, coord_src, coord_len, out_points, point_stride) != 0)
                {
                    return -1;
                }
            }
            else
            {
                if ((size_t)coord_len != raw_coord_bytes) return -1;
                for (uint16_t i = 0; i < count; i++)
                {
                    memcpy(out_points + ((size_t)i * point_stride) + 8,
                           coord_src + ((size_t)i * per_pt_coords),
                           per_pt_coords);
                }
            }

            if (point_stride > 8 + per_pt_coords)
            {
                for (uint16_t i = 0; i < count; i++)
                {
                    memset(out_points + ((size_t)i * point_stride) + 8 + per_pt_coords,
                           0, point_stride - (8 + per_pt_coords));
                }
            }
            return 0;
        }
    }

    if (coord_off + raw_coord_bytes != in_len) return -1;
    const uint8_t *coord_src = in_buf + coord_off;
    for (uint16_t i = 0; i < count; i++)
    {
        uint8_t *dst = out_points + ((size_t)i * point_stride);
        memcpy(dst + 8, coord_src + ((size_t)i * per_pt_coords), per_pt_coords);
        if (point_stride > 8 + per_pt_coords)
        {
            memset(dst + 8 + per_pt_coords, 0, point_stride - (8 + per_pt_coords));
        }
    }
    return 0;
}
