#pragma once
#include <stdint.h>
#include <sys/stat.h>
#ifdef __cplusplus
extern "C" {
#endif
#define BFMERGE_MAX_ENTRIES 250000U
typedef struct bfpilot_merge_options {
  void *context;
  int (*cancelled)(void *);
  /* Called during preflight and again immediately before mutation. A negative
     errno protects an active control path or pending source from overwrite. */
  int (*protect)(void *, const char *destination, const struct stat *existing);
  void (*progress)(void *, const char *relative, uint32_t done, uint32_t total);
  int preserve_existing;
} bfpilot_merge_options_t;
typedef struct bfpilot_merge_result {
  uint64_t files, bytes;
  /* Staged tree sync, manifest preparation and validation, and entry publication. */
  uint64_t output_sync_us, plan_us, publish_us;
  uint32_t entries, published;
  char error_path[1024];
  int incomplete_output;
} bfpilot_merge_result_t;
/* Merge only into an existing local same-volume directory. On a fresh call,
   finalize/sync the entire stage and validate conflicts before publication.
   Retain an immutable CRC manifest at the explicit private internal path until
   the caller has durably published terminal status and settled helper
   ownership/ACK. Explicit replacement atomically renames complete files.
   Preserve mode checks collisions before publication, creates new files with
   O_EXCL, and seals their contents in the receipt. A failed write leaves the
   exact output and stage for inspection. A missing stage root is accepted
   only when every recorded output is verified. */
int bfpilot_archive_merge(const char *stage, const char *destination,
                          const char *request_id, const char *manifest_path,
                          const bfpilot_merge_options_t *,
                          bfpilot_merge_result_t *);
/* Caller must first settle helper ownership. Verifies the bound receipt before
   removing it; does not remove arbitrary stages or destination contents. */
int bfpilot_archive_merge_forget(const char *stage, const char *destination,
                                 const char *request_id,
                                 const char *manifest_path);
#ifdef __cplusplus
}
#endif
