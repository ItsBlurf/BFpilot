/*
 * BFpilot - helpers shared by the 0.5.0 extras (Payloads, Packages, Storage,
 * Settings): small files, atomic saves, request bodies and JSON replies.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "json_lite.h"
#include "websrv.h"

#define BFPILOT_EXTRAS_ACTION "extras"

/* mkdir -p with mode 0755. 0 or negative errno. */
int ex_mkdirs(const char *path);
/* Read a regular file of at most max bytes; *out is NUL-terminated. */
int ex_read_file(const char *path, size_t max, char **out, size_t *size);
/* Write via a temporary file, fsync, rename and directory fsync. */
int ex_write_file_atomic(const char *path, const void *data, size_t size);
/* Concurrent cache refreshes must each own their temporary file. */
int ex_write_cache_atomic(const char *path, const void *data, size_t size);
/* Save a writer buffer atomically (fails if the writer failed). */
int ex_write_json_atomic(const char *path, const jw_buf *b);

/* Read a request body of at most max bytes (drained and -EFBIG if larger). */
int ex_read_body(const http_request_t *req, const char *initial, size_t initial_size,
                 size_t content_size, size_t max, char **out);
/* Decoded query argument; returns 1 when present and complete. */
int ex_arg(const http_request_t *req, const char *name, char *out, size_t size);
long long ex_arg_int(const http_request_t *req, const char *name, long long fallback);

/* Mutating requests must be POSTs carrying X-BFpilot-Action: extras, which a
 * web page on another origin cannot send without permission. */
int ex_is_post(const http_request_t *req);
int ex_action_ok(const http_request_t *req);

/* Send b (frees it). 500 when the writer failed. */
int ex_send_json(const http_request_t *req, int status, jw_buf *b);
int ex_send_error(const http_request_t *req, int status, const char *message);
int ex_send_ok(const http_request_t *req, const char *message);

/* Basename checks for files kept in BFpilot folders (no paths, no dot files). */
#define EX_NAME_CAP 201 /* up to 200 bytes and a trailing NUL */
int ex_safe_name(const char *name);
/* .elf .bin .js */
int ex_payload_name(const char *name);

int64_t ex_now(void);
