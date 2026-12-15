/*
 * BFpilot - payload catalog format and version ordering. See payload_catalog.h.
 * Written for BFpilot from the published format description (MIT).
 */
#include "payload_catalog.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "https_fetch.h"
#include "json_lite.h"

static int id_char(char c) {
  return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
}

static void slug(const char *in, char *out, size_t size) {
  size_t w = 0;
  int dash = 0;
  for(const char *p = in; *p && w + 1 < size; p++) {
    char c = (char)tolower((unsigned char)*p);
    if(id_char(c) && c != '-') { out[w++] = c; dash = 0; }
    else if(w && !dash) { out[w++] = '-'; dash = 1; }
  }
  while(w && out[w - 1] == '-') w--;
  out[w] = 0;
}

static int parse_item(const jl_doc *d, const jl_node *n, bfpilot_catalog_item_t *it) {
  memset(it, 0, sizeof(*it));
  if(!n || n->type != JL_OBJECT) return -1;
  if(jl_get_string(d, n, "name", it->name, sizeof(it->name)) || !it->name[0]) return -1;
  if(jl_get_string(d, n, "filename", it->filename, sizeof(it->filename))) return -1;
  if(jl_get_string(d, n, "url", it->url, sizeof(it->url))) return -1;
  /* Only plain payload file names, and only HTTPS downloads. */
  const char *dot = strrchr(it->filename, '.');
  if(!it->filename[0] || strchr(it->filename, '/') || strchr(it->filename, '\\') ||
     it->filename[0] == '.' || !dot ||
     (strcasecmp(dot, ".elf") && strcasecmp(dot, ".bin") && strcasecmp(dot, ".js")))
    return -1;
  if(!bfpilot_https_url_allowed(it->url, BFPILOT_HTTPS_ANY)) return -1;
  char raw_id[96] = "";
  const jl_node *idn = jl_get(d, n, "id");
  if(idn) {
    if(jl_string(d, idn, raw_id, sizeof(raw_id))) return -1;
    for(const char *p = raw_id; *p; p++) if(!id_char(*p)) return -1;
    snprintf(it->id, sizeof(it->id), "%s", raw_id);
  }
  if(!it->id[0]) slug(it->name, it->id, sizeof(it->id));
  if(!it->id[0]) return -1;
  const jl_node *cs = jl_get(d, n, "checksum");
  if(cs && cs->type != JL_NULL) {
    if(jl_string(d, cs, it->checksum, sizeof(it->checksum)) || !bfpilot_sha256_hex_valid(it->checksum))
      return -1; /* a malformed checksum is never ignored */
    for(char *p = it->checksum; *p; p++) *p = (char)tolower((unsigned char)*p);
  }
  /* Optional text fields: truncation is fine, wrong types are ignored. */
  jl_get_string(d, n, "version", it->version, sizeof(it->version));
  jl_get_string(d, n, "last_update", it->last_update, sizeof(it->last_update));
  jl_get_string(d, n, "description", it->description, sizeof(it->description));
  jl_get_string(d, n, "category", it->category, sizeof(it->category));
  jl_get_string(d, n, "author", it->author, sizeof(it->author));
  jl_get_string(d, n, "icon_key", it->icon_key, sizeof(it->icon_key));
  jl_get_string(d, n, "details_url", it->details_url, sizeof(it->details_url));
  if(it->details_url[0] && !bfpilot_https_url_allowed(it->details_url, BFPILOT_HTTPS_ANY))
    it->details_url[0] = 0;
  /* PLK's mirror names the original project in "source" (and "source_direct"). */
  static const char *const project_keys[] = {"source", "source_direct", "details_url", NULL};
  for(int i = 0; project_keys[i] && !it->repo[0]; i++) {
    char link[512] = "";
    if(!jl_get_string(d, n, project_keys[i], link, sizeof(link)) &&
       bfpilot_github_repo_of(link, it->repo, sizeof(it->repo)))
      it->repo[0] = 0;
  }
  if(!it->category[0]) snprintf(it->category, sizeof(it->category), "Uncategorized");
  return 0;
}

