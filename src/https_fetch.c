/*
 * BFpilot - verified HTTPS fetches. See https_fetch.h.
 */
#include "https_fetch.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include <netdb.h>
#include <sys/socket.h>
#include <pthread.h>

#include <curl/curl.h>
#include <mbedtls/sha256.h>

#include "github_dns.h"
#include "packed_blob.h"
#include "version.h"

#define HTTPS_MAX_REDIRECTS 5
#define HTTPS_URL_MAX 2048

/* The Mozilla CA list, embedded at build time (third_party/cacert). */
BFPILOT_EMBED(bfpilot_cacert, "build/internal/cacert.lzma");

static const char *const github_hosts[] = {
  "api.github.com", "github.com", "codeload.github.com", "objects.githubusercontent.com",
  "release-assets.githubusercontent.com", "raw.githubusercontent.com",
  "avatars.githubusercontent.com", NULL,
};

static int url_host(const char *url, char *host, size_t size);

/* Does the console's own DNS know this host? */
static int system_resolves(const char *host) {
#ifdef BFPILOT_HOST_BUILD
  if(getenv("BFPILOT_TEST_SYSTEM_DNS_FAIL")) return 0;
#endif
  struct addrinfo hints, *res = NULL;
  memset(&hints, 0, sizeof(hints));
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  int rc = getaddrinfo(host, "443", &hints, &res);
  if(res) freeaddrinfo(res);
  return rc == 0;
}

/* With GitHub-only DNS on, pin a GitHub host the console cannot look up. */
static int github_dns_pin(const char *url, struct curl_slist **resolve, bfpilot_https_info_t *info) {
  char host[256];
  if(url_host(url, host, sizeof(host)) || !bfpilot_github_dns_host(host) || !bfpilot_github_dns_enabled() ||
     system_resolves(host))
    return 0;
  char ip[64], entry[340];
  int rc = bfpilot_github_dns_lookup(host, ip, sizeof(ip));
  if(rc) {
    snprintf(info->error, sizeof(info->error), "GitHub-only DNS could not look up %.64s (%s)", host,
             rc == -ETIMEDOUT ? "no answer from 1.1.1.1 or 8.8.8.8" : rc == -ENOENT ? "no such name" : "failed");
    return -EIO;
  }
  snprintf(entry, sizeof(entry), "%s:443:%s", host, ip);
  *resolve = curl_slist_append(NULL, entry);
  return *resolve ? 0 : -ENOMEM;
}

static int url_host(const char *url, char *host, size_t size) {
  if(strncasecmp(url, "https://", 8)) return -1;
  const char *p = url + 8;
  size_t n = strcspn(p, "/?#");
  const char *at = memchr(p, '@', n);
  if(at) return -1; /* no credentials in URLs */
  size_t hn = strcspn(p, ":/?#");
  if(!hn || hn >= size) return -1;
  for(size_t i = 0; i < hn; i++) {
    unsigned char c = (unsigned char)p[i];
    if(!(isalnum(c) || c == '-' || c == '.')) return -1;
    host[i] = (char)tolower(c);
  }
  host[hn] = 0;
  return 0;
}

int bfpilot_https_url_allowed(const char *url, int policy) {
  char host[256];
  if(!url || strlen(url) >= HTTPS_URL_MAX || url_host(url, host, sizeof(host))) return 0;
  for(const char *c = url; *c; c++)
    if((unsigned char)*c <= 0x20 || *c == 0x7f) return 0;
  if(policy == BFPILOT_HTTPS_ANY) return 1;
  for(int i = 0; github_hosts[i]; i++)
    if(!strcmp(host, github_hosts[i])) return 1;
  return 0;
}

typedef struct {
  /* memory sink */
  char *data;
  size_t len, cap;
  /* file sink */
  int fd;
  mbedtls_sha256_context sha;
  int hashing;
  uint64_t max_bytes, received, total;
  int too_big, write_failed;
  atomic_int *cancel;
  bfpilot_https_progress_fn progress;
  void *context;
  bfpilot_https_info_t *info;
} sink_t;

static size_t on_header(char *buffer, size_t size, size_t count, void *userdata) {
  sink_t *s = userdata;
  size_t n = size * count;
  char line[256];
  size_t m = n < sizeof(line) - 1 ? n : sizeof(line) - 1;
  memcpy(line, buffer, m);
  line[m] = 0;
  if(!strncasecmp(line, "HTTP/", 5)) {
    /* a new response (after a redirect) starts with fresh headers */
    s->info->ratelimit_remaining = -1;
    s->info->ratelimit_reset = 0;
    s->total = 0;
  } else if(!strncasecmp(line, "x-ratelimit-remaining:", 22)) {
    s->info->ratelimit_remaining = strtol(line + 22, NULL, 10);
  } else if(!strncasecmp(line, "x-ratelimit-reset:", 18)) {
    s->info->ratelimit_reset = strtoll(line + 18, NULL, 10);
  } else if(!strncasecmp(line, "content-length:", 15)) {
    s->total = strtoull(line + 15, NULL, 10);
  }
  return n;
}

