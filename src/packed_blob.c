/*
 * BFpilot - unpacks embedded files. See packed_blob.h (MIT).
 * The decoder is Igor Pavlov's public-domain LZMA SDK, which the archive
 * code already carries.
 */
#include "packed_blob.h"

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "../third_party/unrar-ps5/lzma2601/C/LzmaDec.h"

#define BLOB_HEADER 17U
#define BLOB_MAX (64U * 1024U * 1024U)

static void *blob_alloc(ISzAllocPtr p, size_t size) { (void)p; return malloc(size); }
static void blob_free(ISzAllocPtr p, void *address) { (void)p; free(address); }

int bfpilot_blob_unpack(const unsigned char *packed, size_t packed_size,
                        void **out, size_t *out_size) {
  static const ISzAlloc alloc = {blob_alloc, blob_free};
  *out = NULL;
  *out_size = 0;
  if(packed_size < BLOB_HEADER || memcmp(packed, "BFLZ", 4)) return -EINVAL;
  uint64_t size = 0;
  for(int i = 7; i >= 0; i--) size = size << 8 | packed[9 + i];
  if(!size || size > BLOB_MAX) return -EINVAL;
  unsigned char *data = malloc((size_t)size + 1);
  if(!data) return -ENOMEM;
  SizeT done = (SizeT)size, used = (SizeT)(packed_size - BLOB_HEADER);
  ELzmaStatus status;
  SRes rc = LzmaDecode(data, &done, packed + BLOB_HEADER, &used, packed + 4,
                       LZMA_PROPS_SIZE, LZMA_FINISH_END, &status, &alloc);
  if(rc != SZ_OK || done != size) {
    free(data);
    return rc == SZ_ERROR_MEM ? -ENOMEM : -EINVAL;
  }
  data[size] = 0;
  *out = data;
  *out_size = (size_t)size;
  return 0;
}
