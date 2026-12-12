/*
 * BFpilot - small JSON reader and writer (MIT).
 *
 * The reader parses a complete document into a flat node array with bounded
 * depth and node count. Strings stay escaped in the source text and are
 * decoded on request. The writer appends to a growable buffer.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

enum { JL_NULL = 1, JL_BOOL, JL_NUMBER, JL_STRING, JL_ARRAY, JL_OBJECT };

typedef struct jl_node {
  uint8_t type;
  uint32_t key_off, key_len;   /* member key (escaped text, no quotes); 0 len if none */
  uint32_t off, len;           /* value text; strings exclude quotes */
  int32_t first;               /* first child index, -1 if none */
  int32_t next;                /* next sibling index, -1 if none */
  uint32_t count;              /* children of arrays/objects */
} jl_node;

typedef struct jl_doc {
  const char *text;
  size_t size;
  jl_node *nodes;
  uint32_t used, cap;
  char error[64];
} jl_doc;

/* Parse text (not copied; must outlive the doc). max_nodes bounds memory.
 * Returns 0, or -1 with doc->error set. Always call jl_free. */
int jl_parse(jl_doc *doc, const char *text, size_t size, uint32_t max_nodes);
void jl_free(jl_doc *doc);

const jl_node *jl_root(const jl_doc *doc);
const jl_node *jl_get(const jl_doc *doc, const jl_node *object, const char *key);
const jl_node *jl_first(const jl_doc *doc, const jl_node *container);
const jl_node *jl_next(const jl_doc *doc, const jl_node *node);

/* Decode a string node: 0 ok, 1 truncated (still terminated), -1 not a string
 * or invalid escape. out is always terminated when size > 0. */
int jl_string(const jl_doc *doc, const jl_node *node, char *out, size_t size);
/* Shortcut: member string or "" (returns as jl_string, -1 when absent). */
int jl_get_string(const jl_doc *doc, const jl_node *object, const char *key,
                  char *out, size_t size);
/* Integer number (no fraction/exponent): 0 ok, -1 otherwise. */
int jl_int64(const jl_doc *doc, const jl_node *node, long long *out);
long long jl_get_int64(const jl_doc *doc, const jl_node *object, const char *key,
                       long long fallback);
/* true/false: 0 ok, -1 otherwise. */
int jl_bool(const jl_node *node, int *out);
int jl_get_bool(const jl_doc *doc, const jl_node *object, const char *key, int fallback);
/* Decoded key of an object member into out (as jl_string). */
int jl_key(const jl_doc *doc, const jl_node *node, char *out, size_t size);

typedef struct jw_buf {
  char *data;
  size_t len, cap;
  int failed;
} jw_buf;

void jw_raw(jw_buf *b, const char *text);
void jw_rawn(jw_buf *b, const char *text, size_t n);
void jw_fmt(jw_buf *b, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
/* Quoted, escaped JSON string; NULL writes "". */
void jw_str(jw_buf *b, const char *text);
/* ,"key": prefix helper: writes the comma when *first is 0, then clears it. */
void jw_key(jw_buf *b, int *first, const char *key);
void jw_free(jw_buf *b);
