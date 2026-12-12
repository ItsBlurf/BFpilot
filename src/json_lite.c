/*
 * BFpilot - small JSON reader and writer (MIT). See json_lite.h.
 */
#include "json_lite.h"

#include <errno.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define JL_MAX_DEPTH 32

typedef struct {
  jl_doc *doc;
  size_t pos;
} jl_parser;

static void fail(jl_parser *p, const char *what) {
  if(!p->doc->error[0])
    snprintf(p->doc->error, sizeof(p->doc->error), "%s at byte %zu", what, p->pos);
}

static void skip_ws(jl_parser *p) {
  const char *t = p->doc->text;
  while(p->pos < p->doc->size &&
        (t[p->pos] == ' ' || t[p->pos] == '\t' || t[p->pos] == '\n' || t[p->pos] == '\r'))
    p->pos++;
}

static int32_t new_node(jl_parser *p, uint8_t type) {
  jl_doc *d = p->doc;
  if(d->used >= d->cap) { fail(p, "too many values"); return -1; }
  jl_node *n = &d->nodes[d->used];
  memset(n, 0, sizeof(*n));
  n->type = type;
  n->first = -1;
  n->next = -1;
  return (int32_t)d->used++;
}

/* Validates a string at p->pos (opening quote) and returns its body span. */
static int scan_string(jl_parser *p, uint32_t *off, uint32_t *len) {
  const char *t = p->doc->text;
  size_t size = p->doc->size;
  if(p->pos >= size || t[p->pos] != '"') { fail(p, "expected string"); return -1; }
  size_t start = ++p->pos;
  while(p->pos < size) {
    unsigned char c = (unsigned char)t[p->pos];
    if(c == '"') {
      if(start > UINT32_MAX || p->pos - start > UINT32_MAX) { fail(p, "string too long"); return -1; }
      *off = (uint32_t)start;
      *len = (uint32_t)(p->pos - start);
      p->pos++;
      return 0;
    }
    if(c < 0x20) { fail(p, "control character in string"); return -1; }
    if(c == '\\') {
      if(++p->pos >= size) break;
      char e = t[p->pos];
      if(e == 'u') {
        for(int i = 1; i <= 4; i++) {
          char h = p->pos + i < size ? t[p->pos + i] : 0;
          if(!((h >= '0' && h <= '9') || (h >= 'a' && h <= 'f') || (h >= 'A' && h <= 'F'))) {
            fail(p, "bad unicode escape"); return -1;
          }
        }
        p->pos += 4;
      } else if(!strchr("\"\\/bfnrt", e) || !e) {
        fail(p, "bad escape"); return -1;
      }
    }
    p->pos++;
  }
  fail(p, "unterminated string");
  return -1;
}

static int32_t parse_value(jl_parser *p, int depth);

static int32_t parse_container(jl_parser *p, int depth, int object) {
  int32_t self = new_node(p, object ? JL_OBJECT : JL_ARRAY);
  if(self < 0) return -1;
  const char *t = p->doc->text;
  size_t start = p->pos;
  p->pos++; /* [ or { */
  int32_t last = -1;
  skip_ws(p);
  char close = object ? '}' : ']';
  if(p->pos < p->doc->size && t[p->pos] == close) {
    p->pos++;
  } else {
    for(;;) {
      uint32_t key_off = 0, key_len = 0;
      if(object) {
        skip_ws(p);
        if(scan_string(p, &key_off, &key_len)) return -1;
        skip_ws(p);
        if(p->pos >= p->doc->size || t[p->pos] != ':') { fail(p, "expected ':'"); return -1; }
        p->pos++;
      }
      int32_t child = parse_value(p, depth + 1);
      if(child < 0) return -1;
      jl_node *nodes = p->doc->nodes;
      nodes[child].key_off = key_off;
      nodes[child].key_len = key_len;
      if(last < 0) nodes[self].first = child;
      else nodes[last].next = child;
      last = child;
      nodes[self].count++;
      skip_ws(p);
      if(p->pos >= p->doc->size) { fail(p, "unterminated container"); return -1; }
      if(t[p->pos] == ',') { p->pos++; continue; }
      if(t[p->pos] == close) { p->pos++; break; }
      fail(p, object ? "expected ',' or '}'" : "expected ',' or ']'");
      return -1;
    }
  }
  p->doc->nodes[self].off = (uint32_t)start;
  p->doc->nodes[self].len = (uint32_t)(p->pos - start);
  return self;
}

