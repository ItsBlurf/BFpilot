#include "space_margin.h"
#include <assert.h>
#include <stdio.h>

#define MIB (1024ULL * 1024ULL)

int main(void) {
  /* issue 21: 697072 bytes onto a mount with 158334976 bytes free */
  assert(bfpilot_space_needed(697072ULL) <= 158334976ULL);
  assert(bfpilot_space_needed(1) == 1 + 16 * MIB);
  assert(bfpilot_space_needed(64 * MIB) == 80 * MIB);
  assert(bfpilot_space_needed(400 * MIB) == 500 * MIB);
  assert(bfpilot_space_needed(1024 * MIB) == 1280 * MIB);
  assert(bfpilot_space_needed(100000 * MIB) == 100256 * MIB);
  assert(bfpilot_space_needed(ULLONG_MAX) == ULLONG_MAX);
  assert(bfpilot_space_needed(ULLONG_MAX - 256 * MIB) == ULLONG_MAX);

  unsigned long long last = 0;
  for(unsigned long long size = 0; size < 4096 * MIB; size += 333333ULL) {
    unsigned long long needed = bfpilot_space_needed(size);
    assert(needed > size && needed >= last);
    assert(needed - size <= 256 * MIB);
    last = needed;
  }
  puts("space margin checks passed");
  return 0;
}
