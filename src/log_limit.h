#pragma once

#include <stdio.h>
#include <sys/stat.h>

/* A log that is only ever appended to would grow without end. Past 1 MiB it
 * becomes the ".old" log, and the next line starts a new one. Checks the open
 * file: after a drive error no further path may be looked up. */
static inline void bfpilot_log_limit(int fd, const char *path) {
  struct stat st;
  char old[512];
  if(fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_size <= 1024 * 1024) return;
  if(snprintf(old, sizeof(old), "%s.old", path) < (int)sizeof(old)) (void)rename(path, old);
}