static size_t on_body(char *ptr, size_t size, size_t count, void *userdata) {
  sink_t *s = userdata;
  size_t n = size * count;
  if(s->cancel && *s->cancel) return 0;
  if(s->received + n > s->max_bytes) { s->too_big = 1; return 0; }
  if(s->fd >= 0) {
    size_t done = 0;
    while(done < n) {
      ssize_t w = write(s->fd, ptr + done, n - done);
      if(w < 0 && errno == EINTR) continue;
      if(w <= 0) { s->write_failed = errno ? errno : EIO; return 0; }
      done += (size_t)w;
    }
    if(s->hashing) mbedtls_sha256_update(&s->sha, (const unsigned char *)ptr, n);
  } else {
    if(s->len + n + 1 > s->cap) {
      size_t cap = s->cap ? s->cap : 16384;
      while(cap < s->len + n + 1) cap *= 2;
      char *d = realloc(s->data, cap);
      if(!d) { s->write_failed = ENOMEM; return 0; }
      s->data = d;
      s->cap = cap;
    }
    memcpy(s->data + s->len, ptr, n);
    s->len += n;
    s->data[s->len] = 0;
  }
  s->received += n;
  s->info->bytes = s->received;
  if(s->progress) s->progress(s->context, s->received, s->total);
  return n;
}

static int on_xfer(void *userdata, curl_off_t dltotal, curl_off_t dlnow,
                   curl_off_t ultotal, curl_off_t ulnow) {
  (void)dltotal; (void)dlnow; (void)ultotal; (void)ulnow;
  sink_t *s = userdata;
  return s->cancel && *s->cancel ? 1 : 0;
}

/* Unpacks the certificate list for one request; the caller frees blob->data. */
static int ca_blob(struct curl_blob *blob) {
  blob->flags = CURL_BLOB_NOCOPY;
#ifdef BFPILOT_HOST_BUILD
  /* Host tests only: trust a test CA instead of the public list. */
  const char *path = getenv("BFPILOT_TEST_CA");
  FILE *f = path ? fopen(path, "rb") : NULL;
  if(f) {
    blob->data = calloc(1, 65536);
    blob->len = blob->data ? fread(blob->data, 1, 65535, f) : 0;
    fclose(f);
    if(blob->len) return 0;
    free(blob->data);
  }
#endif
  return bfpilot_blob_unpack(bfpilot_cacert, (size_t)(bfpilot_cacert_end - bfpilot_cacert),
                             &blob->data, &blob->len);
}

static int global_ready(void) {
  static int state; /* 0 not tried, 1 ok, -1 failed */
  static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
  pthread_mutex_lock(&lock);
  if(!state) state = curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK ? 1 : -1;
  int ok = state == 1;
  pthread_mutex_unlock(&lock);
  return ok;
}

static int fetch_with_ca(const char *start_url, int policy, const char *accept, sink_t *s,
                         struct curl_blob *blob) {
  bfpilot_https_info_t *info = s->info;
  char url[HTTPS_URL_MAX];
  if(snprintf(url, sizeof(url), "%s", start_url) >= (int)sizeof(url)) {
    snprintf(info->error, sizeof(info->error), "URL path too long");
    return -ENAMETOOLONG;
  }
  for(int hop = 0; hop <= HTTPS_MAX_REDIRECTS; hop++) {
    if(!bfpilot_https_url_allowed(url, policy)) {
      snprintf(info->error, sizeof(info->error), hop ? "Redirected to a host BFpilot does not trust"
                                                     : "Only HTTPS links to allowed hosts can be used");
      return -EPERM;
    }
    struct curl_slist *resolve = NULL;
    int pin_rc = github_dns_pin(url, &resolve, info);
    if(pin_rc) return pin_rc;
    CURL *curl = curl_easy_init();
    if(!curl) {
      curl_slist_free_all(resolve);
      snprintf(info->error, sizeof(info->error), "Out of memory");
      return -ENOMEM;
    }
    struct curl_slist *headers = NULL;
    char accept_line[160];
    snprintf(accept_line, sizeof(accept_line), "Accept: %s",
             accept ? accept : "application/json");
    headers = curl_slist_append(headers, accept_line);
    if(strstr(url, "://api.github.com/"))
      headers = curl_slist_append(headers, "X-GitHub-Api-Version: 2022-11-28");
    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "https");
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L);
    curl_easy_setopt(curl, CURLOPT_CAINFO_BLOB, blob);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "BFpilot/" BUILD_VERSION);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 15L);
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 1024L);
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, 45L);
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, on_header);
    curl_easy_setopt(curl, CURLOPT_HEADERDATA, s);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, on_body);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, s);
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, on_xfer);
    curl_easy_setopt(curl, CURLOPT_XFERINFODATA, s);
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
    if(resolve) curl_easy_setopt(curl, CURLOPT_RESOLVE, resolve);
