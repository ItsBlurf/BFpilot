#pragma once
#include "paths.h"
#include "pkg_source_wire.h"

#ifndef BFPILOT_PKG_SOURCE_DIRECTORY
#define BFPILOT_PKG_SOURCE_DIRECTORY BFPILOT_DATA_DIR "/pkg-sources"
#endif
#define BFPS_SOURCE_IDLE_SECONDS (24ULL * 60 * 60)
#define BFPS_SOURCE_JOURNAL_MAX (56U + BFPILOT_PKG_SOURCE_REGISTER_MAX)
#define BFPS_SOURCE_SCAN_MAX (BFPILOT_PKG_SOURCE_MAX_RECORDS * 4U)

int bfps_journal_filename(const char *name);
int bfps_journal_read_at(int directory, const char *name, char token[33],
                         uint64_t *seen, char *path, size_t capacity,
                         bfpilot_pkg_source_stamp_t *stamp);
/* Call while holding the backing image's exclusive write lock. */
int bfps_journal_check_image(const char *directory, const char *root, size_t length);
