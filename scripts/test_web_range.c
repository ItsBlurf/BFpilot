#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../src/web_range.h"

static void expect(const char *request, size_t size, int expected_status,
                    size_t expected_offset, size_t expected_length,
                    const char *expected_header) {
  size_t offset, length;
  char headers[BFPILOT_RANGE_HEADERS_SIZE];
  assert(web_file_range(request, size, &offset, &length, headers) == expected_status);
  assert(offset == expected_offset && length == expected_length);
  assert(strstr(headers, "Accept-Ranges: bytes\r\n"));
  if(expected_header)
    assert(strstr(headers, expected_header));
  else
    assert(!strstr(headers, "Content-Range"));
}

int main(void) {
  expect("", 100, 200, 0, 100, NULL);
  expect("items=2-5", 100, 200, 0, 100, NULL);
  expect("bytes=0-0", 100, 206, 0, 1, "Content-Range: bytes 0-0/100\r\n");
  expect("bytes=10-14", 100, 206, 10, 5, "Content-Range: bytes 10-14/100\r\n");
  expect("bytes=95-", 100, 206, 95, 5, "Content-Range: bytes 95-99/100\r\n");
  expect("bytes=95-999999999999999999999", 100, 206, 95, 5, "Content-Range: bytes 95-99/100\r\n");
  expect("bytes=-6", 100, 206, 94, 6, "Content-Range: bytes 94-99/100\r\n");
  expect("bytes=-999999999999999999999", 100, 206, 0, 100, "Content-Range: bytes 0-99/100\r\n");
  expect("bytes=100-", 100, 416, 0, 0, "Content-Range: bytes */100\r\n");
  expect("bytes=10-9", 100, 416, 0, 0, "Content-Range: bytes */100\r\n");
  expect("bytes=-0", 100, 416, 0, 0, "Content-Range: bytes */100\r\n");
  expect("bytes=0-1,7-8", 100, 416, 0, 0, "Content-Range: bytes */100\r\n");
  expect("bytes=0-", 0, 416, 0, 0, "Content-Range: bytes */0\r\n");
  puts("PASS regular, open-ended, suffix, overflow, invalid and empty-file ranges");
  return 0;
}