#ifdef BFPILOT_HOST_BUILD
    /* Host tests only: send named hosts to the local TLS fixture. */
    struct curl_slist *connect_to = NULL;
    const char *map = getenv("BFPILOT_TEST_CONNECT_TO");
    if(map) {
      char copy[1024];
      snprintf(copy, sizeof(copy), "%s", map);
      for(char *save = NULL, *e = strtok_r(copy, ",", &save); e; e = strtok_r(NULL, ",", &save))
        connect_to = curl_slist_append(connect_to, e);
      curl_easy_setopt(curl, CURLOPT_CONNECT_TO, connect_to);
    }
#endif
    CURLcode rc = curl_easy_perform(curl);
    long status = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
    info->status = status;
    char next[HTTPS_URL_MAX] = "";
    int next_len = 0;
    if(rc == CURLE_OK && status >= 300 && status < 400) {
      char *loc = NULL;
      if(curl_easy_getinfo(curl, CURLINFO_REDIRECT_URL, &loc) == CURLE_OK && loc)
        next_len = snprintf(next, sizeof(next), "%s", loc);
    }
    char curl_error[128];
    snprintf(curl_error, sizeof(curl_error), "%s", curl_easy_strerror(rc));
    curl_slist_free_all(headers);
    curl_slist_free_all(resolve);
#ifdef BFPILOT_HOST_BUILD
    curl_slist_free_all(connect_to);
#endif
    curl_easy_cleanup(curl);

    if(s->cancel && *s->cancel) {
      snprintf(info->error, sizeof(info->error), "Cancelled");
      return -ECANCELED;
    }
    if(s->too_big) {
      snprintf(info->error, sizeof(info->error), "The response is larger than allowed");
      return -EFBIG;
    }
    if(s->write_failed) {
      snprintf(info->error, sizeof(info->error), "Could not save the download (%s)",
               strerror(s->write_failed));
      return -s->write_failed;
    }
    if(rc != CURLE_OK) {
      if(rc == CURLE_PEER_FAILED_VERIFICATION || rc == CURLE_SSL_CACERT_BADFILE ||
         rc == CURLE_SSL_CONNECT_ERROR)
        snprintf(info->error, sizeof(info->error), "Secure connection failed: %s", curl_error);
      else if(rc == CURLE_COULDNT_RESOLVE_HOST) {
        char host[256];
        int github = !url_host(url, host, sizeof(host)) && bfpilot_github_dns_host(host);
        snprintf(info->error, sizeof(info->error),
                 "The console could not look up the server name. If its DNS is 127.0.0.1, check that nanoDNS is running.%s",
                 github ? " GitHub-only DNS is also available in Settings." : "");
      } else
        snprintf(info->error, sizeof(info->error), "Network error: %s", curl_error);
      return -EIO;
    }
    if(status >= 300 && status < 400) {
      if(next_len >= (int)sizeof(next)) {
        snprintf(info->error, sizeof(info->error), "URL path too long");
        return -ENAMETOOLONG;
      }
      if(!next[0]) {
        snprintf(info->error, sizeof(info->error), "Redirect without a location");
        return -EIO;
      }
      /* Discard any redirect body before the next hop. */
      if(s->fd >= 0 && (ftruncate(s->fd, 0) || lseek(s->fd, 0, SEEK_SET) < 0)) {
        snprintf(info->error, sizeof(info->error), "Could not reset the download file");
        return -EIO;
      }
      if(s->hashing) {
        mbedtls_sha256_free(&s->sha);
        mbedtls_sha256_init(&s->sha);
        mbedtls_sha256_starts(&s->sha, 0);
      }
      s->len = 0;
      if(s->data) s->data[0] = 0;
      s->total = s->received = info->bytes = 0;
      snprintf(url, sizeof(url), "%s", next);
      continue;
    }
    /* No Range requests here. An unsolicited 206 is not a complete file. */
    if(status == 200) return 0;
    if((status == 403 || status == 429) && info->ratelimit_remaining == 0) {
      snprintf(info->error, sizeof(info->error), "GitHub rate limit reached; try again later");
      return -EACCES;
    }
    if(status == 404) {
      snprintf(info->error, sizeof(info->error), "Not found (HTTP 404)");
      return -ENOENT;
    }
    snprintf(info->error, sizeof(info->error), "Server answered HTTP %ld", status);
    return status == 401 || status == 403 || status == 429 ? -EACCES : -EIO;
  }
  snprintf(info->error, sizeof(info->error), "Too many redirects");
  return -EIO;
}

