/*
 * spatial_index.h — Internal sidecar STR R-Tree spatial index API (.db.sidx).
 *
 * Organizes chunk MBRs into a flat, bottom-up Sort-Tile-Recursive (STR) R-Tree
 * so spatial queries can skip non-overlapping chunks in O(log C) time.
 */
#ifndef PTDB_SPATIAL_INDEX_H
#define PTDB_SPATIAL_INDEX_H

#include "format.h"
#include <stdbool.h>
#include <sys/types.h>

typedef struct {
    uint8_t dim;
    float min_x, max_x;
    float min_y, max_y;
    float min_z, max_z;
} SpatialBox;

typedef struct {
    SpatialIndexHeader header;
    SpatialNode *nodes;
} SpatialIndex;

int spatial_index_build(const char *db_path, int db_fd, uint8_t dim, off_t valid_db_end);
int spatial_index_load(const char *db_path, SpatialIndex *out);
size_t spatial_index_query(const SpatialIndex *idx, const SpatialBox *q, uint64_t **offsets_out);
void spatial_index_free(SpatialIndex *idx);

#endif
