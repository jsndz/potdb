/*
 * lifecycle.h — Internal helpers for the directory-backed MANIFEST and segment paths.
 */
#ifndef PTDB_LIFECYCLE_H
#define PTDB_LIFECYCLE_H

#include "format.h"
#include <sys/types.h>

int lifecycle_manifest_load(const char *dir_path, ManifestHeader *hdr_out, FileEntry **entries_out);
int lifecycle_manifest_save(const char *dir_path, const ManifestHeader *hdr, const FileEntry *entries);
int lifecycle_file_path(const char *dir_path, uint32_t file_id, char *out, size_t out_sz);

#endif
