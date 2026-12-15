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
  char repo[128]; /* owner/repo when "source" names a GitHub project, else "" */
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

/* Resolve a relative icons_url against the catalog's own https URL (or
 * clear it). Call after bfpilot_catalog_parse. */
void bfpilot_catalog_set_base(bfpilot_catalog_t *cat, const char *catalog_url);
void bfpilot_catalog_free(bfpilot_catalog_t *catalog);

/* Version ordering lives in version_compare.h. */
#include "version_compare.h"

/* Validate an icons document {"icons":{key:"data:image/...;base64,..."}} and
 * write a cleaned copy (only valid entries) to out (caller frees).
 * Returns the number of icons kept or a negative errno. */
int bfpilot_catalog_icons_clean(const char *text, size_t size, char **out, size_t *out_size);

/* Find key in a cleaned icons document and decode its picture (caller frees).
 * 0, -ENOENT when the key is missing, or another negative errno. */
int bfpilot_icons_find(const char *doc, size_t size, const char *key, unsigned char **out, size_t *out_size);

/* The picture type from its first bytes: "image/png", "image/jpeg", "image/gif",
 * "image/webp", or NULL for anything else (SVG included: it can carry scripts). */
const char *bfpilot_image_type(const unsigned char *data, size_t size);

/* "https://github.com/owner/repo/..." -> "owner/repo". 0, or -1 for other links. */
int bfpilot_github_repo_of(const char *url, char *out, size_t size);
