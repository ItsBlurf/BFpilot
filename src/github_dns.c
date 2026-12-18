/*
 * BFpilot - optional GitHub-only DNS lookup. Written for BFpilot (MIT).
 * A plain RFC 1035 A query over UDP; see github_dns.h for the policy.
 */
#include "github_dns.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "json_lite.h"
#include "paths.h"
#include "random_bytes.h"

#define GHDNS_PATH BFPILOT_DATA_DIR "/github-dns.json"
#define GHDNS_TIMEOUT_MS 2500

/* GitHub's API and download hosts, and the GitHub Pages host of the
 * built-in payload catalog. Nothing else is ever looked up here. */
static const char *const allowed_hosts[] = {
  "api.github.com", "github.com", "codeload.github.com", "objects.githubusercontent.com",
  "release-assets.githubusercontent.com", "raw.githubusercontent.com",
  "avatars.githubusercontent.com", "itsplk.github.io", NULL,
};

static const char *const servers[] = {"1.1.1.1", "8.8.8.8", NULL};

static pthread_mutex_t last_lock = PTHREAD_MUTEX_INITIALIZER;
static char last[160];

int bfpilot_github_dns_host(const char *host) {
  for(int i = 0; host && allowed_hosts[i]; i++)
    if(!strcmp(host, allowed_hosts[i])) return 1;
  return 0;
}

