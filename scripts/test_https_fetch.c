/* Host test for src/https_fetch.c against scripts/host/tls_fixture.py.
 * Env: BFPILOT_TEST_CA, BFPILOT_TEST_CONNECT_TO (good port), TEST_BAD_CONNECT_TO. */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "https_fetch.h"
#include "json_lite.h"

static int failures;
#define CHECK(c) do { if(!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); failures++; } } while(0)

static void mode(const char *q) {
  char url[256], *body = NULL; size_t n;
  snprintf(url, sizeof(url), "https://fixture.test/_mode?%s", q);
  if(bfpilot_https_get(url, BFPILOT_HTTPS_ANY, 4096, NULL, &body, &n, NULL)) { printf("mode %s failed\n", q); failures++; }
  free(body);
}

static int dl(const char *url, int policy, uint64_t max, char sha[65], bfpilot_https_info_t *info,
              atomic_int *cancel, bfpilot_https_progress_fn fn) {
  char path[] = "/tmp/bf-https-XXXXXX";
  int fd = mkstemp(path);
  int rc = bfpilot_https_download_fd(url, policy, fd, max, NULL, cancel, fn, (void *)cancel, sha, info);
  close(fd); unlink(path);
  return rc;
}

static void cancel_after(void *ctx, uint64_t done, uint64_t total) {
  (void)total; if(done > 64 * 1024) *(atomic_int *)ctx = 1;
}

