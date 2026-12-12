/*
 * BFpilot - Storage section: installed titles, uninstall through AppInst,
 * biggest files/folders (search index). Routes live under /api/storage/.
 */
#pragma once

#include "websrv.h"

int bfpilot_storage_route(const http_request_t *req, int *handled);