int bfpilot_github_dns_enabled(void) {
  char text[256];
  /* Do not accept a valid-looking prefix of a broken opt-in file. */
  int fd = open(GHDNS_PATH, O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
  if(fd < 0) return 0;
  struct stat st;
  if(fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_size <= 0 || (uint64_t)st.st_size >= sizeof(text)) {
    close(fd);
    return 0;
  }
  ssize_t n = read(fd, text, sizeof(text));
  if(close(fd) || n != st.st_size) return 0;
  int on = 0;
  jl_doc d;
  if(!jl_parse(&d, text, (size_t)n, 8)) on = jl_get_bool(&d, jl_root(&d), "enabled", 0);
  jl_free(&d);
  return on;
}

int bfpilot_github_dns_set(int enabled) {
  char text[32];
  int len = snprintf(text, sizeof(text), "{\"enabled\":%s}\n", enabled ? "true" : "false");
  char tmp[] = GHDNS_PATH ".tmp-XXXXXX";
  int fd = mkstemp(tmp);
  if(fd < 0) return -errno;
  int rc = write(fd, text, (size_t)len) == len && !fsync(fd) ? 0 : -EIO;
  if(close(fd) && !rc) rc = -EIO;
  if(!rc && rename(tmp, GHDNS_PATH)) rc = -errno;
  if(rc) unlink(tmp);
  return rc;
}

void bfpilot_github_dns_last(char *text, size_t size) {
  pthread_mutex_lock(&last_lock);
  snprintf(text, size, "%s", last);
  pthread_mutex_unlock(&last_lock);
}

static void note(const char *host, const char *result, const char *server) {
  pthread_mutex_lock(&last_lock);
  snprintf(last, sizeof(last), "%s: %s (%s)", host, result, server);
  pthread_mutex_unlock(&last_lock);
}

/* Encode host as DNS labels. Returns the length or 0. */
static size_t encode_name(const char *host, unsigned char *out, size_t cap) {
  size_t n = 0;
  const char *p = host;
  while(*p) {
    size_t len = strcspn(p, ".");
    if(!len || len > 63 || n + len + 2 > cap) return 0;
    out[n++] = (unsigned char)len;
    memcpy(out + n, p, len);
    n += len;
    p += len;
    if(*p == '.') p++;
  }
  if(n + 1 > cap) return 0;
  out[n++] = 0;
  return n;
}

/* Expand one wire name, preserving label boundaries and folding ASCII case.
 * Compression points back to a previous suffix, never into this name. */
static size_t read_name(const unsigned char *m, size_t len, size_t *at, unsigned char out[255]) {
  size_t p = *at, end = 0, limit = p, used = 0;
  unsigned jumps = 0;
  while(p < len) {
    unsigned n = m[p++];
    if((n & 0xc0) == 0xc0) {
      if(p >= len || ++jumps > 16) return 0;
      size_t target = ((n & 63) << 8) | m[p++];
      if(target < 12 || target >= limit) return 0;
      if(!end) end = p;
      p = limit = target;
      continue;
    }
    if(n > 63 || p + n > len || used + 1 + n > 255) return 0;
    out[used++] = (unsigned char)n;
    if(!n) {
      *at = end ? end : p;
      return used;
    }
    while(n--) {
      unsigned char c = m[p++];
      out[used++] = c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c;
    }
  }
  return 0;
}

/* GitHub never answers with these; treat them as a blocked or broken reply. */
static int usable_address(uint32_t a) {
#ifdef BFPILOT_HOST_BUILD
  if(getenv("BFPILOT_TEST_DNS_SERVER")) return a != 0;
#endif
  uint8_t b0 = (uint8_t)(a >> 24), b1 = (uint8_t)(a >> 16);
  if(b0 == 0 || b0 == 127 || b0 == 10 || b0 >= 224) return 0;
  if(b0 == 169 && b1 == 254) return 0;
  if(b0 == 172 && b1 >= 16 && b1 < 32) return 0;
  if(b0 == 192 && b1 == 168) return 0;
  if(b0 == 100 && b1 >= 64 && b1 < 128) return 0;
  return 1;
}

/* Parse a reply to our query. Returns 0 with the address (host order). */
static int parse_reply(const unsigned char *m, size_t len, const unsigned char *query, size_t qlen,
                       uint32_t *addr) {
  if(len < qlen || qlen < 17 || memcmp(m, query, 2)) return -EPROTO;
  if(!(m[2] & 0x80) || (m[2] & 0x7a) || m[4] || m[5] != 1) return -EPROTO;

  /* Check the question even for negative replies. The query is lowercase. */
  size_t at = 12;
  unsigned char wanted[255], owner[255];
  size_t size = read_name(m, len, &at, wanted);
  if(size != qlen - 16 || at + 4 > len || memcmp(wanted, query + 12, size) ||
     memcmp(m + at, query + qlen - 4, 4)) return -EPROTO;
  int rcode = m[3] & 0x0F;
  if(rcode == 3) return -ENOENT;
  if(rcode) return -EIO;

  /* Never pin an unrelated address. A CNAME may refer to an earlier record,
   * so scan the bounded answer section again only when following an alias. */
  size_t first = at + 4;
  unsigned an = ((unsigned)m[6] << 8) | m[7];
  for(unsigned hop = 0; hop <= 8; hop++) {
    at = first;
    unsigned i;
    for(i = 0; i < an && i < 32; i++) {
      size_t n = read_name(m, len, &at, owner);
      if(!n || at + 10 > len) return -EPROTO;
      unsigned type = ((unsigned)m[at] << 8) | m[at + 1];
      unsigned klass = ((unsigned)m[at + 2] << 8) | m[at + 3];
      unsigned rdlen = ((unsigned)m[at + 8] << 8) | m[at + 9];
      at += 10;
      if(at + rdlen > len) return -EPROTO;
      if(klass == 1 && n == size && !memcmp(owner, wanted, n)) {
        if(type == 5) {
          size_t next = at + rdlen;
          size = read_name(m, len, &at, wanted);
          if(!size || at != next) return -EPROTO;
          break;
        }
        if(type == 1 && rdlen == 4) {
          uint32_t a;
          memcpy(&a, m + at, sizeof(a));
          if(!usable_address(ntohl(a))) return -EADDRNOTAVAIL;
          *addr = ntohl(a);
          return 0;
        }
      }
      at += rdlen;
    }
    if(i == an || i == 32) return -ENOENT;
  }
  return -EPROTO;
}

static int ask(const char *server, int port, const char *host, uint32_t *addr) {
  unsigned char q[300], r[1500];
  memset(q, 0, 12);
  if(bfpilot_random_bytes(q, 2)) return -EIO;
  q[2] = 0x01; /* recursion desired */
  q[5] = 1;    /* one question */
  size_t n = encode_name(host, q + 12, sizeof(q) - 16);
  if(!n) return -EINVAL;
  n += 12;
  q[n++] = 0; q[n++] = 1; /* A */
  q[n++] = 0; q[n++] = 1; /* IN */
  struct sockaddr_in to = {0};
  to.sin_family = AF_INET;
  to.sin_port = htons((uint16_t)port);
  if(inet_pton(AF_INET, server, &to.sin_addr) != 1) return -EINVAL;
  int s = socket(AF_INET, SOCK_DGRAM, 0);
  if(s < 0) return -errno;
  int rc = -ETIMEDOUT;
  if(sendto(s, q, n, 0, (struct sockaddr *)&to, sizeof(to)) != (ssize_t)n) {
    rc = -errno;
    goto done;
  }
  struct timespec start;
  clock_gettime(CLOCK_MONOTONIC, &start);
  for(;;) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    long spent = (now.tv_sec - start.tv_sec) * 1000 + (now.tv_nsec - start.tv_nsec) / 1000000;
    if(spent >= GHDNS_TIMEOUT_MS) break;
    struct pollfd pf = {s, POLLIN, 0};
    int pr = poll(&pf, 1, (int)(GHDNS_TIMEOUT_MS - spent));
    if(pr < 0 && errno == EINTR) continue;
    if(pr <= 0) break;
    struct sockaddr_in from;
    socklen_t fl = sizeof(from);
    ssize_t got = recvfrom(s, r, sizeof(r), 0, (struct sockaddr *)&from, &fl);
    if(got < 0) {
      rc = -errno;
      break;
    }
    /* Ignore anything that is not from the server we asked. */
    if(fl < sizeof(from) || from.sin_addr.s_addr != to.sin_addr.s_addr || from.sin_port != to.sin_port) continue;
    int pr2 = parse_reply(r, (size_t)got, q, n, addr);
    if(pr2 == -EPROTO) continue; /* not an answer to this query */
    rc = pr2;
    break;
  }
done:
  close(s);
  return rc;
}

