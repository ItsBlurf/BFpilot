#ifndef BFPILOT_NTFS_ROUTES_H
#define BFPILOT_NTFS_ROUTES_H

#include "websrv.h"

/* Match decoded /fs URLs backed by the reserved image namespace. */
int bfpilot_ntfs_file_url(const char *path);

/* Return 1 if the request was handled and set the HTTP dispatch result. */
int bfpilot_ntfs_route(const http_request_t *req, int *result);

/* Guarded writes on a writable image. Each reply carries currentPath, the
 * parent folder under the image's new generation. */
int bfpilot_ntfs_delete_request(const http_request_t *req, const char *path, int recursive);
int bfpilot_ntfs_rename_request(const http_request_t *req, const char *path, const char *target);
/* Send the HTTP error for a failed guarded write on member, including the
 * new generation when the attempt produced one (otherwise empty). */
int bfpilot_ntfs_write_status(const http_request_t *req, int rc, const char *member, const char *generation);

#endif
