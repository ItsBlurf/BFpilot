/*
 * BFpilot - verified HTTPS fetches (curl + mbedTLS, embedded Mozilla CA list).
 *
 * Certificates and host names are always verified. Redirects are followed
 * one hop at a time and only to HTTPS URLs that the policy allows.
 */
#pragma once

#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>

enum {
  BFPILOT_HTTPS_GITHUB = 1, /* api.github.com and GitHub's download hosts only */
  BFPILOT_HTTPS_ANY = 2,    /* any HTTPS host (user-chosen catalogs) */
};

typedef struct bfpilot_https_info {
  long status;               /* last HTTP status, 0 when no response */
  long ratelimit_remaining;  /* X-RateLimit-Remaining, -1 when absent */
  long long ratelimit_reset; /* X-RateLimit-Reset (unix seconds), 0 when absent */
  uint64_t bytes;            /* body bytes received */
  char error[192];           /* human-readable reason on failure */
} bfpilot_https_info_t;

typedef void (*bfpilot_https_progress_fn)(void *context, uint64_t done, uint64_t total);

/* Is url an https:// URL whose host the policy allows? */
int bfpilot_https_url_allowed(const char *url, int policy);

/* GET into memory. *body is NUL-terminated and must be freed. Returns 0 on an
 * HTTP 200 response within max_bytes, else a negative errno-style code with
 * info->error set (-EACCES rate limited/forbidden, -ENOENT 404, -EFBIG over
 * the cap, -EIO other). accept may be NULL. */
int bfpilot_https_get(const char *url, int policy, size_t max_bytes, const char *accept,
                      char **body, size_t *size, bfpilot_https_info_t *info);

/* Download to an already created file descriptor (truncated first). Computes
 * the SHA-256 of the body. cancel (optional) aborts when it becomes nonzero
 * (-ECANCELED). The caller fsyncs/renames. */
int bfpilot_https_download_fd(const char *url, int policy, int fd, uint64_t max_bytes,
                              const char *accept, atomic_int *cancel,
                              bfpilot_https_progress_fn progress, void *context,
                              char sha256_hex[65], bfpilot_https_info_t *info);

/* SHA-256 of a file as 64 lowercase hex characters. 0 or negative errno. */
int bfpilot_sha256_file(const char *path, char out_hex[65]);
int bfpilot_sha256_hex_valid(const char *text);