/* A path such as "icons.json", "sub/icons.json" or "/x/icons.json": no
 * scheme, no "//" host part, no backslashes, spaces or control bytes. */
static int relative_ref_ok(const char *ref) {
  if(!ref[0] || !strncmp(ref, "//", 2) || strlen(ref) >= 512) return 0;
  size_t colon = strcspn(ref, ":"), slash = strcspn(ref, "/");
  if(ref[colon] && colon < slash) return 0;
  for(const unsigned char *c = (const unsigned char *)ref; *c; c++)
    if(*c <= 0x20 || *c == 0x7f || *c == '\\') return 0;
  return 1;
}

void bfpilot_catalog_set_base(bfpilot_catalog_t *cat, const char *catalog_url) {
  const char *ref = cat->icons_url;
  if(!ref[0] || bfpilot_https_url_allowed(ref, BFPILOT_HTTPS_ANY)) return;
  char out[sizeof(cat->icons_url)];
  size_t keep;
  if(ref[0] == '/') {
    const char *host = strstr(catalog_url, "://");
    keep = host ? (size_t)(host + 3 - catalog_url) + strcspn(host + 3, "/?#") : 0;
  } else {
    size_t end = strcspn(catalog_url, "?#");
    keep = end;
    while(keep && catalog_url[keep - 1] != '/') keep--;
  }
  if(!keep || keep + strlen(ref) >= sizeof(out)) {
    cat->icons_url[0] = 0;
    return;
  }
  memcpy(out, catalog_url, keep);
  snprintf(out + keep, sizeof(out) - keep, "%s", ref);
  if(bfpilot_https_url_allowed(out, BFPILOT_HTTPS_ANY)) memcpy(cat->icons_url, out, sizeof(out));
  else cat->icons_url[0] = 0;
}

int bfpilot_catalog_parse(const char *text, size_t size, bfpilot_catalog_t *out,
                          char *error, size_t error_size) {
  memset(out, 0, sizeof(*out));
  if(error_size) error[0] = 0;
  if(size > BFPILOT_CATALOG_MAX_BYTES) {
    snprintf(error, error_size, "Catalog is larger than 16 MiB");
    return -EFBIG;
  }
  jl_doc d;
  if(jl_parse(&d, text, size, 400000)) {
    snprintf(error, error_size, "Catalog is not valid JSON (%s)", d.error);
    jl_free(&d);
    return -EINVAL;
  }
  const jl_node *root = jl_root(&d), *list = NULL;
  if(root->type == JL_ARRAY) list = root;
  else if(root->type == JL_OBJECT) {
    list = jl_get(&d, root, "payloads");
    jl_get_string(&d, root, "name", out->name, sizeof(out->name));
    jl_get_string(&d, root, "icons_url", out->icons_url, sizeof(out->icons_url));
    /* Absolute https, or a plain path relative to the catalog (PLK's mirror
     * uses "icons.json"); see bfpilot_catalog_set_base. */
    if(out->icons_url[0] && !bfpilot_https_url_allowed(out->icons_url, BFPILOT_HTTPS_ANY) &&
       !relative_ref_ok(out->icons_url))
      out->icons_url[0] = 0;
  }
  if(!list || list->type != JL_ARRAY) {
    snprintf(error, error_size, "Catalog has no payload list");
    jl_free(&d);
    return -EINVAL;
  }
  if(list->count > BFPILOT_CATALOG_MAX_ITEMS) {
    snprintf(error, error_size, "Catalog lists more than %d payloads", BFPILOT_CATALOG_MAX_ITEMS);
    jl_free(&d);
    return -EFBIG;
  }
  out->items = calloc(list->count ? list->count : 1, sizeof(*out->items));
  if(!out->items) { jl_free(&d); return -ENOMEM; }
  for(const jl_node *n = jl_first(&d, list); n; n = jl_next(&d, n)) {
    bfpilot_catalog_item_t *it = &out->items[out->count];
    if(parse_item(&d, n, it)) { out->rejected++; continue; }
    int duplicate = 0;
    for(int i = 0; i < out->count; i++) if(!strcmp(out->items[i].id, it->id)) duplicate = 1;
    if(duplicate) { out->rejected++; continue; }
    out->count++;
  }
  jl_free(&d);
  return 0;
}

