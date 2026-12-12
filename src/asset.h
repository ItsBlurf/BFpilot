/*
 * BFpilot - embedded asset registry.
 */

#pragma once

#include <stddef.h>

#include "websrv.h"


int asset_request(const http_request_t *req, const char *url);

/* Pages are embedded as gzip. page_size is the unpacked size, or 0 when data
 * is stored as it is. */
void asset_register(const char *path, const void *data, size_t size,
                    size_t page_size, const char *mime);
