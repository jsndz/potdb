#include "spatial_index.h"
#include "error.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int build_sidx_path(const char *db_path, char *out, size_t out_sz)
{
    int n = snprintf(out, out_sz, "%s.sidx", db_path);
    return (n > 0 && (size_t)n < out_sz) ? 0 : -1;
}

static int sidx_write_all(int fd, const void *buf, size_t count)
{
    const uint8_t *ptr = (const uint8_t *)buf;
    size_t written_total = 0;
    while (written_total < count)
    {
        ssize_t w = write(fd, ptr + written_total, count - written_total);
        if (w < 0)
        {
            if (errno == EINTR) continue;
            return -1;
        }
        if (w == 0) return -1;
        written_total += (size_t)w;
    }
    return 0;
}

static int sidx_read_all(int fd, void *buf, size_t count)
{
    uint8_t *ptr = (uint8_t *)buf;
    size_t read_total = 0;
    while (read_total < count)
    {
        ssize_t r = read(fd, ptr + read_total, count - read_total);
        if (r < 0)
        {
            if (errno == EINTR) continue;
            return -1;
        }
        if (r == 0) return -1;
        read_total += (size_t)r;
    }
    return 0;
}

static int cmp_center_and_ref(float min_a, float max_a, uint64_t ref_a,
                              float min_b, float max_b, uint64_t ref_b)
{
    double ca = 0.5 * ((double)min_a + (double)max_a);
    double cb = 0.5 * ((double)min_b + (double)max_b);
    int nan_a = (ca != ca);
    int nan_b = (cb != cb);
    if (nan_a != nan_b) return nan_a ? 1 : -1;
    if (!nan_a)
    {
        if (ca < cb) return -1;
        if (ca > cb) return 1;
    }
    if (ref_a < ref_b) return -1;
    if (ref_a > ref_b) return 1;
    return 0;
}

static int cmp_node_x(const void *a, const void *b)
{
    const SpatialNode *na = (const SpatialNode *)a;
    const SpatialNode *nb = (const SpatialNode *)b;
    return cmp_center_and_ref(na->min_x, na->max_x, na->ref,
                              nb->min_x, nb->max_x, nb->ref);
}

static int cmp_node_y(const void *a, const void *b)
{
    const SpatialNode *na = (const SpatialNode *)a;
    const SpatialNode *nb = (const SpatialNode *)b;
    return cmp_center_and_ref(na->min_y, na->max_y, na->ref,
                              nb->min_y, nb->max_y, nb->ref);
}

static int cmp_node_z(const void *a, const void *b)
{
    const SpatialNode *na = (const SpatialNode *)a;
    const SpatialNode *nb = (const SpatialNode *)b;
    return cmp_center_and_ref(na->min_z, na->max_z, na->ref,
                              nb->min_z, nb->max_z, nb->ref);
}

static int cmp_u64(const void *a, const void *b)
{
    uint64_t ua = *(const uint64_t *)a;
    uint64_t ub = *(const uint64_t *)b;
    if (ua < ub) return -1;
    if (ua > ub) return 1;
    return 0;
}

static size_t ceil_sqrt(size_t n)
{
    size_t s = 1;
    while (s * s < n) s++;
    return s;
}

static size_t ceil_cbrt(size_t n)
{
    size_t s = 1;
    while (s * s * s < n) s++;
    return s;
}

static void str_sort_level(SpatialNode *nodes, size_t count, uint8_t dim, uint16_t max_children)
{
    if (count <= 1) return;

    qsort(nodes, count, sizeof(SpatialNode), cmp_node_x);

    size_t groups = (count + max_children - 1) / max_children;
    if (dim == 2)
    {
        size_t s_x = ceil_sqrt(groups);
        size_t slice_cap = ((groups + s_x - 1) / s_x) * (size_t)max_children;
        for (size_t i = 0; i < count; i += slice_cap)
        {
            size_t len = (i + slice_cap <= count) ? slice_cap : (count - i);
            qsort(nodes + i, len, sizeof(SpatialNode), cmp_node_y);
        }
        return;
    }

    size_t s_x = ceil_cbrt(groups);
    size_t groups_yz = (groups + s_x - 1) / s_x;
    size_t s_y = ceil_sqrt(groups_yz);
    size_t x_slice_cap = ((groups_yz + s_y - 1) / s_y) * s_y * (size_t)max_children;
    for (size_t x_start = 0; x_start < count; x_start += x_slice_cap)
    {
        size_t x_len = (x_start + x_slice_cap <= count) ? x_slice_cap : (count - x_start);
        qsort(nodes + x_start, x_len, sizeof(SpatialNode), cmp_node_y);

        size_t y_slice_cap = ((groups_yz + s_y - 1) / s_y) * (size_t)max_children;
        for (size_t y_start = 0; y_start < x_len; y_start += y_slice_cap)
        {
            size_t y_len = (y_start + y_slice_cap <= x_len) ? y_slice_cap : (x_len - y_start);
            qsort(nodes + x_start + y_start, y_len, sizeof(SpatialNode), cmp_node_z);
        }
    }
}

