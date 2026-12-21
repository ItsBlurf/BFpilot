#pragma once
#include <sys/stat.h>
#include <stdio.h>
#include <string.h>

/* Opaque selection revision. Keep native integer precision across JavaScript. */
#define ENTRY_STAMP 160
static inline void entry_stamp(char out[ENTRY_STAMP], const struct stat *st) {
  snprintf(out, ENTRY_STAMP, "%llx-%llx-%x-%llx-%llx-%lx-%llx-%lx",
      (unsigned long long)st->st_dev, (unsigned long long)st->st_ino,
      (unsigned)st->st_mode, (unsigned long long)st->st_size,
      (unsigned long long)st->st_mtim.tv_sec, (unsigned long)st->st_mtim.tv_nsec,
      (unsigned long long)st->st_ctim.tv_sec, (unsigned long)st->st_ctim.tv_nsec);
}

static inline int stamp_matches(const char *expected, const struct stat *st) {
  char actual[ENTRY_STAMP];
  if(!expected || !*expected) return 1; /* Legacy clients */
  entry_stamp(actual, st);
  return !strcmp(expected, actual);
}
