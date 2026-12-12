/*
 * BFpilot - version ordering for payload and package versions. See version_compare.h.
 */
#include "version_compare.h"

#include <ctype.h>
#include <string.h>
#include <strings.h>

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

