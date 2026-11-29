/* Verify negotiation and write a large reproducible gzip fixture to stdout.
 * Compare decompressed stdout with 1 MiB of repeated "BFpilot\n". */
#include <assert.h>
#include <stdio.h>
#include "../src/web_gzip.h"

int main(void) {
  const char *accepted[] = {"gzip", "  GZIP , deflate", "deflate, gzip;q=0.001, br",
                            "gzip; q=1.000", "br, gzip;q=0.4"};
  const char *declined[] = {"", "br,deflate", "*", "xgzip", "gzip;q=0",
                            "gzip;q=0.000, deflate", "gzip;q=1.001", "gzip;q=0.0001",
                            "gzip;q=2", "gzip;other=1", "gzip q=1", ", , deflate"};
  for(size_t i = 0; i < sizeof(accepted) / sizeof(accepted[0]); i++)
    assert(web_gzip_accepted(accepted[i]));
  for(size_t i = 0; i < sizeof(declined) / sizeof(declined[0]); i++)
    assert(!web_gzip_accepted(declined[i]));

  size_t size = 1024U * 1024U, compressed_size = 0;
  char *input = malloc(size);
  assert(input != NULL);
  for(size_t i = 0; i < size; i += 8)
    memcpy(input + i, "BFpilot\n", 8);
  unsigned char *data = web_gzip_smaller(input, size, &compressed_size);
  assert(data && compressed_size < size / 20);
  assert(fwrite(data, 1, compressed_size, stdout) == compressed_size);
  free(data);
  free(input);
  return 0;
}