void bfpilot_catalog_free(bfpilot_catalog_t *c) {
  if(!c) return;
  free(c->items);
  c->items = NULL;
  c->count = 0;
}

/* ---- GitHub projects ---- */

static int slug_part_ok(const char *s, size_t n) {
  if(!n || (n == 1 && s[0] == '.') || (n == 2 && s[0] == '.' && s[1] == '.')) return 0;
  for(size_t i = 0; i < n; i++)
    if(!(isalnum((unsigned char)s[i]) || s[i] == '-' || s[i] == '_' || s[i] == '.')) return 0;
  return 1;
}

int bfpilot_github_repo_of(const char *url, char *out, size_t size) {
  static const char prefix[] = "https://github.com/";
  if(!url || strncasecmp(url, prefix, sizeof(prefix) - 1)) return -1;
  const char *owner = url + sizeof(prefix) - 1;
  size_t on = strcspn(owner, "/?#");
  if(owner[on] != '/') return -1;
  const char *name = owner + on + 1;
  size_t nn = strcspn(name, "/?#");
  if(nn > 4 && !strncasecmp(name + nn - 4, ".git", 4)) nn -= 4;
  if(!slug_part_ok(owner, on) || !slug_part_ok(name, nn) || on + nn + 2 > size || on + nn + 1 >= 128) return -1;
  snprintf(out, size, "%.*s/%.*s", (int)on, owner, (int)nn, name);
  return 0;
}

/* ---- icons ---- */

const char *bfpilot_image_type(const unsigned char *d, size_t n) {
  if(n >= 8 && !memcmp(d, "\x89PNG\r\n\x1a\n", 8)) return "image/png";
  if(n >= 3 && d[0] == 0xff && d[1] == 0xd8 && d[2] == 0xff) return "image/jpeg";
  if(n >= 6 && (!memcmp(d, "GIF87a", 6) || !memcmp(d, "GIF89a", 6))) return "image/gif";
  if(n >= 12 && !memcmp(d, "RIFF", 4) && !memcmp(d + 8, "WEBP", 4)) return "image/webp";
  return NULL;
}

static int b64_value(unsigned char c) {
  if(c >= 'A' && c <= 'Z') return c - 'A';
  if(c >= 'a' && c <= 'z') return c - 'a' + 26;
  if(c >= '0' && c <= '9') return c - '0' + 52;
  if(c == '+') return 62;
  if(c == '/') return 63;
  return -1;
}

/* Strict base64: whole groups, padding only at the end. */
static int b64_decode(const char *in, size_t n, unsigned char **out, size_t *out_size) {
  if(!n || n % 4) return -EINVAL;
  size_t pad = (in[n - 1] == '=') + (in[n - 2] == '=');
  unsigned char *buf = malloc(n / 4 * 3);
  if(!buf) return -ENOMEM;
  size_t w = 0;
  for(size_t i = 0; i < n; i += 4) {
    int v[4];
    for(int k = 0; k < 4; k++) {
      int last = i + 4 == n;
      v[k] = (last && k >= 4 - (int)pad) ? 0 : b64_value((unsigned char)in[i + k]);
      if(v[k] < 0) { free(buf); return -EINVAL; }
    }
    unsigned long g = ((unsigned long)v[0] << 18) | ((unsigned long)v[1] << 12) | ((unsigned long)v[2] << 6) | (unsigned long)v[3];
    buf[w++] = (unsigned char)(g >> 16);
    buf[w++] = (unsigned char)(g >> 8);
    buf[w++] = (unsigned char)g;
  }
  *out = buf;
  *out_size = w - pad;
  return 0;
}

