#pragma once

#include <errno.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "paths.h"

/* The embedded template is not NUL terminated. Preserve every unrelated byte. */
static inline int bfpilot_tile_param_for_port(
    const unsigned char *original, size_t size, unsigned short port,
    unsigned char *buffer, size_t capacity, const unsigned char **result,
    size_t *result_size) {
  if(!port) return -EINVAL;
  if(port == BFPILOT_DEFAULT_WEB_PORT) {
    *result = original;
    *result_size = size;
    return 0;
  }
  static const char key[] = "\"deeplinkUri\": \"";
  static const char expected[] = BFPILOT_DEEPLINK_URI;
  char uri[sizeof(expected) + 1];
  int uri_size = snprintf(uri, sizeof(uri), "http://127.0.0.1:%u/", (unsigned int)port);
  if(uri_size <= 0 || (size_t)uri_size >= sizeof(uri)) return -EINVAL;

  const size_t key_size = sizeof(key) - 1;
  const size_t expected_size = sizeof(expected) - 1;
  const size_t pattern_size = key_size + expected_size + 1;
  if(size < pattern_size) return -EINVAL;
  size_t offset = 0;
  for(size_t i = 0; i <= size - pattern_size; i++) {
    if(memcmp(original + i, key, key_size) ||
       memcmp(original + i + key_size, expected, expected_size) ||
       original[i + key_size + expected_size] != '"') continue;
    if(offset) return -EINVAL;
    offset = i + key_size;
  }
  if(!offset) return -EINVAL;
  if(size - expected_size > capacity ||
     (size_t)uri_size > capacity - (size - expected_size)) return -ENOSPC;
  size_t suffix_size = size - offset - expected_size;
  memcpy(buffer, original, offset);
  memcpy(buffer + offset, uri, (size_t)uri_size);
  memcpy(buffer + offset + (size_t)uri_size, original + offset + expected_size, suffix_size);
  *result = buffer;
  *result_size = size - expected_size + (size_t)uri_size;
  return 0;
}
