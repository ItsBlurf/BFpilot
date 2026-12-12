/*
 * BFpilot - payload catalog format and version ordering (pure functions).
 *
 * The catalog format is the public payloads_v2.json format used by PLK's
 * Payload Manager mirror and its CUSTOM_REPOSITORIES documentation: either
 * {"name", "icons_url", "payloads": [...]} or a bare array of items.
 */
#pragma once

#include <stddef.h>

#define BFPILOT_CATALOG_MAX_ITEMS 4096
#define BFPILOT_CATALOG_MAX_BYTES (16u << 20)
#define BFPILOT_ICONS_MAX_BYTES (4u << 20)
#define BFPILOT_ICON_MAX_CHARS 12288
#define BFPILOT_ICONS_MAX_KEYS 4096

typedef struct bfpilot_catalog_item {
  char id[96];
  char name[128];
  char filename[128];
  char url[1024];
  char version[64];
  char last_update[40];
  char description[512];
  char category[64];
  char checksum[65];
  char author[96];
  char icon_key[96];
  char details_url[512];
} bfpilot_catalog_item_t;

typedef struct bfpilot_catalog {
  char name[128];
  char icons_url[1024];
  bfpilot_catalog_item_t *items;
  int count;
  int rejected; /* items skipped as invalid */
} bfpilot_catalog_t;

/* Parse a catalog document. 0 or negative errno; *error describes the problem. */
int bfpilot_catalog_parse(const char *text, size_t size, bfpilot_catalog_t *out,
                          char *error, size_t error_size);
void bfpilot_catalog_free(bfpilot_catalog_t *catalog);

/* Compare payload versions: <0 a older, 0 same, >0 a newer.
 * Leading v/V ignored; digit runs compare numerically, letter runs
 * case-insensitively; a number outranks letters; when one version ends,
 * a following letter run on the other means pre-release (older) and a
 * following number means newer (1.2 < 1.2.1, 1.2-beta < 1.2). */
int bfpilot_version_compare(const char *a, const char *b);

/* Validate an icons document {"icons":{key:"data:image/...;base64,..."}} and
 * write a cleaned copy (only valid entries) to out (caller frees).
 * Returns the number of icons kept or a negative errno. */
int bfpilot_catalog_icons_clean(const char *text, size_t size, char **out, size_t *out_size);