int main(int argc, char **argv) {
  const char *hello_sha = argc > 1 ? argv[1] : "";
  /* URL policy */
  CHECK(bfpilot_https_url_allowed("https://api.github.com/repos/a/b", BFPILOT_HTTPS_GITHUB));
  CHECK(!bfpilot_https_url_allowed("http://api.github.com/repos/a/b", BFPILOT_HTTPS_GITHUB));
  CHECK(!bfpilot_https_url_allowed("https://evil.example/x", BFPILOT_HTTPS_GITHUB));
  CHECK(bfpilot_https_url_allowed("https://evil.example/x", BFPILOT_HTTPS_ANY));
  CHECK(!bfpilot_https_url_allowed("https://user@github.com/x", BFPILOT_HTTPS_ANY));
  CHECK(!bfpilot_https_url_allowed("https://github.com/a b", BFPILOT_HTTPS_ANY));
  CHECK(!bfpilot_https_url_allowed("https://api.github.com.evil.example/x", BFPILOT_HTTPS_GITHUB));
  CHECK(!bfpilot_https_url_allowed("ftp://github.com/x", BFPILOT_HTTPS_ANY));

  mode("x=0");
  bfpilot_https_info_t info; char *body = NULL; size_t n = 0; char sha[65];
  int rc = bfpilot_https_get("https://api.github.com/repos/fixture/payloads/releases?per_page=20",
                             BFPILOT_HTTPS_GITHUB, 1 << 20, NULL, &body, &n, &info);
  CHECK(rc == 0 && info.status == 200 && info.ratelimit_remaining == 59 && n > 100);
  jl_doc d; CHECK(body && jl_parse(&d, body, n, 10000) == 0 && jl_root(&d)->count == 2); jl_free(&d); free(body);
  rc = bfpilot_https_get("https://api.github.com/repos/fixture/none/releases", BFPILOT_HTTPS_GITHUB, 1 << 20, NULL, &body, &n, &info);
  CHECK(rc == -ENOENT && body == NULL);
  rc = bfpilot_https_get("https://api.github.com/repos/fixture/payloads/releases", BFPILOT_HTTPS_GITHUB, 64, NULL, &body, &n, &info);
  CHECK(rc == -EFBIG);
  mode("ratelimit=1");
  rc = bfpilot_https_get("https://api.github.com/repos/fixture/payloads/releases", BFPILOT_HTTPS_GITHUB, 1 << 20, NULL, &body, &n, &info);
  CHECK(rc == -EACCES && info.ratelimit_remaining == 0 && info.ratelimit_reset > 0 && strstr(info.error, "rate limit"));
  mode("x=0");

  rc = dl("https://github.com/fixture/payloads/releases/download/v1.1.0/hello.elf", BFPILOT_HTTPS_GITHUB, 1 << 20, sha, &info, NULL, NULL);
  CHECK(rc == 0 && !strcmp(sha, hello_sha));
  rc = dl("https://api.github.com/repos/fixture/payloads/releases/assets/1000", BFPILOT_HTTPS_GITHUB, 1 << 20, sha, &info, NULL, NULL);
  CHECK(rc == 0 && !strcmp(sha, hello_sha));
  /* A redirect can have a body. The final response alone counts. */
  const char *asset = "https://github.com/a/b/releases/download/v1/hello.elf";
  mode("empty=1");
  rc = dl(asset, BFPILOT_HTTPS_GITHUB, 1 << 20, sha, &info, NULL, NULL);
  CHECK(!rc && !info.bytes && info.status == 200);
  rc = bfpilot_https_get(asset, BFPILOT_HTTPS_GITHUB, 1 << 20, NULL, &body, &n, &info);
  CHECK(!rc && !n && !info.bytes && body && !body[0]);
  free(body);
  mode("partial=1");
  rc = dl(asset, BFPILOT_HTTPS_GITHUB, 1 << 20, sha, &info, NULL, NULL);
  CHECK(rc == -EIO && info.status == 206);
  mode("longredirect=1");
  rc = dl(asset, BFPILOT_HTTPS_GITHUB, 1 << 20, sha, &info, NULL, NULL);
  CHECK(rc == -ENAMETOOLONG && info.status == 302);
  mode("corrupt=1");
  rc = dl("https://github.com/fixture/payloads/releases/download/v1.1.0/hello.elf", BFPILOT_HTTPS_GITHUB, 1 << 20, sha, &info, NULL, NULL);
  CHECK(rc == 0 && strcmp(sha, hello_sha));
  mode("evilredirect=1");
  rc = dl("https://github.com/fixture/payloads/releases/download/v1.1.0/hello.elf", BFPILOT_HTTPS_GITHUB, 1 << 20, sha, &info, NULL, NULL);
  CHECK(rc == -EPERM && strstr(info.error, "does not trust"));
  rc = dl("https://github.com/fixture/payloads/releases/download/v1.1.0/hello.elf", BFPILOT_HTTPS_ANY, 1 << 20, sha, &info, NULL, NULL);
  CHECK(rc == 0 && !strcmp(sha, hello_sha));
  mode("httpredirect=1");
  rc = dl("https://github.com/a/b/releases/download/v1/hello.elf", BFPILOT_HTTPS_ANY, 1 << 20, sha, &info, NULL, NULL);
  CHECK(rc == -EPERM);
  mode("loop=1");
  rc = dl("https://github.com/a/b/releases/download/v1/hello.elf", BFPILOT_HTTPS_GITHUB, 1 << 20, sha, &info, NULL, NULL);
  CHECK(rc == -EIO && strstr(info.error, "redirects"));
  mode("truncate=1");
  rc = dl("https://github.com/a/b/releases/download/v1/hello.elf", BFPILOT_HTTPS_GITHUB, 1 << 20, sha, &info, NULL, NULL);
  CHECK(rc == -EIO);
  mode("slow=1");
  atomic_int cancel = 0;
  rc = dl("https://github.com/a/b/releases/download/v1/big.elf", BFPILOT_HTTPS_GITHUB, 8 << 20, sha, &info, &cancel, cancel_after);
  CHECK(rc == -ECANCELED && cancel == 1);
  mode("x=0");
  rc = dl("https://github.com/a/b/releases/download/v1/big.elf", BFPILOT_HTTPS_GITHUB, 1 << 20, sha, &info, NULL, NULL);
  CHECK(rc == -EFBIG);

  /* Certificate checks: a self-signed server and an untrusted CA are refused. */
  const char *good = getenv("BFPILOT_TEST_CONNECT_TO");
  char good_copy[256]; snprintf(good_copy, sizeof(good_copy), "%s", good ? good : "");
  setenv("BFPILOT_TEST_CONNECT_TO", getenv("TEST_BAD_CONNECT_TO"), 1);
  rc = bfpilot_https_get("https://api.github.com/repos/fixture/payloads/releases", BFPILOT_HTTPS_GITHUB, 1 << 20, NULL, &body, &n, &info);
  CHECK(rc == -EIO && strstr(info.error, "Secure connection failed"));
  setenv("BFPILOT_TEST_CONNECT_TO", good_copy, 1);
  printf("%s (%d failures)\n", failures ? "https_fetch FAIL" : "https_fetch ok", failures);
  return failures != 0;
}
