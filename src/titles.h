/*
 * BFpilot - installed titles: where a title ID is installed, its name and version.
 * Read-only lookups over the console's app/appmeta folders.
 */
#pragma once

#include <stddef.h>

#define BFPILOT_TITLE_BASES 3
extern const char *const bfpilot_title_bases[BFPILOT_TITLE_BASES]; /* /user, /mnt/ext0/user, /mnt/ext1/user */

typedef struct bfpilot_title_info {
  int installed;      /* app/<ID> exists on some base */
  int has_patch;
  char base[32];      /* base holding app/<ID> */
  char name[160];
  char version[32];   /* appmeta contentVersion */
  char meta_dir[96];  /* metadata folder used, empty when none was readable */
  char icon[128];     /* icon0.png path, empty when none exists */
} bfpilot_title_info_t;

/* Fills info for a valid title ID. Returns 0 (info->installed tells if found). */
int bfpilot_title_lookup(const char *title_id, bfpilot_title_info_t *info);
/* Name/version from an appmeta param.json path. 0 or negative errno. */
int bfpilot_title_read_param(const char *path, char *name, size_t name_size, char *version, size_t version_size);