static int extract_leaf_nodes(int db_fd, uint8_t dim, off_t valid_db_end,
                              SpatialNode **leaves_out, size_t *leaf_count_out)
{
    if (lseek(db_fd, (off_t)FILE_HEADER_SIZE, SEEK_SET) == -1) return -1;

    const size_t ch_size = (dim == 2) ? CHUNK_HEADER_2D_SIZE : CHUNK_HEADER_3D_SIZE;
    size_t cap = 64;
    size_t count = 0;
    SpatialNode *leaves = (SpatialNode *)malloc(cap * sizeof(SpatialNode));
    if (!leaves) return -1;

    off_t cursor = (off_t)FILE_HEADER_SIZE;
    uint8_t ch_buf[64];

    while (cursor < valid_db_end)
    {
        if (sidx_read_all(db_fd, ch_buf, ch_size) != 0)
        {
            free(leaves);
            return -1;
        }

        SpatialNode leaf;
        memset(&leaf, 0, sizeof(leaf));
        uint32_t payload_size = 0;

        if (dim == 2)
        {
            ChunkHeader2D ch;
            deserialize_chunk_header_2d(&ch, ch_buf);
            if (ch.magic != PTDB_CHUNK_MAGIC)
            {
                free(leaves);
                return -1;
            }
            leaf.min_x = ch.min_x; leaf.max_x = ch.max_x;
            leaf.min_y = ch.min_y; leaf.max_y = ch.max_y;
            payload_size = ch.payload_size;
        }
        else
        {
            ChunkHeader3D ch;
            deserialize_chunk_header_3d(&ch, ch_buf);
            if (ch.magic != PTDB_CHUNK_MAGIC)
            {
                free(leaves);
                return -1;
            }
            leaf.min_x = ch.min_x; leaf.max_x = ch.max_x;
            leaf.min_y = ch.min_y; leaf.max_y = ch.max_y;
            leaf.min_z = ch.min_z; leaf.max_z = ch.max_z;
            payload_size = ch.payload_size;
        }

        leaf.ref = (uint64_t)cursor;
        leaf.child_count = 0;
        leaf.flags = 0;

        if (count == cap)
        {
            size_t new_cap = cap * 2;
            SpatialNode *tmp = (SpatialNode *)realloc(leaves, new_cap * sizeof(SpatialNode));
            if (!tmp)
            {
                free(leaves);
                return -1;
            }
            leaves = tmp;
            cap = new_cap;
        }
        leaves[count++] = leaf;

        cursor += (off_t)ch_size + (off_t)payload_size;
        if (cursor < valid_db_end && lseek(db_fd, cursor, SEEK_SET) == -1)
        {
            free(leaves);
            return -1;
        }
    }

    *leaves_out = leaves;
    *leaf_count_out = count;
    return 0;
}

static size_t compute_total_nodes(size_t leaf_count, uint16_t max_children)
{
    if (leaf_count == 0) return 0;
    size_t total = leaf_count;
    size_t lvl = leaf_count;
    while (lvl > 1)
    {
        lvl = (lvl + max_children - 1) / max_children;
        total += lvl;
    }
    return total;
}

static SpatialNode make_parent_node(const SpatialNode *children, size_t count, uint64_t first_child_idx)
{
    SpatialNode p = children[0];
    for (size_t i = 1; i < count; i++)
    {
        if (children[i].min_x < p.min_x) p.min_x = children[i].min_x;
        if (children[i].max_x > p.max_x) p.max_x = children[i].max_x;
        if (children[i].min_y < p.min_y) p.min_y = children[i].min_y;
        if (children[i].max_y > p.max_y) p.max_y = children[i].max_y;
        if (children[i].min_z < p.min_z) p.min_z = children[i].min_z;
        if (children[i].max_z > p.max_z) p.max_z = children[i].max_z;
    }
    p.ref = first_child_idx;
    p.child_count = (uint32_t)count;
    p.flags = 0;
    return p;
}

