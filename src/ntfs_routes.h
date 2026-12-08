#ifndef BFPILOT_NTFS_ROUTES_H
#define BFPILOT_NTFS_ROUTES_H

#include "websrv.h"

/* Match decoded /fs URLs backed by the reserved image namespace. */
int bfpilot_ntfs_file_url(const char *path);

/* Return 1 if the request was handled and set the HTTP dispatch result. */
int bfpilot_ntfs_route(const http_request_t *req, int *result);

#endif