static int32_t parse_value(jl_parser *p, int depth) {
  if(depth > JL_MAX_DEPTH) { fail(p, "nested too deeply"); return -1; }
  skip_ws(p);
  const char *t = p->doc->text;
  size_t size = p->doc->size;
  if(p->pos >= size) { fail(p, "unexpected end"); return -1; }
  char c = t[p->pos];
  if(c == '{' || c == '[') return parse_container(p, depth, c == '{');
  if(c == '"') {
    int32_t n = new_node(p, JL_STRING);
    if(n < 0) return -1;
    uint32_t off, len;
    if(scan_string(p, &off, &len)) return -1;
    p->doc->nodes[n].off = off;
    p->doc->nodes[n].len = len;
    return n;
  }
  static const struct { const char *word; uint8_t type; } words[] = {
    {"true", JL_BOOL}, {"false", JL_BOOL}, {"null", JL_NULL}};
  for(size_t i = 0; i < sizeof(words) / sizeof(words[0]); i++) {
    size_t wl = strlen(words[i].word);
    if(size - p->pos >= wl && !memcmp(t + p->pos, words[i].word, wl)) {
      int32_t n = new_node(p, words[i].type);
      if(n < 0) return -1;
      p->doc->nodes[n].off = (uint32_t)p->pos;
      p->doc->nodes[n].len = (uint32_t)wl;
      p->pos += wl;
      return n;
    }
  }
  if(c == '-' || (c >= '0' && c <= '9')) {
    size_t start = p->pos;
    if(t[p->pos] == '-') p->pos++;
    if(p->pos >= size || t[p->pos] < '0' || t[p->pos] > '9') { fail(p, "bad number"); return -1; }
    if(t[p->pos] == '0') p->pos++;
    else while(p->pos < size && t[p->pos] >= '0' && t[p->pos] <= '9') p->pos++;
    if(p->pos < size && t[p->pos] == '.') {
      p->pos++;
      if(p->pos >= size || t[p->pos] < '0' || t[p->pos] > '9') { fail(p, "bad number"); return -1; }
      while(p->pos < size && t[p->pos] >= '0' && t[p->pos] <= '9') p->pos++;
    }
    if(p->pos < size && (t[p->pos] == 'e' || t[p->pos] == 'E')) {
      p->pos++;
      if(p->pos < size && (t[p->pos] == '+' || t[p->pos] == '-')) p->pos++;
      if(p->pos >= size || t[p->pos] < '0' || t[p->pos] > '9') { fail(p, "bad number"); return -1; }
      while(p->pos < size && t[p->pos] >= '0' && t[p->pos] <= '9') p->pos++;
    }
    int32_t n = new_node(p, JL_NUMBER);
    if(n < 0) return -1;
    p->doc->nodes[n].off = (uint32_t)start;
    p->doc->nodes[n].len = (uint32_t)(p->pos - start);
    return n;
  }
  fail(p, "unexpected character");
  return -1;
}

int jl_parse(jl_doc *doc, const char *text, size_t size, uint32_t max_nodes) {
  memset(doc, 0, sizeof(*doc));
  if(!text || size >= UINT32_MAX || !max_nodes) {
    snprintf(doc->error, sizeof(doc->error), "invalid input");
    return -1;
  }
  doc->text = text;
  doc->size = size;
  /* Reserve what this text needs: at most one value per container, comma and
   * the root. Characters inside strings do not count. */
  size_t values = 1;
  int quoted = 0;
  for(size_t i = 0; i < size; i++) {
    if(quoted) {
      if(text[i] == '\\') i++;
      else if(text[i] == '"') quoted = 0;
    } else if(text[i] == '"') quoted = 1;
    else values += text[i] == ',' || text[i] == '[' || text[i] == '{';
  }
  uint32_t cap = values < max_nodes ? (uint32_t)values : max_nodes;
  doc->nodes = calloc(cap, sizeof(jl_node));
  if(!doc->nodes) {
    snprintf(doc->error, sizeof(doc->error), "out of memory");
    return -1;
  }
  doc->cap = cap;
  jl_parser p = {doc, 0};
  if(size >= 3 && !memcmp(text, "\xef\xbb\xbf", 3)) p.pos = 3;
  if(parse_value(&p, 0) < 0) return -1;
  skip_ws(&p);
  if(p.pos != size) { fail(&p, "trailing data"); return -1; }
  return 0;
}

void jl_free(jl_doc *doc) {
  if(!doc) return;
  free(doc->nodes);
  doc->nodes = NULL;
  doc->used = doc->cap = 0;
}