static int icon_value_ok(const char *v) {
  size_t n = strlen(v);
  if(n > BFPILOT_ICON_MAX_CHARS) return 0;
  static const char *const prefixes[] = {"data:image/png;base64,", "data:image/jpeg;base64,",
                                         "data:image/jpg;base64,", "data:image/webp;base64,", NULL};
  for(int i = 0; prefixes[i]; i++) {
    size_t pl = strlen(prefixes[i]);
    if(n > pl && !strncasecmp(v, prefixes[i], pl)) {
      for(const char *p = v + pl; *p; p++)
        if(!(isalnum((unsigned char)*p) || *p == '+' || *p == '/' || *p == '=')) return 0;
      return 1;
    }
  }
  return 0; /* SVG is refused: it can carry scripts */
}

int bfpilot_catalog_icons_clean(const char *text, size_t size, char **out, size_t *out_size) {
  *out = NULL;
  if(size > BFPILOT_ICONS_MAX_BYTES) return -EFBIG;
  jl_doc d;
  if(jl_parse(&d, text, size, 3 * BFPILOT_ICONS_MAX_KEYS + 16)) { jl_free(&d); return -EINVAL; }
  const jl_node *icons = jl_get(&d, jl_root(&d), "icons");
  if(!icons || icons->type != JL_OBJECT || icons->count > BFPILOT_ICONS_MAX_KEYS) {
    jl_free(&d);
    return -EINVAL;
  }
  jw_buf b = {0};
  int first = 1, kept = 0;
  char *value = malloc(BFPILOT_ICON_MAX_CHARS + 2);
  if(!value) { jl_free(&d); return -ENOMEM; }
  jw_raw(&b, "{\"icons\":{");
  for(const jl_node *n = jl_first(&d, icons); n; n = jl_next(&d, n)) {
    char key[96];
    if(jl_key(&d, n, key, sizeof(key)) || !key[0]) continue;
    if(jl_string(&d, n, value, BFPILOT_ICON_MAX_CHARS + 2) || !icon_value_ok(value)) continue;
    jw_key(&b, &first, key);
    jw_str(&b, value);
    kept++;
  }
  jw_raw(&b, "}}");
  free(value);
  jl_free(&d);
  if(b.failed) { jw_free(&b); return -ENOMEM; }
  *out = b.data;
  *out_size = b.len;
  return kept;
}

int bfpilot_icons_find(const char *doc, size_t size, const char *key, unsigned char **out, size_t *out_size) {
  *out = NULL;
  *out_size = 0;
  if(!key || !key[0]) return -ENOENT;
  jl_doc d;
  if(jl_parse(&d, doc, size, 3 * BFPILOT_ICONS_MAX_KEYS + 16)) { jl_free(&d); return -EINVAL; }
  const jl_node *icons = jl_get(&d, jl_root(&d), "icons");
  const jl_node *n = icons && icons->type == JL_OBJECT ? jl_get(&d, icons, key) : NULL;
  int rc = n ? 0 : -ENOENT;
  char *value = rc ? NULL : malloc(BFPILOT_ICON_MAX_CHARS + 2);
  if(!rc && !value) rc = -ENOMEM;
  if(!rc && (jl_string(&d, n, value, BFPILOT_ICON_MAX_CHARS + 2) || !icon_value_ok(value))) rc = -EINVAL;
  if(!rc) {
    const char *comma = strchr(value, ',');
    rc = b64_decode(comma + 1, strlen(comma + 1), out, out_size);
    if(!rc && !bfpilot_image_type(*out, *out_size)) { free(*out); *out = NULL; *out_size = 0; rc = -EINVAL; }
  }
  free(value);
  jl_free(&d);
  return rc;
}
