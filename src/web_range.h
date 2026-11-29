#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <strings.h>

#define BFPILOT_RANGE_HEADERS_SIZE 160

static int web_range_number(const char **cursor, size_t *value) {
  const char *p = *cursor;
  if(*p < '0' || *p > '9') return 0;
  size_t number = 0;
  do {
    unsigned digit = (unsigned)(*p++ - '0');
    number = number > (SIZE_MAX - digit) / 10 ? SIZE_MAX : number * 10 + digit;
  } while(*p >= '0' && *p <= '9');
  *cursor = p;
  *value = number;
  return 1;
}

static int web_file_range(const char *range, size_t size, size_t *offset,
                           size_t *length, char headers[BFPILOT_RANGE_HEADERS_SIZE]) {
  *offset = 0;
  *length = size;
  snprintf(headers, BFPILOT_RANGE_HEADERS_SIZE, "Accept-Ranges: bytes\r\n");
  if(strncasecmp(range, "bytes=", 6)) return 200;
  const char *next = range + 6;
  size_t first = 0, last = 0;
  int prefix = web_range_number(&next, &first);
  if(*next == '-') {
    next++;
    int suffix = web_range_number(&next, &last);
    if(!*next && size && (prefix || (suffix && last)) &&
       (!prefix || (first < size && (!suffix || last >= first)))) {
      if(!prefix) first = last < size ? size - last : 0;
      if(!prefix || !suffix || last >= size) last = size - 1;
      *offset = first;
      *length = last - first + 1;
      snprintf(headers, BFPILOT_RANGE_HEADERS_SIZE,
               "Accept-Ranges: bytes\r\nContent-Range: bytes %zu-%zu/%zu\r\n",
               first, last, size);
      return 206;
    }
  }
  *length = 0;
  snprintf(headers, BFPILOT_RANGE_HEADERS_SIZE,
           "Accept-Ranges: bytes\r\nContent-Range: bytes */%zu\r\n", size);
  return 416;
}