int spatial_index_build(const char *db_path, int db_fd, uint8_t dim, off_t valid_db_end)
{
    if (!db_path || db_fd < 0 || (dim != 2 && dim != 3)) return -1;

    char sidx_path[1024];
    char tmp_path[1040];
    if (build_sidx_path(db_path, sidx_path, sizeof(sidx_path)) != 0) return -1;
    if (snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", sidx_path) >= (int)sizeof(tmp_path)) return -1;

    const uint16_t max_children = PTDB_SIDX_DEFAULT_MAX_CHILDREN;
    SpatialNode *curr = NULL;
    size_t curr_count = 0;

    if (valid_db_end > (off_t)FILE_HEADER_SIZE)
    {
        if (extract_leaf_nodes(db_fd, dim, valid_db_end, &curr, &curr_count) != 0) return -1;
    }

    size_t total_nodes = compute_total_nodes(curr_count, max_children);
    SpatialNode *flat = total_nodes > 0 ? (SpatialNode *)malloc(total_nodes * sizeof(SpatialNode)) : NULL;
    if (total_nodes > 0 && !flat)
    {
        free(curr);
        return -1;
    }

    size_t out_idx = 0;
    size_t leaf_count = curr_count;
    while (curr_count > 1)
    {
        str_sort_level(curr, curr_count, dim, max_children);
        size_t level_base = out_idx;
        memcpy(flat + level_base, curr, curr_count * sizeof(SpatialNode));
        out_idx += curr_count;

        size_t next_count = (curr_count + max_children - 1) / max_children;
        SpatialNode *next = (SpatialNode *)malloc(next_count * sizeof(SpatialNode));
        if (!next)
        {
            free(curr);
            free(flat);
            return -1;
        }
        for (size_t g = 0; g < next_count; g++)
        {
            size_t start = g * max_children;
            size_t cnt = (start + max_children <= curr_count) ? max_children : (curr_count - start);
            next[g] = make_parent_node(flat + level_base + start, cnt, (uint64_t)(level_base + start));
        }
        free(curr);
        curr = next;
        curr_count = next_count;
    }
    if (curr_count == 1)
    {
        flat[out_idx++] = curr[0];
    }
    free(curr);

    int fd = open(tmp_path, O_RDWR | O_CREAT | O_TRUNC, S_IWUSR | S_IRUSR);
    if (fd == -1)
    {
        log_sys("spatial_index_build: open");
        free(flat);
        return -1;
    }

    SpatialIndexHeader hdr = {
        .magic = PTDB_SIDX_MAGIC,
        .version = PTDB_SIDX_VERSION,
        .max_children = max_children,
        .indexed_db_end = (uint64_t)valid_db_end,
        .node_count = (uint32_t)out_idx,
        .leaf_count = (uint32_t)leaf_count
    };
    uint8_t raw_hdr[SPATIAL_INDEX_HEADER_SIZE];
    serialize_spatial_index_header(raw_hdr, &hdr);

    int rc = sidx_write_all(fd, raw_hdr, SPATIAL_INDEX_HEADER_SIZE);
    for (size_t i = 0; rc == 0 && i < out_idx; i++)
    {
        uint8_t raw_node[SPATIAL_NODE_SIZE];
        serialize_spatial_node(raw_node, &flat[i]);
        rc = sidx_write_all(fd, raw_node, SPATIAL_NODE_SIZE);
    }
    free(flat);

    if (rc != 0 || fsync(fd) == -1)
    {
        close(fd);
        unlink(tmp_path);
        return -1;
    }
    close(fd);

    if (rename(tmp_path, sidx_path) == -1)
    {
        unlink(tmp_path);
        return -1;
    }
    return 0;
}

int spatial_index_load(const char *db_path, SpatialIndex *out)
{
    if (!db_path || !out) return -1;
    memset(out, 0, sizeof(SpatialIndex));

    char sidx_path[1024];
    if (build_sidx_path(db_path, sidx_path, sizeof(sidx_path)) != 0) return -1;

    int fd = open(sidx_path, O_RDONLY);
    if (fd == -1) return -1;

    off_t fsize = lseek(fd, 0, SEEK_END);
    if (fsize < (off_t)SPATIAL_INDEX_HEADER_SIZE || lseek(fd, 0, SEEK_SET) == -1)
    {
        close(fd);
        return -1;
    }

    uint8_t raw_hdr[SPATIAL_INDEX_HEADER_SIZE];
    if (sidx_read_all(fd, raw_hdr, SPATIAL_INDEX_HEADER_SIZE) != 0)
    {
        close(fd);
        return -1;
    }

    deserialize_spatial_index_header(&out->header, raw_hdr);
    if (out->header.magic != PTDB_SIDX_MAGIC || out->header.version != PTDB_SIDX_VERSION ||
        out->header.max_children < 2 || out->header.indexed_db_end < FILE_HEADER_SIZE)
    {
        close(fd);
        return -1;
    }

    uint64_t remaining = (uint64_t)(fsize - (off_t)SPATIAL_INDEX_HEADER_SIZE);
    if (remaining != (uint64_t)out->header.node_count * (uint64_t)SPATIAL_NODE_SIZE)
    {
        close(fd);
        return -1;
    }

    if (out->header.node_count == 0)
    {
        close(fd);
        return 0;
    }

    size_t raw_bytes = (size_t)out->header.node_count * SPATIAL_NODE_SIZE;
    uint8_t *raw_nodes = (uint8_t *)malloc(raw_bytes);
    out->nodes = (SpatialNode *)malloc((size_t)out->header.node_count * sizeof(SpatialNode));
    if (!raw_nodes || !out->nodes)
    {
        free(raw_nodes);
        free(out->nodes);
        out->nodes = NULL;
        close(fd);
        return -1;
    }

    if (sidx_read_all(fd, raw_nodes, raw_bytes) != 0)
    {
        free(raw_nodes);
        free(out->nodes);
        out->nodes = NULL;
        close(fd);
        return -1;
    }
    close(fd);

    for (uint32_t i = 0; i < out->header.node_count; i++)
    {
        deserialize_spatial_node(&out->nodes[i], raw_nodes + ((size_t)i * SPATIAL_NODE_SIZE));
    }
    free(raw_nodes);
    return 0;
}

static bool node_overlaps_box(const SpatialNode *n, const SpatialBox *q)
{
    if (n->max_x < q->min_x || n->min_x > q->max_x) return false;
    if (n->max_y < q->min_y || n->min_y > q->max_y) return false;
    if (q->dim == 3 && (n->max_z < q->min_z || n->min_z > q->max_z)) return false;
    return true;
}

size_t spatial_index_query(const SpatialIndex *idx, const SpatialBox *q, uint64_t **offsets_out)
{
    *offsets_out = NULL;
    if (!idx || !q || idx->header.node_count == 0 || !idx->nodes) return 0;

    size_t cap = 64;
    size_t count = 0;
    uint64_t *offsets = (uint64_t *)malloc(cap * sizeof(uint64_t));
    if (!offsets) return 0;

    size_t stack_cap = 64;
    size_t sp = 0;
    uint32_t *stack = (uint32_t *)malloc(stack_cap * sizeof(uint32_t));
    if (!stack)
    {
        free(offsets);
        return 0;
    }
    stack[sp++] = idx->header.node_count - 1;

    while (sp > 0)
    {
        uint32_t node_idx = stack[--sp];
        if (node_idx >= idx->header.node_count) continue;

        const SpatialNode *n = &idx->nodes[node_idx];
        if (!node_overlaps_box(n, q)) continue;

        if (n->child_count == 0)
        {
            if (count == cap)
            {
                size_t new_cap = cap * 2;
                uint64_t *tmp = (uint64_t *)realloc(offsets, new_cap * sizeof(uint64_t));
                if (!tmp)
                {
                    free(stack);
                    free(offsets);
                    return 0;
                }
                offsets = tmp;
                cap = new_cap;
            }
            offsets[count++] = n->ref;
        }
        else
        {
            if (sp + n->child_count > stack_cap)
            {
                size_t new_scap = stack_cap * 2;
                while (new_scap < sp + n->child_count) new_scap *= 2;
                uint32_t *stmp = (uint32_t *)realloc(stack, new_scap * sizeof(uint32_t));
                if (!stmp)
                {
                    free(stack);
                    free(offsets);
                    return 0;
                }
                stack = stmp;
                stack_cap = new_scap;
            }
            for (uint32_t i = 0; i < n->child_count; i++)
            {
                stack[sp++] = (uint32_t)n->ref + i;
            }
        }
    }
    free(stack);

    if (count == 0)
    {
        free(offsets);
        return 0;
    }

    qsort(offsets, count, sizeof(uint64_t), cmp_u64);
    *offsets_out = offsets;
    return count;
}

void spatial_index_free(SpatialIndex *idx)
{
    if (!idx) return;
    free(idx->nodes);
    idx->nodes = NULL;
    memset(&idx->header, 0, sizeof(idx->header));
}

int ptdb_build_spatial_index(const char *filepath)
{
    if (!filepath) return PTDB_ERR_IO;

    int fd = open(filepath, O_RDONLY);
    if (fd == -1) return PTDB_ERR_IO;

    off_t file_end = lseek(fd, 0, SEEK_END);
    if (file_end < (off_t)FILE_HEADER_SIZE || lseek(fd, 0, SEEK_SET) == -1)
    {
        close(fd);
        return PTDB_ERR_IO;
    }

    uint8_t raw_hdr[FILE_HEADER_SIZE];
    if (sidx_read_all(fd, raw_hdr, FILE_HEADER_SIZE) != 0)
    {
        close(fd);
        return PTDB_ERR_IO;
    }

    FileHeader fh;
    deserialize_file_header(&fh, raw_hdr);
    if (fh.magic != PTDB_FILE_MAGIC || fh.version != PTDB_VERSION || (fh.dim != 2 && fh.dim != 3))
    {
        close(fd);
        return PTDB_ERR_IO;
    }

    int rc = spatial_index_build(filepath, fd, fh.dim, file_end);
    close(fd);
    return (rc == 0) ? PTDB_OK : PTDB_ERR_IO;
}
