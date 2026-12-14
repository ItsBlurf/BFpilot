/*
 * BFpilot - Packages section: find .pkg files on drives and chosen folders,
 * read their details and compare with what is installed. Routes under
 * /api/packages/. Installing uses the existing /api/fs/pkg/install queue.
 */
#pragma once

#include "websrv.h"

#define BFPILOT_PACKAGES_MAX 4096
#define BFPILOT_PACKAGES_DEPTH 5
#define BFPILOT_PACKAGES_FOLDERS_MAX 16

int bfpilot_packages_route(const http_request_t *req, int *handled);
/* Stops a scan and frees the list. */
void bfpilot_packages_forget(void);