const jl_node *jl_root(const jl_doc *doc) {
  return doc && doc->used ? &doc->nodes[0] : NULL;
}

const jl_node *jl_first(const jl_doc *doc, const jl_node *c) {
  if(!doc || !c || (c->type != JL_ARRAY && c->type != JL_OBJECT) || c->first < 0) return NULL;
  return &doc->nodes[c->first];
}

const jl_node *jl_next(const jl_doc *doc, const jl_node *n) {
  if(!doc || !n || n->next < 0) return NULL;
  return &doc->nodes[n->next];
}

static int put_utf8(char *out, size_t size, size_t *w, unsigned long cp) {
  char tmp[4];
  size_t n;
  if(cp < 0x80) { tmp[0] = (char)cp; n = 1; }
  else if(cp < 0x800) { tmp[0] = (char)(0xC0 | (cp >> 6)); tmp[1] = (char)(0x80 | (cp & 0x3F)); n = 2; }
  else if(cp < 0x10000) {
    tmp[0] = (char)(0xE0 | (cp >> 12)); tmp[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
    tmp[2] = (char)(0x80 | (cp & 0x3F)); n = 3;
  } else {
    tmp[0] = (char)(0xF0 | (cp >> 18)); tmp[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
    tmp[2] = (char)(0x80 | ((cp >> 6) & 0x3F)); tmp[3] = (char)(0x80 | (cp & 0x3F)); n = 4;
  }
  if(*w + n >= size) return 1;
  memcpy(out + *w, tmp, n);
  *w += n;
  return 0;
}

static unsigned long hex4(const char *s) {
  unsigned long v = 0;
  for(int i = 0; i < 4; i++) {
    char c = s[i];
    v <<= 4;
    if(c >= '0' && c <= '9') v |= (unsigned long)(c - '0');
    else if(c >= 'a' && c <= 'f') v |= (unsigned long)(c - 'a' + 10);
    else v |= (unsigned long)(c - 'A' + 10);
  }
  return v;
}

/* Decodes an escaped span (already validated by the parser). */
static int decode_span(const char *s, size_t len, char *out, size_t size) {
  if(!size) return 1;
  size_t w = 0;
  int truncated = 0;
  for(size_t i = 0; i < len && !truncated; i++) {
    char c = s[i];
    if(c != '\\') {
      if(w + 1 >= size) { truncated = 1; break; }
      out[w++] = c;
      continue;
    }
    char e = s[++i];
    char simple = 0;
    switch(e) {
      case '"': simple = '"'; break;
      case '\\': simple = '\\'; break;
      case '/': simple = '/'; break;
      case 'b': simple = '\b'; break;
      case 'f': simple = '\f'; break;
      case 'n': simple = '\n'; break;
      case 'r': simple = '\r'; break;
      case 't': simple = '\t'; break;
      case 'u': {
        unsigned long cp = hex4(s + i + 1);
        i += 4;
        if(cp >= 0xD800 && cp <= 0xDBFF && i + 6 < len && s[i + 1] == '\\' && s[i + 2] == 'u') {
          unsigned long lo = hex4(s + i + 3);
          if(lo >= 0xDC00 && lo <= 0xDFFF) {
            cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
            i += 6;
          } else cp = 0xFFFD;
        } else if(cp >= 0xD800 && cp <= 0xDFFF) cp = 0xFFFD;
        if(cp == 0) cp = 0xFFFD; /* never embed NUL in C strings */
        truncated = put_utf8(out, size, &w, cp);
        continue;
      }
      default: out[w] = 0; return -1;
    }
    if(w + 1 >= size) { truncated = 1; break; }
    out[w++] = simple;
  }
  out[w] = 0;
  return truncated;
}

int jl_string(const jl_doc *doc, const jl_node *node, char *out, size_t size) {
  if(size) out[0] = 0;
  if(!doc || !node || node->type != JL_STRING) return -1;
  return decode_span(doc->text + node->off, node->len, out, size);
}

int jl_key(const jl_doc *doc, const jl_node *node, char *out, size_t size) {
  if(size) out[0] = 0;
  if(!doc || !node) return -1;
  return decode_span(doc->text + node->key_off, node->key_len, out, size);
}

const jl_node *jl_get(const jl_doc *doc, const jl_node *object, const char *key) {
  if(!doc || !object || object->type != JL_OBJECT || !key) return NULL;
  size_t kl = strlen(key);
  const jl_node *found = NULL;
  for(const jl_node *n = jl_first(doc, object); n; n = jl_next(doc, n)) {
    const char *k = doc->text + n->key_off;
    int match;
    if(!memchr(k, '\\', n->key_len)) {
      match = n->key_len == kl && !memcmp(k, key, kl);
    } else {
      char buf[256];
      match = jl_key(doc, n, buf, sizeof(buf)) == 0 && !strcmp(buf, key);
    }
    if(match) found = n; /* last duplicate wins, like most parsers */
  }
  return found;
}

int jl_get_string(const jl_doc *doc, const jl_node *object, const char *key,
                  char *out, size_t size) {
  const jl_node *n = jl_get(doc, object, key);
  if(!n) { if(size) out[0] = 0; return -1; }
  return jl_string(doc, n, out, size);
}

int jl_int64(const jl_doc *doc, const jl_node *node, long long *out) {
  if(!doc || !node || node->type != JL_NUMBER || node->len > 20) return -1;
  char buf[24];
  memcpy(buf, doc->text + node->off, node->len);
  buf[node->len] = 0;
  if(strpbrk(buf, ".eE")) return -1;
  errno = 0;
  char *end = NULL;
  long long v = strtoll(buf, &end, 10);
  if(errno || !end || *end) return -1;
  *out = v;
  return 0;
}

long long jl_get_int64(const jl_doc *doc, const jl_node *object, const char *key,
                       long long fallback) {
  long long v;
  return jl_int64(doc, jl_get(doc, object, key), &v) ? fallback : v;
}

int jl_bool(const jl_node *node, int *out) {
  if(!node || node->type != JL_BOOL) return -1;
  *out = node->len == 4;
  return 0;
}

int jl_get_bool(const jl_doc *doc, const jl_node *object, const char *key, int fallback) {
  int v;
  return jl_bool(jl_get(doc, object, key), &v) ? fallback : v;
}

/* ---- writer ---- */

static int jw_reserve(jw_buf *b, size_t extra) {
  if(b->failed) return -1;
  if(b->len + extra + 1 <= b->cap) return 0;
  size_t cap = b->cap ? b->cap : 1024;
  while(cap < b->len + extra + 1) {
    if(cap > SIZE_MAX / 2) { b->failed = 1; return -1; }
    cap *= 2;
  }
  char *d = realloc(b->data, cap);
  if(!d) { b->failed = 1; return -1; }
  b->data = d;
  b->cap = cap;
  return 0;
}

void jw_rawn(jw_buf *b, const char *text, size_t n) {
  if(jw_reserve(b, n)) return;
  memcpy(b->data + b->len, text, n);
  b->len += n;
  b->data[b->len] = 0;
}

void jw_raw(jw_buf *b, const char *text) { jw_rawn(b, text, strlen(text)); }

void jw_fmt(jw_buf *b, const char *fmt, ...) {
  if(b->failed) return;
  va_list ap;
  va_start(ap, fmt);
  char small[256];
  int n = vsnprintf(small, sizeof(small), fmt, ap);
  va_end(ap);
  if(n < 0) { b->failed = 1; return; }
  if((size_t)n < sizeof(small)) { jw_rawn(b, small, (size_t)n); return; }
  if(jw_reserve(b, (size_t)n)) return;
  va_start(ap, fmt);
  vsnprintf(b->data + b->len, (size_t)n + 1, fmt, ap);
  va_end(ap);
  b->len += (size_t)n;
}

void jw_str(jw_buf *b, const char *text) {
  jw_rawn(b, "\"", 1);
  if(text) {
    for(const unsigned char *s = (const unsigned char *)text; *s; s++) {
      unsigned char c = *s;
      if(c == '"') jw_rawn(b, "\\\"", 2);
      else if(c == '\\') jw_rawn(b, "\\\\", 2);
      else if(c == '\n') jw_rawn(b, "\\n", 2);
      else if(c == '\r') jw_rawn(b, "\\r", 2);
      else if(c == '\t') jw_rawn(b, "\\t", 2);
      else if(c < 0x20 || c == 0x7f) jw_fmt(b, "\\u%04x", c);
      else if(c == '<') jw_rawn(b, "\\u003c", 6); /* safe inside HTML too */
      else jw_rawn(b, (const char *)s, 1);
    }
  }
  jw_rawn(b, "\"", 1);
}

void jw_key(jw_buf *b, int *first, const char *key) {
  if(!*first) jw_rawn(b, ",", 1);
  *first = 0;
  jw_str(b, key);
  jw_rawn(b, ":", 1);
}

void jw_free(jw_buf *b) {
  free(b->data);
  memset(b, 0, sizeof(*b));
}