static int fetch(const char *url, int policy, const char *accept, sink_t *s) {
  struct curl_blob ca;
  int rc = global_ready() ? ca_blob(&ca) : -EIO;
  if(rc) {
    snprintf(s->info->error, sizeof(s->info->error), "HTTPS is unavailable");
    return rc;
  }
  rc = fetch_with_ca(url, policy, accept, s, &ca);
  free(ca.data);
  return rc;
}

static void info_reset(bfpilot_https_info_t *info) {
  memset(info, 0, sizeof(*info));
  info->ratelimit_remaining = -1;
}

int bfpilot_https_get(const char *url, int policy, size_t max_bytes, const char *accept,
                      char **body, size_t *size, bfpilot_https_info_t *info) {
  bfpilot_https_info_t local;
  if(!info) info = &local;
  info_reset(info);
  *body = NULL;
  if(size) *size = 0;
  sink_t s = {.fd = -1, .max_bytes = max_bytes, .info = info};
  int rc = fetch(url, policy, accept, &s);
  if(rc) { free(s.data); return rc; }
  if(!s.data) s.data = calloc(1, 1);
  if(!s.data) return -ENOMEM;
  *body = s.data;
  if(size) *size = s.len;
  return 0;
}

static void hex(const unsigned char digest[32], char out[65]) {
  static const char digits[] = "0123456789abcdef";
  for(int i = 0; i < 32; i++) {
    out[i * 2] = digits[digest[i] >> 4];
    out[i * 2 + 1] = digits[digest[i] & 15];
  }
  out[64] = 0;
}

int bfpilot_https_download_fd(const char *url, int policy, int fd, uint64_t max_bytes,
                              const char *accept, atomic_int *cancel,
                              bfpilot_https_progress_fn progress, void *context,
                              char sha256_hex[65], bfpilot_https_info_t *info) {
  bfpilot_https_info_t local;
  if(!info) info = &local;
  info_reset(info);
  if(fd < 0 || ftruncate(fd, 0) || lseek(fd, 0, SEEK_SET) < 0) {
    snprintf(info->error, sizeof(info->error), "Could not prepare the download file");
    return -EIO;
  }
  sink_t s = {.fd = fd, .max_bytes = max_bytes, .info = info, .cancel = cancel,
              .progress = progress, .context = context, .hashing = 1};
  mbedtls_sha256_init(&s.sha);
  mbedtls_sha256_starts(&s.sha, 0);
  int rc = fetch(url, policy, accept ? accept : "application/octet-stream", &s);
  unsigned char digest[32];
  if(!rc && mbedtls_sha256_finish(&s.sha, digest)) rc = -EIO;
  mbedtls_sha256_free(&s.sha);
  if(!rc && sha256_hex) hex(digest, sha256_hex);
  return rc;
}

int bfpilot_sha256_file(const char *path, char out_hex[65]) {
  int fd = open(path, O_RDONLY);
  if(fd < 0) return -errno;
  mbedtls_sha256_context sha;
  mbedtls_sha256_init(&sha);
  mbedtls_sha256_starts(&sha, 0);
  unsigned char *buf = malloc(65536);
  int rc = buf ? 0 : -ENOMEM;
  while(!rc) {
    ssize_t n = read(fd, buf, 65536);
    if(n < 0 && errno == EINTR) continue;
    if(n < 0) { rc = -errno; break; }
    if(!n) break;
    mbedtls_sha256_update(&sha, buf, (size_t)n);
  }
  unsigned char digest[32];
  if(!rc && mbedtls_sha256_finish(&sha, digest)) rc = -EIO;
  if(!rc) hex(digest, out_hex);
  mbedtls_sha256_free(&sha);
  free(buf);
  close(fd);
  return rc;
}

int bfpilot_sha256_hex_valid(const char *text) {
  if(!text || strlen(text) != 64) return 0;
  for(int i = 0; i < 64; i++)
    if(!isxdigit((unsigned char)text[i])) return 0;
  return 1;
}
