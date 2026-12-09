/*
 * Path helpers shared by transfer API (safe to unit-test on host).
 */

#pragma once

#include <stddef.h>
#include <sys/types.h>

#define BFPILOT_NTFS_IMAGE_ROOT "/@ntfs-image"
int bfpilot_ntfs_path(const char *path);

/* Absolute path, no ".." segments. */
int bfpilot_path_is_safe(const char *path);

/*
 * Resolve absolute path with case-insensitive matching of each segment.
 * Writes the real on-disk path into out. Returns 0 on success, -errno on failure.
 */
int bfpilot_path_resolve_ci(const char *in, char *out, size_t out_sz);

/* chmod/fchmod path to mode (e.g. 0444). Returns 0 on success, -errno on failure. */
int bfpilot_path_chmod(const char *path, mode_t mode);
/* Create missing folders along path with mode 0777. Existing folders keep
 * their mode. Returns 0, or -1 with errno set. */
int bfpilot_path_mkdirs_shared(const char *path);

/* Parse octal mode string "444" / "0444" / "755". Returns -1 on bad input. */
int bfpilot_parse_mode_octal(const char *s, mode_t *out_mode);

/* Length of one valid UTF-8 sequence at s, or 0 for an invalid byte. */
size_t bfpilot_utf8_sequence_length(const unsigned char *s);

/* Decode BFpilot's private-use JSON byte tokens back to filesystem bytes. */
int bfpilot_path_decode_byte_tokens(char *path);
