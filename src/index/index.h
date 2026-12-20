/*
 * index.h — Internal sidecar time-to-offset index API (.db.idx).
 *
 * Maps each chunk's (start_time, end_time) to its byte offset in data.db
 * so range queries can jump straight to matching chunks via binary search.
 */
#ifndef PTDB_INDEX_H
#define PTDB_INDEX_H

#include "format.h"
#include <stdbool.h>
#include <sys/types.h>

int index_init(const char *db_path);
int index_open_or_rebuild(const char *db_path, int db_fd, uint8_t dim, off_t valid_db_end);
int index_append(int idx_fd, int64_t start_time, int64_t end_time, uint64_t chunk_offset, bool do_sync);

int index_load(const char *db_path, IndexEntry **entries_out, size_t *count_out);
uint64_t index_find_offset(const IndexEntry *entries, size_t count, int64_t min_time);

#endif
