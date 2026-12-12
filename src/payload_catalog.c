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
  if(!it->category[0]) snprintf(it->category, sizeof(it->category), "Uncategorized");
  return 0;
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
    if(out->icons_url[0] && !bfpilot_https_url_allowed(out->icons_url, BFPILOT_HTTPS_ANY))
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

/* ---- version ordering ---- */

typedef struct { const char *p; size_t n; int number; } vtok;

static int next_token(const char **s, vtok *t) {
  while(**s && !isalnum((unsigned char)**s)) (*s)++;
  if(!**s) return 0;
  t->p = *s;
  t->number = isdigit((unsigned char)**s) != 0;
  while(**s && isalnum((unsigned char)**s) && (isdigit((unsigned char)**s) != 0) == t->number) (*s)++;
  t->n = (size_t)(*s - t->p);
  return 1;
}

static int cmp_numbers(const vtok *a, const vtok *b) {
  const char *x = a->p, *y = b->p;
  size_t xn = a->n, yn = b->n;
  while(xn > 1 && *x == '0') { x++; xn--; }
  while(yn > 1 && *y == '0') { y++; yn--; }
  if(xn != yn) return xn < yn ? -1 : 1;
  int c = memcmp(x, y, xn);
  return c < 0 ? -1 : c > 0;
}

static int cmp_words(const vtok *a, const vtok *b) {
  size_t n = a->n < b->n ? a->n : b->n;
  int c = strncasecmp(a->p, b->p, n);
  if(c) return c < 0 ? -1 : 1;
  return a->n == b->n ? 0 : (a->n < b->n ? -1 : 1);
}

int bfpilot_version_compare(const char *a, const char *b) {
  if(!a) a = "";
  if(!b) b = "";
  while(isspace((unsigned char)*a)) a++;
  while(isspace((unsigned char)*b)) b++;
  if(*a == 'v' || *a == 'V') a++;
  if(*b == 'v' || *b == 'V') b++;
  for(;;) {
    vtok x, y;
    int hx = next_token(&a, &x), hy = next_token(&b, &y);
    if(!hx && !hy) return 0;
    if(!hx) return y.number ? -1 : 1; /* 1.2 < 1.2.1 ; 1.2 > 1.2-beta */
    if(!hy) return x.number ? 1 : -1;
    if(x.number != y.number) return x.number ? 1 : -1;
    int c = x.number ? cmp_numbers(&x, &y) : cmp_words(&x, &y);
    if(c) return c;
  }
}

/* ---- icons ---- */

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
