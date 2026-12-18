/* Offline, packet-level GitHub DNS checks. No sockets, DNS or credentials.
 * gcc -std=gnu11 -pthread -Isrc scripts/test_github_dns.c src/json_lite.c -o test-dns
 */
#include <assert.h>
#include "../src/paths.h"
#undef BFPILOT_DATA_DIR
#define BFPILOT_DATA_DIR "."
#include "../src/github_dns.c"

/* The opt-in must be explicit, and concurrent saves must not share a file. */
static void check_setting(void) {
  char tmp[] = "/tmp/bfpilot-dns-config.XXXXXX";
  assert(mkdtemp(tmp) && !chdir(tmp));
  assert(!bfpilot_github_dns_enabled());
  int fd = open(GHDNS_PATH, O_WRONLY | O_CREAT | O_EXCL, 0600);
  assert(fd >= 0);
  char data[258];
  memset(data, ' ', sizeof(data));
  memcpy(data, "{\"enabled\":true}", 16);
  data[255] = '!';
  assert(write(fd, data, sizeof(data)) == sizeof(data) && !close(fd));
  assert(!bfpilot_github_dns_enabled()); /* oversized file, valid prefix */
  assert(!unlink(GHDNS_PATH));
  assert(!mkfifo(GHDNS_PATH, 0600));
  assert(!bfpilot_github_dns_enabled());
  assert(!unlink(GHDNS_PATH));
  assert(!bfpilot_github_dns_set(1) && bfpilot_github_dns_enabled());
  assert(!link(GHDNS_PATH, GHDNS_PATH ".tmp"));
  assert(!bfpilot_github_dns_set(0) && !bfpilot_github_dns_enabled());
  assert(!unlink(GHDNS_PATH));
  assert(!rename(GHDNS_PATH ".tmp", GHDNS_PATH));
  assert(bfpilot_github_dns_enabled()); /* stale temp link untouched */
  assert(!unlink(GHDNS_PATH));
  assert(!chdir("/") && !rmdir(tmp));
}

static const unsigned char query[] = {
  0x23, 0x45, 1, 0, 0, 1, 0, 0, 0, 0, 0, 0,
  3, 'a', 'p', 'i', 6, 'g', 'i', 't', 'h', 'u', 'b', 3, 'c', 'o', 'm', 0,
  0, 1, 0, 1
};
static const unsigned char record[] = {0xc0, 12, 0, 1, 0, 1, 0, 0, 0, 30, 0, 4, 1, 2, 3, 4};
static const unsigned char alias[] = {
  0xc0, 12, 0, 5, 0, 1, 0, 0, 0, 30, 0, 6, 3, 'L', 'b', '1', 0xc0, 16
};

int main(void) {
  assert(bfpilot_github_dns_host("api.github.com"));
  assert(bfpilot_github_dns_host("itsplk.github.io"));
  assert(!bfpilot_github_dns_host("api.github.com.example"));
  assert(!bfpilot_github_dns_host("127.0.0.1"));
  assert(!bfpilot_github_dns_host("localhost"));
  unsigned char reply[256];
  uint32_t ip = 0;
  const size_t start = sizeof(query), end = start + sizeof(record);
#define PARSE(n) parse_reply(reply, n, query, sizeof(query), &ip)
  memcpy(reply, query, start);
  reply[2] = 0x81;
  reply[3] = 0x80;
  reply[7] = 1;
  memcpy(reply + start, record, sizeof(record));
  assert(!PARSE(end) && ip == 0x01020304);
  for(size_t n = 0; n < end; ++n) assert(PARSE(n) != 0);
  /* An answer about github.com alone cannot answer api.github.com. */
  reply[start + 1] = 16;
  assert(PARSE(end) != 0);
  reply[start + 1] = start; /* pointer loop */
  assert(PARSE(end) != 0);
  reply[start + 1] = 12;
  reply[end - 4] = 127;
  assert(PARSE(end) == -EADDRNOTAVAIL);
  reply[end - 4] = 0;
  assert(PARSE(end) == -EADDRNOTAVAIL);
  reply[7] = 0;
  reply[3] = 0x83;
  assert(PARSE(start) == -ENOENT);
  reply[13] = 'z';
  assert(PARSE(start) == -EPROTO); /* negative reply about a different host */

  /* A compressed alias with a mixed-case name and an unrelated A record. */
  reply[13] = 'A';
  reply[3] = 0x80;
  reply[7] = 3;
  reply[start + 1] = 16;
  reply[end - 4] = 6;
  memcpy(reply + end, alias, sizeof(alias));
  size_t at = end + sizeof(alias);
  memcpy(reply + at, record, sizeof(record));
  reply[at + 1] = end + 12;
  assert(!PARSE(at + sizeof(record)) && ip == 0x01020304);
  reply[end + 11] = 4; /* CNAME length cuts off the pointer */
  assert(PARSE(at + sizeof(record)) != 0);
  check_setting();
  puts("GitHub DNS offline checks passed");
  return 0;
}
