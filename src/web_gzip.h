#pragma once

#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define MINIZ_NO_ZLIB_COMPATIBLE_NAMES
#include "../third_party/miniz/miniz.h"

static int web_gzip_accepted(const char *value) {
  for(const char *part = value; *part;) {
    size_t width = strcspn(part, ",");
    const char *end = part + width;
    const char *start = part;
    while(start < end && (*start == ' ' || *start == '\t')) start++;
    const char *name_end = start;
    while(name_end < end && !strchr(" \t;", *name_end)) name_end++;
    if(name_end - start == 4 && !strncasecmp(start, "gzip", 4)) {
      const char *weight = name_end;
      while(weight < end && (*weight == ' ' || *weight == '\t')) weight++;
      if(weight == end) return 1;
      if(*weight++ != ';') return 0;
      while(weight < end && (*weight == ' ' || *weight == '\t')) weight++;
      if(end - weight < 3 || (weight[0] != 'q' && weight[0] != 'Q') || weight[1] != '=') return 0;
      weight += 2;
      char whole = *weight++;
      if(whole != '0' && whole != '1') return 0;
      int positive = whole == '1';
      if(weight < end && *weight == '.') {
        weight++;
        unsigned digits = 0;
        while(weight < end && *weight >= '0' && *weight <= '9') {
          if(++digits > 3 || (whole == '1' && *weight != '0')) return 0;
          positive |= *weight++ != '0';
        }
      }
      while(weight < end && (*weight == ' ' || *weight == '\t')) weight++;
      return weight == end && positive;
    }
    part = end + (*end == ',');
  }
  return 0;
}

static unsigned char *web_gzip_smaller(const void *data, size_t size,
                                       size_t *encoded_size) {
  static const unsigned char header[] = {31, 139, 8, 0, 0, 0, 0, 0, 4, 255};
  if(size <= sizeof(header) + 8 || size > 32U * 1024U * 1024U) return NULL;
  unsigned char *encoded = malloc(size);
  if(!encoded) return NULL;
  mz_stream stream = {0};
  stream.next_in = data;
  stream.avail_in = (unsigned)size;
  stream.next_out = encoded + sizeof(header);
  stream.avail_out = (unsigned)(size - sizeof(header) - 8);
  int rc = mz_deflateInit2(&stream, 1, MZ_DEFLATED, -15, 8, MZ_DEFAULT_STRATEGY);
  if(rc != MZ_OK) {
    free(encoded);
    return NULL;
  }
  rc = mz_deflate(&stream, MZ_FINISH);
  size_t produced = stream.total_out;
  int closed = mz_deflateEnd(&stream);
  if(rc != MZ_STREAM_END || closed != MZ_OK || produced + sizeof(header) + 8 >= size) {
    free(encoded);
    return NULL;
  }
  memcpy(encoded, header, sizeof(header));
  unsigned char *footer = encoded + sizeof(header) + produced;
  mz_ulong crc = mz_crc32(0, data, size);
  for(unsigned i = 0; i < 4; i++) {
    footer[i] = (unsigned char)(crc >> (8 * i));
    footer[i + 4] = (unsigned char)(size >> (8 * i));
  }
  *encoded_size = sizeof(header) + produced + 8;
  return encoded;
}
