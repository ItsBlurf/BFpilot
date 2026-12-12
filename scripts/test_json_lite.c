/* Host test for src/json_lite.c (run under ASan/UBSan). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "json_lite.h"

static int failures;
#define CHECK(c) do { if(!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); failures++; } } while(0)

static int parses(const char *t) {
  jl_doc d; int rc = jl_parse(&d, t, strlen(t), 1000); jl_free(&d); return rc == 0;
}

int main(void) {
  const char *t = "\xef\xbb\xbf{\"a\":[1,2,{\"b\":\"x\\u00e9\\n\\ud83d\\ude00\"}],\"n\":-12,"
                  "\"f\":1.5e3,\"t\":true,\"z\":null,\"k\\u0065y\":\"v\",\"a\":\"dup\"}";
  jl_doc d;
  CHECK(jl_parse(&d, t, strlen(t), 100) == 0);
  const jl_node *r = jl_root(&d);
  CHECK(r && r->type == JL_OBJECT && r->count == 7);
  char s[64];
  CHECK(jl_get_string(&d, r, "a", s, sizeof(s)) == 0 && !strcmp(s, "dup"));
  CHECK(jl_get_int64(&d, r, "n", 0) == -12);
  long long v; CHECK(jl_int64(&d, jl_get(&d, r, "f"), &v) == -1);
  CHECK(jl_get_bool(&d, r, "t", 0) == 1);
  CHECK(jl_get(&d, r, "z")->type == JL_NULL);
  CHECK(jl_get_string(&d, r, "key", s, sizeof(s)) == 0 && !strcmp(s, "v"));
  const jl_node *arr = jl_first(&d, r);
  CHECK(arr->type == JL_ARRAY && arr->count == 3);
  const jl_node *o = jl_next(&d, jl_next(&d, jl_first(&d, arr)));
  CHECK(jl_get_string(&d, o, "b", s, sizeof(s)) == 0 && !strcmp(s, "x\xc3\xa9\n\xf0\x9f\x98\x80"));
  char tiny[4];
  CHECK(jl_get_string(&d, o, "b", tiny, sizeof(tiny)) == 1 && strlen(tiny) < 4);
  jl_free(&d);
  /* Malformed and hostile inputs are rejected. */
  const char *bad[] = {"", "{", "[1,]", "{\"a\" 1}", "{\"a\":1,}", "\"abc", "\"\\x\"", "01",
                       "1.", "-", "tru", "[1] 2", "\"a\nb\"", "\"\\u12\"", "{\"a\":1}}", NULL};
  for(int i = 0; bad[i]; i++) { if(parses(bad[i])) { printf("accepted bad #%d\n", i); failures++; } }
  CHECK(parses("[]") && parses("{}") && parses(" 0 ") && parses("\"\\u0000\""));
  char deep[200]; memset(deep, '[', 40); memset(deep + 40, ']', 40); deep[80] = 0;
  CHECK(!parses(deep));
  jl_doc small; CHECK(jl_parse(&small, "[1,2,3,4]", 9, 3) == -1); jl_free(&small);
  /* NUL from \u0000 never truncates silently into the C string. */
  CHECK(jl_parse(&d, "\"a\\u0000b\"", 10, 10) == 0 && jl_string(&d, jl_root(&d), s, sizeof(s)) == 0
        && strlen(s) == 5); jl_free(&d);
  /* Writer escapes and round-trips. */
  jw_buf b = {0}; int first = 1;
  jw_raw(&b, "{"); jw_key(&b, &first, "q\"<"); jw_str(&b, "a\\b\x01\t</x>"); jw_key(&b, &first, "n");
  jw_fmt(&b, "%d", 42); jw_raw(&b, "}");
  CHECK(!b.failed && !strcmp(b.data, "{\"q\\\"\\u003c\":\"a\\\\b\\u0001\\t\\u003c/x>\",\"n\":42}"));
  CHECK(jl_parse(&d, b.data, b.len, 10) == 0 && jl_get_string(&d, jl_root(&d), "q\"<", s, sizeof(s)) == 0
        && !strcmp(s, "a\\b\x01\t</x>")); jl_free(&d); jw_free(&b);
  printf("%s (%d failures)\n", failures ? "json_lite FAIL" : "json_lite ok", failures);
  return failures != 0;
}
