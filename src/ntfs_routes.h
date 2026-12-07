#ifndef BFPILOT_NTFS_ROUTES_H
#define BFPILOT_NTFS_ROUTES_H

#include "websrv.h"
#include "ntfs_slate.h"
#include <sys/types.h>

/* Return the volume root length for a canonical generation-qualified path.
 * With member required, the generation root itself is excluded. */
size_t bfpilot_ntfs_root_length(const char *path, int member);
int bfpilot_ntfs_resolve(const char *path, struct bfntfs_entry *);
int bfpilot_ntfs_stat_entry(uint64_t id, struct bfntfs_entry *);
int bfpilot_ntfs_list_entries(uint64_t id, bfntfs_visit, void *);
ssize_t bfpilot_ntfs_read_entry(uint64_t id, uint64_t offset, void *, size_t);

/* Match decoded /fs URLs backed by the reserved image namespace. */
int bfpilot_ntfs_file_url(const char *path);

/* Return 1 if the request was handled and set the HTTP dispatch result. */
int bfpilot_ntfs_route(const http_request_t *req, int *result);

#endif
