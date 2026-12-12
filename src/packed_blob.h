/*
 * BFpilot - files embedded in the payload in LZMA form (MIT).
 *
 * The loader keeps every byte of the payload in memory, so helper programs and
 * the certificate list are stored packed and unpacked only while in use.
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

/* Unpacks into a new buffer the caller frees. One extra zero byte follows the
 * data. Returns 0, -EINVAL for damaged data or -ENOMEM. */
int bfpilot_blob_unpack(const unsigned char *packed, size_t packed_size,
                        void **out, size_t *out_size);