int bfpilot_github_dns_lookup(const char *host, char *ip, size_t size) {
  if(!bfpilot_github_dns_host(host)) return -EPERM;
  const char *list[3] = {servers[0], servers[1], NULL};
  int port = 53;
  char test_server[64] = "";
#ifdef BFPILOT_HOST_BUILD
  /* Host tests only: "address:port" of a local fake DNS server. */
  const char *t = getenv("BFPILOT_TEST_DNS_SERVER");
  if(t) {
    snprintf(test_server, sizeof(test_server), "%s", t);
    char *colon = strchr(test_server, ':');
    if(colon) {
      *colon = 0;
      port = atoi(colon + 1);
    }
    list[0] = test_server;
    list[1] = NULL;
  }
#endif
  (void)test_server;
  int rc = -EIO;
  for(int i = 0; list[i]; i++) {
    uint32_t a = 0;
    rc = ask(list[i], port, host, &a);
    if(!rc) {
      struct in_addr in = {htonl(a)};
      if(!inet_ntop(AF_INET, &in, ip, (socklen_t)size)) return -EINVAL;
      note(host, ip, list[i]);
      return 0;
    }
    if(rc == -ENOENT) break; /* the name does not exist; do not ask again */
  }
  note(host, rc == -ENOENT ? "no such name" : rc == -ETIMEDOUT ? "no answer" : "failed", list[0]);
  return rc;
}
