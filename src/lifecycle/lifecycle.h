#ifndef PTDB_LIFECYCLE_H
#define PTDB_LIFECYCLE_H

#include "format.h"
#include <sys/types.h>

typedef struct ptdb_store PTDBStore;
typedef struct ptdb_store_reader PTDBStoreReader;

int lifecycle_manifest_load(const char *dir_path, ManifestHeader *hdr_out, FileEntry **entries_out);
int lifecycle_manifest_save(const char *dir_path, const ManifestHeader *hdr, const FileEntry *entries);
int lifecycle_file_path(const char *dir_path, uint32_t file_id, char *out, size_t out_sz);

bool lifecycle_is_store(const char *path);

PTDBStore *lifecycle_store_open(const char *dir_path, const PTDBConfig *config);
int lifecycle_store_insert(PTDBStore *store, uint8_t expected_dim, int64_t timestamp, float x, float y, float z);
int lifecycle_store_insert_nd(PTDBStore *store, uint8_t expected_dim, int64_t timestamp, const float *values);
int lifecycle_store_flush(PTDBStore *store);
int lifecycle_store_poll(PTDBStore *store, int64_t current_time);
uint8_t lifecycle_store_get_dim(const PTDBStore *store);
int lifecycle_store_enforce_retention(PTDBStore *store, int64_t reference_time);
int lifecycle_store_close(PTDBStore *store);

PTDBStoreReader *lifecycle_store_reader_open(const char *dir_path);
uint8_t lifecycle_store_reader_get_dim(const PTDBStoreReader *sr);
uint64_t lifecycle_store_query_2d(PTDBStoreReader *sr, const PTDBQueryRange2D *range, ptdb_point_2d_callback cb, void *user_data);
uint64_t lifecycle_store_query_3d(PTDBStoreReader *sr, const PTDBQueryRange3D *range, ptdb_point_3d_callback cb, void *user_data);
uint64_t lifecycle_store_query_nd(PTDBStoreReader *sr, const PTDBQueryRange3D *range, ptdb_point_nd_callback cb, void *user_data);
void lifecycle_store_reader_close(PTDBStoreReader *sr);

#endif
