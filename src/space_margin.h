#ifndef BFPILOT_SPACE_MARGIN_H
#define BFPILOT_SPACE_MARGIN_H

#include <limits.h>

/*
 * Free space kept in reserve on top of the bytes about to be written.
 * A quarter of the size, between 16 MiB and 256 MiB: a fixed 256 MiB refused
 * even tiny files on small mounts (issue 21), while writes of 1 GiB
 * and more still keep the full reserve.
 */
#define BFPILOT_SPACE_MARGIN_MIN_BYTES (16ULL * 1024ULL * 1024ULL)
#define BFPILOT_SPACE_MARGIN_MAX_BYTES (256ULL * 1024ULL * 1024ULL)

static inline unsigned long long
bfpilot_space_needed(unsigned long long required) {
  unsigned long long margin = required / 4ULL;
  if(margin < BFPILOT_SPACE_MARGIN_MIN_BYTES) {
    margin = BFPILOT_SPACE_MARGIN_MIN_BYTES;
  }
  if(margin > BFPILOT_SPACE_MARGIN_MAX_BYTES) {
    margin = BFPILOT_SPACE_MARGIN_MAX_BYTES;
  }
  return required > ULLONG_MAX - margin ? ULLONG_MAX : required + margin;
}

#endif
