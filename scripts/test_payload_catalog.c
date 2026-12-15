/* Host test for src/payload_catalog.c. */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "payload_catalog.h"

static int failures;
#define CHECK(c) do { if(!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); failures++; } } while(0)
#define LT(a, b) CHECK(bfpilot_version_compare(a, b) < 0 && bfpilot_version_compare(b, a) > 0)
#define EQ(a, b) CHECK(bfpilot_version_compare(a, b) == 0)

/* icons_url as written in the catalog -> as resolved against base ("" = dropped). */
static void icons(const char *ref, const char *base, const char *want) {
  char doc[1024];
  snprintf(doc, sizeof(doc), "{\"icons_url\":\"%s\",\"payloads\":[]}", ref);
  bfpilot_catalog_t c; char err[128];
  if(bfpilot_catalog_parse(doc, strlen(doc), &c, err, sizeof(err))) { CHECK(!"parse"); return; }
  bfpilot_catalog_set_base(&c, base);
  if(strcmp(c.icons_url, want)) { printf("FAIL icons %s -> '%s' (want '%s')\n", ref, c.icons_url, want); failures++; }
  bfpilot_catalog_free(&c);
}

int main(void) {
  const char *plk = "https://itsplk.github.io/ps5-payloads-mirror/payloads_v2.json";
  icons("icons.json", plk, "https://itsplk.github.io/ps5-payloads-mirror/icons.json"); /* PLK's real form */
  icons("sub/i.json", plk, "https://itsplk.github.io/ps5-payloads-mirror/sub/i.json");
  icons("/i.json", plk, "https://itsplk.github.io/i.json");
  icons("icons.json", "https://h.example/list.json?x=1", "https://h.example/icons.json");
  icons("https://cdn.example/i.json", plk, "https://cdn.example/i.json");
  icons("//evil.example/i.json", plk, "");
  icons("javascript:alert(1)", plk, "");
  icons("http://x/i.json", plk, "");
  icons("a b.json", plk, "");
  icons("a\\\\b.json", plk, "");
  LT("1.2", "1.10"); LT("v1.2.0", "1.2.1"); LT("1.2-beta", "1.2"); LT("1.2", "1.2.1");
  LT("1.2a", "1.2b"); LT("0.9", "1.0"); LT("1.0-alpha", "1.0-beta"); LT("2.0-rc1", "2.0");
  LT("1.0.0-beta6", "1.0.0"); LT("1.0-beta", "1.0.0"); LT("", "1"); LT("1.9", "1.10-alpha");
  EQ("v1.2.0", "1.2.0"); EQ("1.02", "1.2"); EQ("V2", "v2"); EQ("1.0 BETA", "1.0-beta");
  LT("99999999999999999999", "100000000000000000000");

  const char *sha = "d2a84f4b8b650937ec8f73cd8be2c74add5a911ba64df27458ed8229da804a26";
  char doc[4096];
  snprintf(doc, sizeof(doc),
    "{\"name\":\"T\",\"icons_url\":\"http://x/icons.json\",\"payloads\":["
    "{\"id\":\"ok\",\"name\":\"Ok\",\"filename\":\"ok.elf\",\"url\":\"https://h/ok.elf\",\"checksum\":\"%s\",\"version\":\"1\"},"
    "{\"name\":\"No Id Here!\",\"filename\":\"n.bin\",\"url\":\"https://h/n.bin\"},"
    "{\"id\":\"badsum\",\"name\":\"B\",\"filename\":\"b.elf\",\"url\":\"https://h/b.elf\",\"checksum\":\"abc\"},"
    "{\"id\":\"http\",\"name\":\"H\",\"filename\":\"h.elf\",\"url\":\"http://h/h.elf\"},"
    "{\"id\":\"path\",\"name\":\"P\",\"filename\":\"../p.elf\",\"url\":\"https://h/p.elf\"},"
    "{\"id\":\"ext\",\"name\":\"E\",\"filename\":\"e.sh\",\"url\":\"https://h/e.sh\"},"
    "{\"id\":\"BAD ID\",\"name\":\"I\",\"filename\":\"i.elf\",\"url\":\"https://h/i.elf\"},"
    "{\"id\":\"ok\",\"name\":\"Dup\",\"filename\":\"d.elf\",\"url\":\"https://h/d.elf\"},"
    "{\"id\":\"nullsum\",\"name\":\"N\",\"filename\":\"z.js\",\"url\":\"https://h/z.js\",\"checksum\":null}"
    "]}", sha);
  bfpilot_catalog_t c; char err[128];
  CHECK(bfpilot_catalog_parse(doc, strlen(doc), &c, err, sizeof(err)) == 0);
  CHECK(c.count == 3 && c.rejected == 6);
  CHECK(!strcmp(c.name, "T") && c.icons_url[0] == 0);
  CHECK(!strcmp(c.items[0].id, "ok") && !strcmp(c.items[0].checksum, sha) && !strcmp(c.items[0].category, "Uncategorized"));
  CHECK(!strcmp(c.items[1].id, "no-id-here"));
  CHECK(!strcmp(c.items[2].id, "nullsum") && !c.items[2].checksum[0]);
  bfpilot_catalog_free(&c);
  const char *arr = "[{\"name\":\"A\",\"filename\":\"a.elf\",\"url\":\"https://h/a.elf\"}]";
  CHECK(bfpilot_catalog_parse(arr, strlen(arr), &c, err, sizeof(err)) == 0 && c.count == 1); bfpilot_catalog_free(&c);
  CHECK(bfpilot_catalog_parse("{\"x\":1}", 7, &c, err, sizeof(err)) < 0 && strstr(err, "no payload list"));
  CHECK(bfpilot_catalog_parse("{\"payloads\":[", 13, &c, err, sizeof(err)) < 0 && strstr(err, "not valid JSON"));

  const char *icons = "{\"icons\":{\"a\":\"data:image/png;base64,iVBORw0KGgo=\",\"svg\":\"data:image/svg+xml;base64,PHN2Zz4=\","
                      "\"js\":\"javascript:alert(1)\",\"bad\":\"data:image/png;base64,a\\\"b\",\"n\":5}}";
  char *clean = NULL; size_t cn = 0;
  int kept = bfpilot_catalog_icons_clean(icons, strlen(icons), &clean, &cn);
  CHECK(kept == 1 && clean && strstr(clean, "\"a\"") && !strstr(clean, "svg"));
  unsigned char *pic = NULL; size_t pn = 0;
  CHECK(bfpilot_icons_find(clean, cn, "a", &pic, &pn) == 0 && pn == 8 && !strcmp(bfpilot_image_type(pic, pn), "image/png"));
  free(pic);
  CHECK(bfpilot_icons_find(clean, cn, "svg", &pic, &pn) == -ENOENT && !pic);
  CHECK(bfpilot_icons_find(clean, cn, "", &pic, &pn) == -ENOENT);
  free(clean);
  /* Strict base64 and real picture bytes only. */
  const char *odd = "{\"icons\":{\"short\":\"data:image/png;base64,iVBORw0KGg\",\"text\":\"data:image/png;base64,aGVsbG8gd29ybGQh\","
                    "\"mid\":\"data:image/png;base64,iV=ORw0KGgo=\",\"jpg\":\"data:image/jpeg;base64,/9j/4AAQ\"}}";
  CHECK(bfpilot_icons_find(odd, strlen(odd), "short", &pic, &pn) == -EINVAL);
  CHECK(bfpilot_icons_find(odd, strlen(odd), "text", &pic, &pn) == -EINVAL);
  CHECK(bfpilot_icons_find(odd, strlen(odd), "mid", &pic, &pn) == -EINVAL);
  CHECK(bfpilot_icons_find(odd, strlen(odd), "jpg", &pic, &pn) == 0 && pn == 6 && !strcmp(bfpilot_image_type(pic, pn), "image/jpeg"));
  free(pic);
  CHECK(!bfpilot_image_type((const unsigned char *)"<svg>", 5) && !bfpilot_image_type((const unsigned char *)"\x89PN", 4));
  CHECK(!strcmp(bfpilot_image_type((const unsigned char *)"RIFF\0\0\0\0WEBPVP8 ", 16), "image/webp"));
  CHECK(!strcmp(bfpilot_image_type((const unsigned char *)"GIF89a..", 8), "image/gif"));
  /* GitHub project links */
  char repo[128];
  CHECK(!bfpilot_github_repo_of("https://github.com/phantomptr/ps5upload/releases", repo, sizeof(repo)) && !strcmp(repo, "phantomptr/ps5upload"));
  CHECK(!bfpilot_github_repo_of("https://github.com/a-b/c.d_e.git", repo, sizeof(repo)) && !strcmp(repo, "a-b/c.d_e"));
  CHECK(!bfpilot_github_repo_of("https://GitHub.com/o/r?tab=x", repo, sizeof(repo)) && !strcmp(repo, "o/r"));
  CHECK(bfpilot_github_repo_of("https://github.com/o", repo, sizeof(repo)) && bfpilot_github_repo_of("https://github.com/../x", repo, sizeof(repo)));
  CHECK(bfpilot_github_repo_of("https://evil.example/o/r", repo, sizeof(repo)) && bfpilot_github_repo_of("http://github.com/o/r", repo, sizeof(repo)));
  CHECK(bfpilot_github_repo_of("https://github.com/o/r%2e", repo, sizeof(repo)) && bfpilot_github_repo_of("https://github.com/o//r", repo, sizeof(repo)));
  const char *withsrc = "[{\"name\":\"A\",\"filename\":\"a.elf\",\"url\":\"https://h/a.elf\",\"source\":\"https://github.com/Own/Proj/releases\"},"
                        "{\"name\":\"B\",\"filename\":\"b.elf\",\"url\":\"https://h/b.elf\",\"source\":\"https://h/x\",\"source_direct\":\"https://github.com/q/w/releases/download/v1/b.elf\"},"
                        "{\"name\":\"C\",\"filename\":\"c.elf\",\"url\":\"https://h/c.elf\",\"source\":5}]";
  CHECK(bfpilot_catalog_parse(withsrc, strlen(withsrc), &c, err, sizeof(err)) == 0 && c.count == 3 &&
        !strcmp(c.items[0].repo, "Own/Proj") && !strcmp(c.items[1].repo, "q/w") && !c.items[2].repo[0]);
  bfpilot_catalog_free(&c);
  printf("%s (%d failures)\n", failures ? "payload_catalog FAIL" : "payload_catalog ok", failures);
  return failures != 0;
}
