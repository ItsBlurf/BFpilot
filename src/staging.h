#ifndef BFPILOT_STAGING_H
#define BFPILOT_STAGING_H
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
/* 1 when path is on a /mnt/usbN or /mnt/extN drive that is not mounted. The folder
 * then belongs to the RAM disk at /mnt: whatever is written there is lost. */
int bfpilot_drive_missing(const char *path);
/* parent must exist. Select a private stage on the same filesystem, outside
 * homebrew game directories. The caller creates the leaf exclusively. */
int bfpilot_stage_path(const char *parent, const char *kind, char *out, size_t size);
int bfpilot_stage_path_avoiding(const char *parent, const char *kind,
                               const char *source, char *out, size_t size);
/* Owner PID encoded in a stage name of this kind, or -1 if it is not one. */
long bfpilot_stage_owner(const char *name, const char *kind);
int bfpilot_stage_process_alive(long pid);
long bfpilot_stage_seconds(void); /* the clock in stage names */
/* Remove stages of kind directly under base whose creating process has exited.
 * began: bfpilot_stage_seconds() from before this process could create one.
 * Entries of a live process, other kinds, links and other devices are kept. */
int bfpilot_stage_sweep_base(const char *base, const char *kind,
                             int (*remove)(const char *path),
                             int (*alive)(long pid), long began);
/* Both sweeps return a removal count or negative errno on interrupted cleanup. */
int bfpilot_stage_sweep(const char *kind, int (*remove)(const char *path), long began);
#ifdef __cplusplus
}
#endif
#endif
