/* Control: without the test CA, the embedded public list must reject the fixture. */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "https_fetch.h"
int main(void) {
  bfpilot_https_info_t info; char *body = NULL; size_t n;
  int rc = bfpilot_https_get("https://api.github.com/repos/fixture/payloads/releases", BFPILOT_HTTPS_GITHUB, 1 << 20, NULL, &body, &n, &info);
  int ok = rc == -EIO && strstr(info.error, "Secure connection failed") && !body;
  printf("%s rc=%d %s\n", ok ? "public-ca control ok" : "public-ca control FAIL", rc, info.error);
  return !ok;
}
