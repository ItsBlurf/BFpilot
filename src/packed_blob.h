/*
 * BFpilot - files embedded in the payload in LZMA form (MIT).
 *
 * The loader keeps every byte of the payload in memory, so helper programs and
 * the certificate list are stored packed and unpacked only while in use. After
 * the start even the packed bytes move to a file (bfpilot_blob_release_all).
 * scripts/pack_blob.py writes the format: "BFLZ", 5 bytes of LZMA settings,
 * the unpacked size as 8 little-endian bytes, then the LZMA stream.
 */
#pragma once

#include <stddef.h>

/* Declares NAME[] and NAME_end[] holding the bytes of FILE. */
#define BFPILOT_EMBED(NAME, FILE) \
  __asm__(".section .rodata\n.global " #NAME "\n.align 16\n" #NAME ":\n" \
          ".incbin \"" FILE "\"\n.global " #NAME "_end\n" #NAME "_end:\n.byte 0\n.previous\n"); \
  extern const unsigned char NAME[], NAME##_end[]

/* Copies the embedded files to path, checks the copy and gives their memory
 * back. Call once, before other threads run. When anything fails the bytes
 * simply stay in memory. Returns the bytes given back. */
size_t bfpilot_blob_release_all(const char *path);

/* The bytes of an embedded file: every reader goes through here. *copy is set
 * when they came from the file; free it after use. NULL when they cannot be
 * read (errno is set). */
const unsigned char *bfpilot_blob_open(const unsigned char *data, size_t size, void **copy);

/* Unpacks into a new buffer the caller frees. One extra zero byte follows the
 * data. Returns 0, -EINVAL for damaged data, -EIO when it cannot
 * be read or -ENOMEM. */
int bfpilot_blob_unpack(const unsigned char *packed, size_t packed_size,
                        void **out, size_t *out_size);
