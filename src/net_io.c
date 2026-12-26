#ifndef __FreeBSD__
#define _DEFAULT_SOURCE
#endif
#include "net_io.h"
#include "random_bytes.h"

#include <curl/curl.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <limits.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>
#include <yxml.h>

#define NET_PATH_MAX 1024
#define NET_LIST_MAX (8u * 1024u * 1024u)
#define NET_READ_MAX (2u * 1024u * 1024u)
#define NET_URL_MAX (288 + NET_PATH_MAX * 3 + 2)
#define NET_ETAG_MAX BFPILOT_NET_ETAG_MAX

struct bfpilot_net {
  bfpilot_net_protocol_t protocol;
  CURL *session;
  char origin[288];
  char *base;
  char *user;
  char *password;
  int ftp_typed_walk, ftp_relay;
  long login; /* the login the WebDAV server asked for, or 0 while unknown */
  time_t read_modified; /* Last-Modified of the latest WebDAV read, or 0 */
  int list_partial; /* the latest listing held an item that could not be used */
};

struct body {
  char *bytes;
  size_t size;
  size_t limit;
  int error;
};

static pthread_once_t curl_once = PTHREAD_ONCE_INIT;
static CURLcode curl_init_result;

static void initialize_curl(void) {
  curl_init_result = curl_global_init(CURL_GLOBAL_DEFAULT);
}

static int valid_path(const char *path) {
  if (!path || strlen(path) >= NET_PATH_MAX || (path[0] && path[0] != '/'))
    return 0;
  for (const char *part = path; *part;) {
    const char *next = strchr(part + 1, '/');
    size_t size = next ? (size_t)(next - part - 1) : strlen(part + 1);
    if (part[1] && !size)
      return 0;
    if ((size == 1 && part[1] == '.') ||
        (size == 2 && part[1] == '.' && part[2] == '.'))
      return 0;
    for (size_t i = 1; i <= size; ++i) {
      unsigned char c = (unsigned char)part[i];
      if (c < 32 || c == 127 || c == '\\')
        return 0;
    }
    if (!next)
      break;
    part = next;
  }
  return 1;
}

static int valid_name(const char *name) {
  if (!name[0] || !strcmp(name, ".") || !strcmp(name, "..") ||
      strchr(name, '/') || strlen(name) >= 256)
    return 0;
  for (const unsigned char *p = (const unsigned char *)name; *p; ++p)
    if (*p < 32 || *p == 127 || *p == '\\')
      return 0;
  return 1;
}

static int safe_server(const char *server) {
  if (!server || !*server || strlen(server) >= 256)
    return 0;
  return strspn(server, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ"
                        "0123456789.:-[]") == strlen(server);
}

int bfpilot_net_open(const bfpilot_net_config_t *config, bfpilot_net_t **out) {
  if (!out)
    return -EINVAL;
  *out = NULL;
  if (!config || !safe_server(config->server) || !valid_path(config->base) ||
      (config->protocol != BFPILOT_NET_FTP &&
       config->protocol != BFPILOT_NET_WEBDAV) ||
      (config->user && strlen(config->user) > 255) ||
      (config->password && strlen(config->password) > 255))
    return -EINVAL;
  if (pthread_once(&curl_once, initialize_curl) || curl_init_result != CURLE_OK)
    return -EIO;
  bfpilot_net_t *net = calloc(1, sizeof(*net));
  if (!net)
    return -ENOMEM;
  net->protocol = config->protocol;
  snprintf(net->origin, sizeof(net->origin), "%s://%s",
           net->protocol == BFPILOT_NET_FTP ? "ftp" : "http", config->server);
  CURLU *parsed = curl_url();
  CURLUcode parsed_rc = parsed ? curl_url_set(parsed, CURLUPART_URL, net->origin,
                                             CURLU_DISALLOW_USER) : CURLUE_OUT_OF_MEMORY;
  curl_url_cleanup(parsed);
  if (parsed_rc != CURLUE_OK) {
    free(net);
    return parsed_rc == CURLUE_OUT_OF_MEMORY ? -ENOMEM : -EINVAL;
  }
  net->base = strdup(config->base);
  net->user = strdup(config->user ? config->user : "");
  net->password = strdup(config->password ? config->password : "");
  net->session = curl_easy_init();
  if (!net->base || !net->user || !net->password || !net->session) {
    bfpilot_net_close(net);
    return -ENOMEM;
  }
  size_t length = strlen(net->base);
  if (length && net->base[length - 1] == '/')
    net->base[length - 1] = 0;
  *out = net;
  return 0;
}

void bfpilot_net_close(bfpilot_net_t *net) {
  if (!net)
    return;
  if (net->session)
    curl_easy_cleanup(net->session);
  if (net->password)
    for (volatile char *p = net->password; *p; ++p)
      *p = 0;
  free(net->password);
  free(net->user);
  free(net->base);
  free(net);
}

int bfpilot_net_can_create_file(const bfpilot_net_t *net) {
  return net && net->protocol == BFPILOT_NET_WEBDAV;
}

int bfpilot_net_is_ftp(const bfpilot_net_t *net) {
  return net && net->protocol == BFPILOT_NET_FTP;
}

void bfpilot_net_enable_ftp_relay(bfpilot_net_t *net) {
  if (bfpilot_net_is_ftp(net)) net->ftp_relay = 1;
}

static int resource_path(const bfpilot_net_t *net, const char *path,
                         char out[NET_PATH_MAX]) {
  if (!valid_path(path))
    return -EINVAL;
  int n = snprintf(out, NET_PATH_MAX, "%s%s", net->base, path);
  if (n >= NET_PATH_MAX)
    return -ENAMETOOLONG;
  if (!n)
    strcpy(out, "/");
  return 0;
}

static int unreserved(unsigned char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
         (c >= '0' && c <= '9') || c == '-' || c == '.' || c == '_' || c == '~';
}

static int resource_url(const bfpilot_net_t *net, const char *path, int collection,
                        char url[NET_URL_MAX]) {
  char resource[NET_PATH_MAX];
  int rc = resource_path(net, path, resource);
  if (rc)
    return rc;
  size_t pos = strlen(net->origin);
  memcpy(url, net->origin, pos);
  static const char hex[] = "0123456789ABCDEF";
  for (const unsigned char *p = (const unsigned char *)resource; *p; ++p) {
    if (*p == '/' || unreserved(*p)) {
      url[pos++] = (char)*p;
    } else {
      url[pos++] = '%';
      url[pos++] = hex[*p >> 4];
      url[pos++] = hex[*p & 15];
    }
  }
  if (collection && url[pos - 1] != '/')
    url[pos++] = '/';
  url[pos] = 0;
  return 0;
}

static int prepare(bfpilot_net_t *net, const char *path, int collection) {
  char url[NET_URL_MAX];
  int rc = resource_url(net, path, collection, url);
  if (rc)
    return rc;
  CURL *easy = net->session;
  curl_easy_reset(easy);
#define SETOPT(option, value) do { \
    CURLcode set_rc = curl_easy_setopt(easy, option, value); \
    if (set_rc != CURLE_OK) return set_rc == CURLE_OUT_OF_MEMORY ? -ENOMEM : -EIO; \
  } while (0)
  SETOPT(CURLOPT_URL, url);
  SETOPT(CURLOPT_PROTOCOLS_STR, net->protocol == BFPILOT_NET_FTP ? "ftp" : "http");
  /* Some libcurl builds omit the proxy option entirely. */
  CURLcode proxy = curl_easy_setopt(easy, CURLOPT_PROXY, "");
  if (proxy != CURLE_OK && proxy != CURLE_UNKNOWN_OPTION && proxy != CURLE_NOT_BUILT_IN)
    return proxy == CURLE_OUT_OF_MEMORY ? -ENOMEM : -EIO;
  SETOPT(CURLOPT_NOSIGNAL, 1L);
  SETOPT(CURLOPT_CONNECTTIMEOUT_MS, 5000L);
  SETOPT(CURLOPT_TIMEOUT_MS, 20000L);
  if (net->protocol == BFPILOT_NET_FTP) {
    SETOPT(CURLOPT_FTP_SKIP_PASV_IP, 1L);
    SETOPT(CURLOPT_USERNAME, net->user[0] ? net->user : "anonymous");
    SETOPT(CURLOPT_PASSWORD, net->password);
  } else {
    /* On the PS5 a request on a reused HTTP connection stalls about 50 ms
       (measured 11 Dec with the same server and console, where a fresh
       connection per request costs a few ms). WebDAV requests therefore use
       their own connection; FTP keeps its logged-in control connection. */
    SETOPT(CURLOPT_FORBID_REUSE, 1L);
  }
  if (net->protocol != BFPILOT_NET_FTP && net->user[0]) {
    /* With one known scheme, Basic goes out with the first request. */
    SETOPT(CURLOPT_HTTPAUTH, net->login ? net->login : (long)(CURLAUTH_BASIC | CURLAUTH_DIGEST));
    SETOPT(CURLOPT_USERNAME, net->user);
    SETOPT(CURLOPT_PASSWORD, net->password);
  }
  return 0;
}

static int request_error(bfpilot_net_t *net, CURLcode rc, long status) {
  if (rc == CURLE_OPERATION_TIMEDOUT)
    return -ETIMEDOUT;
  if (rc == CURLE_OUT_OF_MEMORY)
    return -ENOMEM;
  if (status == 401 || status == 403 || status == 530 || rc == CURLE_LOGIN_DENIED ||
      rc == CURLE_REMOTE_ACCESS_DENIED)
    return -EACCES;
  if (status == 404 || status == 410 || status == 550 || rc == CURLE_REMOTE_FILE_NOT_FOUND)
    return -ENOENT;
  if (rc == CURLE_RANGE_ERROR || rc == CURLE_FTP_COULDNT_USE_REST ||
      status == 405 || status == 416 || status == 501 ||
      (status >= 300 && status < 400 && net->protocol == BFPILOT_NET_WEBDAV))
    return -ENOTSUP;
  return rc == CURLE_OK ? 0 : -EIO;
}

static size_t collect(char *data, size_t size, size_t count, void *context) {
  struct body *body = context;
  if (size && count > (body->limit - body->size) / size) {
    body->error = -EFBIG;
    return 0;
  }
  size_t length = size * count;
  memcpy(body->bytes + body->size, data, length);
  body->size += length;
  return length;
}

static int perform(bfpilot_net_t *net, long *status) {
  CURLcode curl_rc = curl_easy_perform(net->session);
  *status = 0;
  if (curl_easy_getinfo(net->session, CURLINFO_RESPONSE_CODE, status) != CURLE_OK)
    return -EIO;
  if (net->protocol == BFPILOT_NET_WEBDAV && net->user[0]) {
    long used = 0;
    if (*status == 401)
      net->login = 0;
    else if (curl_easy_getinfo(net->session, CURLINFO_HTTPAUTH_USED, &used) == CURLE_OK &&
             (used == CURLAUTH_BASIC || used == CURLAUTH_DIGEST))
      net->login = used;
  }
  return request_error(net, curl_rc, *status);
}

static int decimal(const char *text, uint64_t maximum, uint64_t *value) {
  uint64_t result = 0;
  if (!*text)
    return -EPROTO;
  for (; *text; ++text) {
    if (*text < '0' || *text > '9' || result > (maximum - (*text - '0')) / 10)
      return -EPROTO;
    result = result * 10 + (unsigned)(*text - '0');
  }
  *value = result;
  return 0;
}

static uint64_t identity_hash_bytes(const char *text, size_t length, uint64_t value) {
  for (size_t i = 0; i < length; ++i)
    value = (value ^ (unsigned char)text[i]) * UINT64_C(1099511628211);
  return value;
}

static uint64_t identity_hash(const char *text, uint64_t value) {
  return identity_hash_bytes(text, strlen(text), value);
}

static uint64_t network_scope(const bfpilot_net_t *net, const char *path) {
  uint64_t hash = identity_hash(net->origin, UINT64_C(14695981039346656037));
  hash = identity_hash("\n", hash);
  hash = identity_hash(net->base, hash);
  hash = identity_hash("\n", hash);
  hash = identity_hash(net->user, hash);
  hash = identity_hash("\n", hash);
  return identity_hash(path, hash);
}

static void stat_entry(const bfpilot_net_t *net, const char *path, int dir,
                       uint64_t size, time_t modified, struct stat *st) {
  memset(st, 0, sizeof(*st));
  uint64_t origin = identity_hash(net->origin, UINT64_C(14695981039346656037));
  uint64_t base = identity_hash(net->base, origin);
  size_t length = strlen(path);
  if (length && path[length - 1] == '/')
    --length;
  st->st_dev = (dev_t)(0x60000000u | ((unsigned)origin & 0x1fffffffu));
  /* Two saved bases can address distinct files with the same relative path. */
  st->st_ino = (ino_t)(identity_hash_bytes(path, length, base) | 1);
  st->st_mode = dir ? S_IFDIR | 0555 : S_IFREG | 0444;
  st->st_size = (off_t)size;
  st->st_mtime = modified;
}

struct dav_quota {
  uint64_t used;
  uint64_t available;
  int has_used;
  int has_available;
};

struct listing {
  bfpilot_net_t *net;
  const char *path;
  bfpilot_net_entry_t entry;
  void *context;
  char *direct_etag;
  struct dav_quota *direct_quota;
  int ftp_tree_entries;
  const char *ftp_stat_name;
};

static int emit_entry(const struct listing *list, const char *name,
                      int dir, uint64_t size, time_t modified) {
  if (!strcmp(name, ".") || !strcmp(name, ".."))
    return 0;
  /* One name that cannot be used must not hide the rest of the folder. */
  if (!valid_name(name)) {
    list->net->list_partial = 1;
    return 0;
  }
  char child[NET_PATH_MAX];
  const char *separator = list->path[strlen(list->path) - 1] == '/' ? "" : "/";
  int n = snprintf(child, sizeof(child), "%s%s%s", list->path, separator, name);
  if (n >= (int)sizeof(child))
    return -ENAMETOOLONG;
  struct stat st;
  stat_entry(list->net, child, dir, size, modified, &st);
  return list->entry(name, &st, list->context);
}

static time_t ftp_modified(const char *value) {
  size_t digits = strspn(value, "0123456789");
  if (digits != 14 || (value[digits] && value[digits] != '.'))
    return 0;
  char utc[32];
  snprintf(utc, sizeof(utc), "%.8s %.2s:%.2s:%.2s GMT",
           value, value + 8, value + 10, value + 12);
  time_t parsed = curl_getdate(utc, NULL);
  return parsed == (time_t)-1 ? 0 : parsed;
}

static int ftp_listing(const struct listing *list, char *data) {
  char *next_line;
  for (char *line = data; *line; line = next_line) {
    next_line = strchr(line, '\n');
    if (next_line)
      *next_line++ = 0;
    else
      next_line = line + strlen(line);
    size_t length = strlen(line);
    if (length && line[length - 1] == '\r')
      line[--length] = 0;
    char *name = strchr(line, ' ');
    if (!name)
      return -EPROTO;
    *name++ = 0;
    int type = 0;
    int has_size = 0;
    uint64_t size = 0;
    time_t modified = 0;
    for (char *fact = line; *fact;) {
      char *end = strchr(fact, ';');
      char *equals = strchr(fact, '=');
      if (!end || !equals || equals >= end)
        return -EPROTO;
      *end = 0;
      *equals++ = 0;
      if (!strcasecmp(fact, "type")) {
        if (!strcasecmp(equals, "dir"))
          type = 1;
        else if (!strcasecmp(equals, "file"))
          type = 2;
      } else if (!strcasecmp(fact, "size")) {
        int rc = decimal(equals, INT64_MAX, &size);
        if (rc)
          return rc;
        has_size = 1;
      } else if (!strcasecmp(fact, "modify")) {
        modified = ftp_modified(equals);
      }
      fact = end + 1;
    }
    if (!type)
      continue;
    if (type == 2 && !has_size)
      return -EPROTO;
    int rc = emit_entry(list, name, type == 1, size, modified);
    if (rc)
      return rc;
  }
  return 0;
}

static char *ftp_list_field(char **cursor) {
  char *start = *cursor + strspn(*cursor, " \t");
  char *end = start + strcspn(start, " \t");
  *cursor = end + (*end != 0);
  *end = 0;
  return start;
}

static time_t ftp_list_time(int year, int month, int day, int hour, int minute) {
  if (year < 1900 || year > 9999 || month < 1 || month > 12 ||
      day < 1 || day > 31 || hour < 0 || hour > 23 || minute < 0 || minute > 59)
    return 0;
  struct tm tm = {
    .tm_year = year - 1900, .tm_mon = month - 1, .tm_mday = day,
    .tm_hour = hour, .tm_min = minute,
  };
  time_t value = timegm(&tm);
  if (tm.tm_mon != month - 1 || tm.tm_mday != day || value < 0)
    return 0;
  return value;
}

static time_t ftp_unix_list_time(const char *month, const char *day,
                                 const char *clock_or_year) {
  static const char *months[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                 "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
  int month_number = 0;
  for (int i = 0; i < 12; ++i) {
    if (!strcasecmp(month, months[i])) {
      month_number = i + 1;
      break;
    }
  }
  uint64_t day_number, year;
  if (!month_number || decimal(day, 31, &day_number))
    return 0;
  if (strlen(clock_or_year) == 4 && !decimal(clock_or_year, 9999, &year))
    return ftp_list_time((int)year, month_number, (int)day_number, 0, 0);

  int hour, minute, last = 0;
  if (sscanf(clock_or_year, "%2d:%2d%n", &hour, &minute, &last) != 2 ||
      clock_or_year[last])
    return 0;
  time_t now = time(NULL);
  struct tm current;
  if (!gmtime_r(&now, &current))
    return 0;
  int current_year = current.tm_year + 1900;
  time_t value = ftp_list_time(current_year, month_number, (int)day_number,
                               hour, minute);
  return value > now + 86400
      ? ftp_list_time(current_year - 1, month_number, (int)day_number, hour, minute)
      : value;
}

static int ftp_unix_list_entry(const struct listing *list, char *line) {
  char *cursor = line;
  const char *mode = ftp_list_field(&cursor);
  if (strlen(mode) < 10)
    return -EPROTO;
  int special = mode[0] != 'd' && mode[0] != '-';
  if (special && list->ftp_tree_entries) return -ENOTSUP;
  if (special && !list->ftp_stat_name) return 0;
  const char *links = ftp_list_field(&cursor);
  const char *owner = ftp_list_field(&cursor);
  const char *group = ftp_list_field(&cursor);
  const char *length = ftp_list_field(&cursor);
  if ((mode[0] == 'b' || mode[0] == 'c') && strchr(length, ',') &&
      length[strlen(length) - 1] == ',')
    (void)ftp_list_field(&cursor);
  const char *month = ftp_list_field(&cursor);
  const char *day = ftp_list_field(&cursor);
  const char *clock_or_year = ftp_list_field(&cursor);
  if (!*links || !*owner || !*group || !*clock_or_year || !*cursor)
    return -EPROTO;
  if (special) {
    const char *wanted = list->ftp_stat_name;
    size_t wanted_length = strlen(wanted);
    if (!strcmp(cursor, wanted) ||
        (mode[0] == 'l' && !strncmp(cursor, wanted, wanted_length) &&
         !strncmp(cursor + wanted_length, " -> ", 4)))
      return -EEXIST;
    return 0;
  }
  uint64_t size;
  if (decimal(length, INT64_MAX, &size)) return -EPROTO;
  if (!strcmp(cursor, ".") || !strcmp(cursor, ".."))
    return 0;
  return emit_entry(list, cursor, mode[0] == 'd', size,
                    ftp_unix_list_time(month, day, clock_or_year));
}

static int ftp_dos_list_entry(const struct listing *list, char *line) {
  char *cursor = line;
  const char *date = ftp_list_field(&cursor);
  const char *clock = ftp_list_field(&cursor);
  const char *length = ftp_list_field(&cursor);
  int month, day, year, hour, minute, date_end = 0, clock_end = 0;
  if (sscanf(date, "%2d-%2d-%4d%n", &month, &day, &year, &date_end) != 3 ||
      date[date_end] ||
      sscanf(clock, "%2d:%2d%n", &hour, &minute, &clock_end) != 2 ||
      (strcasecmp(clock + clock_end, "AM") && strcasecmp(clock + clock_end, "PM")) ||
      hour < 1 || hour > 12 || year < 0)
    return -EPROTO;
  if (year < 100)
    year += year < 70 ? 2000 : 1900;
  hour = hour % 12 + (!strcasecmp(clock + clock_end, "PM") ? 12 : 0);
  int directory = !strcasecmp(length, "<DIR>");
  uint64_t size = 0;
  cursor += strspn(cursor, " \t");
  if ((!directory && decimal(length, INT64_MAX, &size)) || !*cursor)
    return -EPROTO;
  if (!strcmp(cursor, ".") || !strcmp(cursor, ".."))
    return 0;
  return emit_entry(list, cursor, directory, size,
                    ftp_list_time(year, month, day, hour, minute));
}

static int ftp_legacy_listing(const struct listing *list, char *data) {
  for (char *line, *save = NULL; (line = strtok_r(data, "\n", &save)); data = NULL) {
    size_t size = strlen(line);
    if (size && line[size - 1] == '\r')
      line[--size] = 0;
    if (!size || !strncmp(line, "total ", 6))
      continue;
    int rc;
    if (strchr("-dlbcps", line[0]))
      rc = ftp_unix_list_entry(list, line);
    else if (list->net->ftp_typed_walk)
      return -ENOTSUP;
    else if (line[0] >= '0' && line[0] <= '9')
      rc = ftp_dos_list_entry(list, line);
    else
      return -EPROTO;
    if (rc)
      return rc;
  }
  return 0;
}

enum dav_field {
  DAV_OTHER, DAV_ROOT, DAV_RESPONSE, DAV_HREF, DAV_PROPSTAT, DAV_PROP,
  DAV_STATUS, DAV_RESOURCETYPE, DAV_COLLECTION, DAV_LENGTH, DAV_MODIFIED, DAV_ETAG,
  DAV_QUOTA_USED, DAV_QUOTA_AVAILABLE
};

struct dav_props {
  int success;
  int directory;
  int has_size;
  uint64_t size;
  time_t modified;
  char etag[NET_ETAG_MAX];
  struct dav_quota quota;
};

static enum dav_field dav_tag(enum dav_field parent, const char *name) {
  const char *local = strchr(name, ':');
  name = local ? local + 1 : name;
  if (parent == DAV_OTHER && !strcmp(name, "multistatus")) return DAV_ROOT;
  if (parent == DAV_ROOT && !strcmp(name, "response")) return DAV_RESPONSE;
  if (parent == DAV_RESPONSE && !strcmp(name, "href")) return DAV_HREF;
  if (parent == DAV_RESPONSE && !strcmp(name, "propstat")) return DAV_PROPSTAT;
  if (parent == DAV_PROPSTAT && !strcmp(name, "prop")) return DAV_PROP;
  if (parent == DAV_PROPSTAT && !strcmp(name, "status")) return DAV_STATUS;
  if (parent == DAV_PROP && !strcmp(name, "resourcetype")) return DAV_RESOURCETYPE;
  if (parent == DAV_RESOURCETYPE && !strcmp(name, "collection")) return DAV_COLLECTION;
  if (parent == DAV_PROP && !strcmp(name, "getcontentlength")) return DAV_LENGTH;
  if (parent == DAV_PROP && !strcmp(name, "getlastmodified")) return DAV_MODIFIED;
  if (parent == DAV_PROP && !strcmp(name, "getetag")) return DAV_ETAG;
  if (parent == DAV_PROP && !strcmp(name, "quota-used-bytes")) return DAV_QUOTA_USED;
  if (parent == DAV_PROP && !strcmp(name, "quota-available-bytes")) return DAV_QUOTA_AVAILABLE;
  return DAV_OTHER;
}

static int dav_status(const char *text) {
  const char *code = strchr(text, ' ');
  return !strncmp(text, "HTTP/", 5) && code && strlen(code) >= 4 && code[1] == '2' &&
         code[2] >= '0' && code[2] <= '9' && code[3] >= '0' && code[3] <= '9' &&
         (!code[4] || code[4] == ' ');
}

static int strong_etag(const char *value) {
  size_t length = strlen(value);
  if (length < 2 || length >= NET_ETAG_MAX ||
      value[0] != '"' || value[length - 1] != '"')
    return 0;
  for (size_t i = 1; i + 1 < length; ++i) {
    unsigned char ch = (unsigned char)value[i];
    if (ch < 0x21 || ch > 0x7e || ch == '"')
      return 0;
  }
  return 1;
}

static int dav_entry(const struct listing *list, const char *requested,
                     const char *href, const struct dav_props *properties,
                     struct stat *direct) {
  if (!properties->success || !href[0]) {
    list->net->list_partial = 1;
    return 0;
  }
  /* DAV permits an absolute URI or a path. Keep the configured origin fixed. */
  size_t origin_size = strlen(list->net->origin);
  if (!strncmp(href, list->net->origin, origin_size) && href[origin_size] == '/')
    href += origin_size;
  if (*href != '/' || strchr(href, '?') || strchr(href, '#')) {
    list->net->list_partial = 1;
    return 0;
  }
  int path_size = 0;
  char *path = curl_easy_unescape(list->net->session, href, 0, &path_size);
  if (!path)
    return -ENOMEM;
  int rc = 0;
  if ((size_t)path_size != strlen(path) || !valid_path(path)) {
    list->net->list_partial = 1;
  } else {
    if (path_size > 1 && path[path_size - 1] == '/')
      path[--path_size] = 0;
    size_t size = strlen(requested);
    if (direct && !strcmp(requested, path)) {
      if (!properties->directory && !properties->has_size)
        rc = -ENOTSUP;
      else {
        stat_entry(list->net, list->path, properties->directory, properties->size,
                   properties->modified, direct);
        if (list->direct_etag)
          strcpy(list->direct_etag, properties->etag);
        if (list->direct_quota)
          *list->direct_quota = properties->quota;
      }
    } else if (!direct && strcmp(requested, path)) {
      /* Everything besides the folder itself has to be an item in it. A name
       * with a slash or an address elsewhere could stand for a file that
       * would be missing from a copy and then be deleted with the folder. */
      const char *name = !strncmp(path, requested, size) &&
                         (size == 1 || path[size] == '/') ? path + size + (size != 1) : "";
      if (!*name || strchr(name, '/'))
        list->net->list_partial = 1;
      else if (!properties->directory && !properties->has_size)
        rc = -ENOTSUP;
      else
        rc = emit_entry(list, name, properties->directory, properties->size,
                        properties->modified);
    }
  }
  curl_free(path);
  return rc;
}

static int dav_listing(const struct listing *list, const struct body *body,
                       struct stat *direct) {
  char xml_stack[4096];
  yxml_t parser;
  yxml_init(&parser, xml_stack, sizeof(xml_stack));
  enum dav_field fields[32] = {DAV_OTHER};
  struct dav_props pending = {0}, chosen = {0};
  char href[NET_PATH_MAX * 3 + 288] = {0};
  char content[sizeof(href)];
  char requested[NET_PATH_MAX];
  int rc = resource_path(list->net, list->path, requested);
  if (rc)
    return rc;
  size_t length = strlen(requested);
  if (length > 1 && requested[length - 1] == '/')
    requested[length - 1] = 0;
  size_t depth = 0, used = 0;
  int saw_root = 0;
  if (direct)
    memset(direct, 0, sizeof(*direct));
  for (size_t i = 0; i < body->size; ++i) {
    yxml_ret_t token = yxml_parse(&parser, (unsigned char)body->bytes[i]);
    if (token < YXML_OK)
      return -EPROTO;
    if (token == YXML_ELEMSTART) {
      if (depth + 1 == sizeof(fields) / sizeof(fields[0]))
        return -EOVERFLOW;
      enum dav_field field = dav_tag(fields[depth], parser.elem);
      fields[++depth] = field;
      used = 0;
      if (depth == 1) {
        if (field != DAV_ROOT)
          return -EPROTO;
        saw_root = 1;
      } else if (field == DAV_RESPONSE) {
        href[0] = 0;
        memset(&chosen, 0, sizeof(chosen));
      } else if (field == DAV_PROPSTAT) {
        memset(&pending, 0, sizeof(pending));
      } else if (field == DAV_COLLECTION) {
        pending.directory = 1;
      }
    } else if (token == YXML_CONTENT &&
               (fields[depth] == DAV_HREF || fields[depth] == DAV_STATUS ||
                fields[depth] == DAV_LENGTH || fields[depth] == DAV_MODIFIED ||
                fields[depth] == DAV_ETAG || fields[depth] == DAV_QUOTA_USED ||
                fields[depth] == DAV_QUOTA_AVAILABLE)) {
      size_t chunk = strlen(parser.data);
      if (chunk >= sizeof(content) - used)
        return -EOVERFLOW;
      memcpy(content + used, parser.data, chunk);
      used += chunk;
    } else if (token == YXML_ELEMEND) {
      content[used] = 0;
      char *value = content + strspn(content, " \t\r\n");
      while (used && strchr(" \t\r\n", content[used - 1]))
        content[--used] = 0;
      switch (fields[depth--]) {
      case DAV_HREF:
        strcpy(href, value);
        break;
      case DAV_STATUS:
        pending.success = dav_status(value);
        break;
      case DAV_LENGTH:
        pending.has_size = !decimal(value, INT64_MAX, &pending.size);
        break;
      case DAV_MODIFIED:
        pending.modified = curl_getdate(value, NULL);
        if (pending.modified == (time_t)-1)
          pending.modified = 0;
        break;
      case DAV_ETAG:
        if (strong_etag(value))
          strcpy(pending.etag, value);
        break;
      case DAV_QUOTA_USED:
        pending.quota.has_used = !decimal(value, UINT64_MAX, &pending.quota.used);
        break;
      case DAV_QUOTA_AVAILABLE:
        pending.quota.has_available =
            !decimal(value, UINT64_MAX, &pending.quota.available);
        break;
      case DAV_PROPSTAT:
        if (pending.success) {
          chosen.success = 1;
          chosen.directory |= pending.directory;
          if (pending.has_size) {
            chosen.has_size = 1;
            chosen.size = pending.size;
          }
          if (pending.modified)
            chosen.modified = pending.modified;
          if (pending.etag[0])
            strcpy(chosen.etag, pending.etag);
          if (pending.quota.has_used) {
            chosen.quota.used = pending.quota.used;
            chosen.quota.has_used = 1;
          }
          if (pending.quota.has_available) {
            chosen.quota.available = pending.quota.available;
            chosen.quota.has_available = 1;
          }
        }
        break;
      case DAV_RESPONSE:
        rc = dav_entry(list, requested, href, &chosen, direct);
        if (rc)
          return rc;
        break;
      default:
        break;
      }
      used = 0;
    }
  }
  if (!saw_root || yxml_eof(&parser) != YXML_OK)
    return -EPROTO;
  return direct && !direct->st_mode ? -ENOENT : 0;
}

static int append_header(struct curl_slist **headers, const char *value) {
  struct curl_slist *updated = curl_slist_append(*headers, value);
  if (!updated)
    return -ENOMEM;
  *headers = updated;
  return 0;
}

static int listing_request_with_command(const struct listing *list,
                                        struct stat *direct, const char *ftp_command) {
  bfpilot_net_t *net = list->net;
  int rc = prepare(net, list->path, net->protocol == BFPILOT_NET_FTP);
  if (rc)
    return rc;
  CURL *easy = net->session;
  struct body body = {.limit = NET_LIST_MAX};
  struct curl_slist *headers = NULL;
  body.bytes = malloc(body.limit + 1);
  if (!body.bytes)
    return -ENOMEM;
  const char dav_body[] = "<?xml version=\"1.0\"?>"
    "<propfind xmlns=\"DAV:\"><prop><resourcetype/><getcontentlength/>"
    "<getlastmodified/><getetag/><quota-used-bytes/><quota-available-bytes/>"
    "</prop></propfind>";
  if (net->protocol == BFPILOT_NET_FTP) {
    if (curl_easy_setopt(easy, CURLOPT_CUSTOMREQUEST, ftp_command) != CURLE_OK)
      rc = -EIO;
  } else {
    rc = append_header(&headers, direct ? "Depth: 0" : "Depth: 1");
    if (!rc)
      rc = append_header(&headers, "Content-Type: application/xml; charset=utf-8");
    if (!rc && (curl_easy_setopt(easy, CURLOPT_HTTPHEADER, headers) != CURLE_OK ||
                curl_easy_setopt(easy, CURLOPT_POSTFIELDS, dav_body) != CURLE_OK ||
                curl_easy_setopt(easy, CURLOPT_CUSTOMREQUEST, "PROPFIND") != CURLE_OK))
      rc = -EIO;
  }
  if (!rc && (curl_easy_setopt(easy, CURLOPT_WRITEFUNCTION, collect) != CURLE_OK ||
              curl_easy_setopt(easy, CURLOPT_WRITEDATA, &body) != CURLE_OK))
    rc = -EIO;
  long status = 0;
  if (!rc)
    rc = perform(net, &status);
  if (body.error)
    rc = body.error;
  if (!rc && memchr(body.bytes, 0, body.size))
    rc = -EPROTO;
  if (net->protocol == BFPILOT_NET_FTP &&
      (status == 500 || status == 501 || status == 502 || status == 504))
    rc = -ENOSYS;
  if (!rc) {
    body.bytes[body.size] = 0;
    if (net->protocol == BFPILOT_NET_FTP)
      rc = status >= 200 && status < 300
          ? (!strcmp(ftp_command, "MLSD") ? ftp_listing(list, body.bytes)
                                          : ftp_legacy_listing(list, body.bytes))
          : -ENOTSUP;
    else
      rc = status == 207 ? dav_listing(list, &body, direct) : -EPROTO;
  }
  curl_slist_free_all(headers);
  free(body.bytes);
  return rc;
}

static int listing_request(const struct listing *list, struct stat *direct) {
  if (list->net->ftp_typed_walk) {
    /* MLSD may follow links. Walk only a complete typed Unix-style listing. */
    int rc = listing_request_with_command(list, direct, "LIST -a");
    return rc == -ENOSYS ? -ENOTSUP : rc;
  }
  int rc = listing_request_with_command(list, direct, "MLSD");
  if (rc != -ENOSYS)
    return rc;
  rc = listing_request_with_command(list, direct, "LIST -a");
  return rc == -ENOSYS || rc == -ENOENT
      ? listing_request_with_command(list, direct, "LIST") : rc;
}

int bfpilot_net_list(bfpilot_net_t *net, const char *path,
                      bfpilot_net_entry_t entry, void *context) {
  if (!net || !entry || !valid_path(path))
    return -EINVAL;
  const struct listing list = {
    .net = net, .path = *path ? path : "/", .entry = entry, .context = context,
    .ftp_tree_entries = net->ftp_typed_walk,
  };
  net->list_partial = 0;
  return listing_request(&list, NULL);
}

int bfpilot_net_list_partial(const bfpilot_net_t *net) {
  return net && net->list_partial;
}

struct stat_search {
  const char *name;
  struct stat *st;
  int found;
};

static int stat_child(const char *name, const struct stat *st, void *context) {
  struct stat_search *lookup = context;
  if (!strcmp(lookup->name, name)) {
    *lookup->st = *st;
    lookup->found = 1;
  }
  return 0;
}

int bfpilot_net_stat(bfpilot_net_t *net, const char *path, struct stat *st) {
  if (!net || !st || !valid_path(path))
    return -EINVAL;
  if (!*path)
    path = "/";
  if (net->protocol == BFPILOT_NET_WEBDAV) {
    const struct listing list = {.net = net, .path = path};
    return listing_request(&list, st);
  }
  if (!strcmp(path, "/")) {
    stat_entry(net, path, 1, 0, 0, st);
    return 0;
  }
  char parent[NET_PATH_MAX];
  strcpy(parent, path);
  char *name = strrchr(parent, '/');
  if (!name[1] && name != parent) {
    *name = 0;
    name = strrchr(parent, '/');
  }
  *name++ = 0;
  struct stat_search lookup = {name, st, 0};
  const struct listing list = {
    .net = net, .path = *parent ? parent : "/", .entry = stat_child, .context = &lookup,
    .ftp_stat_name = net->ftp_typed_walk ? name : NULL,
  };
  int rc = listing_request(&list, NULL);
  return rc ? rc : lookup.found ? 0 : -ENOENT;
}

static int dav_head_validator(bfpilot_net_t *net, const char *path, off_t expected,
                              char etag[NET_ETAG_MAX]) {
  int rc = prepare(net, path, 0);
  if (rc) return rc;
  CURL *easy = net->session;
  SETOPT(CURLOPT_NOBODY, 1L);
  SETOPT(CURLOPT_TIMEOUT_MS, 5000L);
  long status;
  rc = perform(net, &status);
  if (rc == -ENOENT) return -ESTALE;
  if (rc || status != 200) return 0;
  struct curl_header *header = NULL;
  if (curl_easy_header(easy, "ETag", 0, CURLH_HEADER, -1, &header) != CURLHE_OK ||
      header->amount != 1 || !strong_etag(header->value))
    return 0;
  curl_off_t size;
  if (curl_easy_getinfo(easy, CURLINFO_CONTENT_LENGTH_DOWNLOAD_T, &size) != CURLE_OK || size < 0)
    return 0;
  if (size != expected) return -ESTALE;
  strcpy(etag, header->value);
  return 0;
}

int bfpilot_net_source_stat(bfpilot_net_t *net, const char *path, struct stat *st,
                             uint64_t *identity, char etag[BFPILOT_NET_ETAG_MAX]) {
  if (!net || !valid_path(path) || !*path || !st || !identity || !etag)
    return -EINVAL;
  etag[0] = 0;
  int rc;
  if (net->protocol == BFPILOT_NET_WEBDAV) {
    const struct listing list = {.net = net, .path = path, .direct_etag = etag};
    rc = listing_request(&list, st);
    /* Some servers expose a valid strong HTTP tag only on GET and HEAD. */
    if (!rc && S_ISREG(st->st_mode) && !etag[0])
      rc = dav_head_validator(net, path, st->st_size, etag);
  } else {
    rc = bfpilot_net_stat(net, path, st);
  }
  if (rc)
    return rc;
  if (!S_ISREG(st->st_mode))
    return -ESTALE;
  if (!etag[0] && !st->st_mtim.tv_sec)
    return -ENOTSUP;
  *identity = identity_hash(etag, identity_hash("\n", network_scope(net, path)));
  return 0;
}

int bfpilot_net_space(bfpilot_net_t *net, const char *path, uint64_t *used,
                     uint64_t *available) {
  if (!net || !used || !available || !valid_path(path))
    return -EINVAL;
  if (net->protocol != BFPILOT_NET_WEBDAV)
    return -ENOTSUP;
  struct dav_quota quota = {0};
  struct stat st;
  const struct listing list = {
    .net = net, .path = *path ? path : "/", .direct_quota = &quota,
  };
  int rc = listing_request(&list, &st);
  if (rc)
    return rc;
  if (!quota.has_used || !quota.has_available)
    return -ENOTSUP;
  *used = quota.used;
  *available = quota.available;
  return 0;
}

struct range_data {
  struct body output;
  uint64_t first;
  uint64_t last;
  uint64_t total;
  int header_seen;
};

static size_t range_header(char *data, size_t size, size_t count, void *context) {
  if (size && count > SIZE_MAX / size)
    return 0;
  size_t length = size * count;
  struct range_data *range = context;
  if (length >= 5 && !memcmp(data, "HTTP/", 5)) {
    range->header_seen = 0;
    range->output.size = 0;
  } else if (length >= 14 && !strncasecmp(data, "Content-Range:", 14)) {
    if (range->header_seen || length >= 128)
      return 0;
    char line[128];
    memcpy(line, data, length);
    line[length] = 0;
    uint64_t first, last, total;
    int consumed = 0;
    if (sscanf(line + 14, " bytes %" SCNu64 "-%" SCNu64 "/%" SCNu64 " %n",
               &first, &last, &total, &consumed) != 3 ||
        !consumed || line[14 + consumed] || first != range->first ||
        last != range->last || total != range->total)
      return 0;
    range->header_seen = 1;
  }
  return length;
}

ssize_t bfpilot_net_read_guarded(bfpilot_net_t *net, const char *path,
                                 const struct stat *st, const char *etag,
                                 off_t offset, void *buffer, size_t length) {
  if (!net || !st || !buffer || !valid_path(path) || !S_ISREG(st->st_mode) ||
      offset < 0 || st->st_size < 0)
    return -EINVAL;
  if (!length || offset >= st->st_size)
    return 0;
  uint64_t remaining = (uint64_t)(st->st_size - offset);
  if (remaining < length)
    length = (size_t)remaining;
  if (length > NET_READ_MAX)
    length = NET_READ_MAX;
  int rc = prepare(net, path, 0);
  if (rc)
    return rc;
  CURL *easy = net->session;
  struct range_data range = {{buffer, 0, length, 0}, (uint64_t)offset,
                             (uint64_t)offset + length - 1,
                             (uint64_t)st->st_size, 0};
  char span[56];
  snprintf(span, sizeof(span), "%" PRIu64 "-%" PRIu64, range.first, range.last);
  SETOPT(CURLOPT_RANGE, span);
  SETOPT(CURLOPT_WRITEFUNCTION, collect);
  SETOPT(CURLOPT_WRITEDATA, &range.output);
  if (net->protocol == BFPILOT_NET_WEBDAV) {
    SETOPT(CURLOPT_HEADERFUNCTION, range_header);
    SETOPT(CURLOPT_HEADERDATA, &range);
  }
  struct curl_slist *headers = NULL;
  if (etag && *etag) {
    if (net->protocol != BFPILOT_NET_WEBDAV || !strong_etag(etag))
      return -EINVAL;
    char match[sizeof("If-Match: ") + BFPILOT_NET_ETAG_MAX];
    snprintf(match, sizeof(match), "If-Match: %s", etag);
    headers = curl_slist_append(NULL, match);
    if (!headers)
      return -ENOMEM;
    CURLcode configured = curl_easy_setopt(easy, CURLOPT_HTTPHEADER, headers);
    if (configured != CURLE_OK) {
      curl_slist_free_all(headers);
      return configured == CURLE_OUT_OF_MEMORY ? -ENOMEM : -EIO;
    }
  }
  long status = 0;
  net->read_modified = 0;
  rc = perform(net, &status);
  curl_slist_free_all(headers);
  if (!rc && net->protocol == BFPILOT_NET_WEBDAV) {
    struct curl_header *modified = NULL;
    if (curl_easy_header(easy, "Last-Modified", 0, CURLH_HEADER, -1, &modified) == CURLHE_OK &&
        modified->amount == 1) {
      time_t when = curl_getdate(modified->value, NULL);
      if (when > 0)
        net->read_modified = when;
    }
  }
  if (etag && *etag) {
    struct curl_header *actual = NULL;
    if (status == 412 ||
        (curl_easy_header(easy, "ETag", 0, CURLH_HEADER, -1, &actual) == CURLHE_OK &&
         (actual->amount != 1 || strcmp(actual->value, etag))))
      return -ESTALE;
  }
  if (range.output.error)
    return net->protocol == BFPILOT_NET_WEBDAV && status == 200 ? -ENOTSUP :
           range.output.error;
  if (rc)
    return rc;
  if (net->protocol == BFPILOT_NET_WEBDAV && (status != 206 || !range.header_seen))
    return -ENOTSUP;
  if (range.output.size != length)
    return -EIO;
  return (ssize_t)length;
}

struct download_state {
  bfpilot_net_write_t sink;
  void *context;
  int (*cancelled)(void);
  off_t remaining;
  int error;
};
static size_t download_receive(char *data, size_t size, size_t count, void *opaque) {
  struct download_state *download = opaque;
  if (size && count > (uintmax_t)download->remaining / size) {
    download->error = -ESTALE; /* larger than listed: the file changed */
    return 0;
  }
  size_t length = size * count;
  int rc = download->sink(download->context, data, length);
  if (rc) {
    download->error = rc;
    return 0;
  }
  download->remaining -= (off_t)length;
  return length;
}
static int download_progress(void *opaque, curl_off_t download_total, curl_off_t download_now,
                             curl_off_t upload_total, curl_off_t upload_now) {
  (void)download_total;
  (void)download_now;
  (void)upload_total;
  (void)upload_now;
  struct download_state *download = opaque;
  if (!download->cancelled || !download->cancelled()) return 0;
  download->error = -ECANCELED;
  return 1;
}
int bfpilot_net_download(bfpilot_net_t *net, const char *path, const struct stat *expected,
                         bfpilot_net_write_t sink, int (*cancelled)(void), void *context,
                         int *confirmed) {
  if (!net || !expected || !sink || !confirmed || !valid_path(path) || !*path ||
      !S_ISREG(expected->st_mode) || expected->st_size < 0)
    return -EINVAL;
  *confirmed = 0;
  if (cancelled && cancelled()) return -ECANCELED;
  int rc = prepare(net, path, 0);
  if (rc) return rc;
  struct download_state download = {sink, context, cancelled, expected->st_size, 0};
  CURL *easy = net->session;
  SETOPT(CURLOPT_BUFFERSIZE, 256L * 1024L);
  SETOPT(CURLOPT_WRITEFUNCTION, download_receive);
  SETOPT(CURLOPT_WRITEDATA, &download);
  SETOPT(CURLOPT_NOPROGRESS, 0L);
  SETOPT(CURLOPT_XFERINFOFUNCTION, download_progress);
  SETOPT(CURLOPT_XFERINFODATA, &download);
  SETOPT(CURLOPT_TIMEOUT_MS, 0L);
  SETOPT(CURLOPT_LOW_SPEED_LIMIT, 1024L);
  SETOPT(CURLOPT_LOW_SPEED_TIME, 45L);
  long status;
  rc = perform(net, &status);
  /* The text of a server error is not a changed file. */
  if (net->protocol == BFPILOT_NET_WEBDAV && status >= 400 && download.error != -ECANCELED)
    return rc ? rc : -EIO;
  if (download.error) return download.error;
  if (rc) return rc;
  if (download.remaining) return -ESTALE; /* shorter than listed */
  if (net->protocol == BFPILOT_NET_WEBDAV) {
    if (status != 200) return -EIO;
    struct curl_header *modified = NULL;
    if (curl_easy_header(easy, "Last-Modified", 0, CURLH_HEADER, -1, &modified) == CURLHE_OK &&
        modified->amount == 1) {
      time_t when = curl_getdate(modified->value, NULL);
      *confirmed = when > 0 && when == expected->st_mtim.tv_sec;
    }
  } else if (status < 200 || status >= 300) {
    return -EIO;
  }
  return 0;
}

time_t bfpilot_net_read_modified(const bfpilot_net_t *net) {
  return net ? net->read_modified : 0;
}

ssize_t bfpilot_net_read(bfpilot_net_t *net, const char *path,
                         const struct stat *st, off_t offset, void *buffer,
                         size_t length) {
  return bfpilot_net_read_guarded(net, path, st, NULL, offset, buffer, length);
}

static int child_path(const char *path) {
  return valid_path(path) && path[0] && strcmp(path, "/");
}

struct ftp_readback {
  off_t remaining;
  bfpilot_net_sink_t sink;
  int (*cancelled)(void);
  void *context;
  int error;
};

static size_t ftp_readback_receive(char *data, size_t size, size_t count, void *opaque) {
  struct ftp_readback *readback = opaque;
  if (size && count > (uintmax_t)readback->remaining / size) {
    readback->error = -ESTALE;
    return 0;
  }
  size_t length = size * count;
  readback->sink(readback->context, data, length);
  readback->remaining -= (off_t)length;
  return length;
}

static int ftp_readback_progress(void *opaque, curl_off_t download_total,
                                 curl_off_t download_now, curl_off_t upload_total,
                                 curl_off_t upload_now) {
  (void)download_total;
  (void)download_now;
  (void)upload_total;
  (void)upload_now;
  struct ftp_readback *readback = opaque;
  if (!readback->cancelled || !readback->cancelled()) return 0;
  readback->error = -ECANCELED;
  return 1;
}

int bfpilot_net_ftp_readback(bfpilot_net_t *net, const char *path, off_t length,
                             bfpilot_net_sink_t sink, int (*cancelled)(void), void *context) {
  if (!bfpilot_net_is_ftp(net) || !child_path(path) || length < 0 || !sink)
    return -EINVAL;
  if (cancelled && cancelled()) return -ECANCELED;
  int rc = prepare(net, path, 0);
  if (rc) return rc;
  struct ftp_readback readback = {length, sink, cancelled, context, 0};
  CURL *easy = net->session;
  SETOPT(CURLOPT_WRITEFUNCTION, ftp_readback_receive);
  SETOPT(CURLOPT_WRITEDATA, &readback);
  SETOPT(CURLOPT_NOPROGRESS, 0L);
  SETOPT(CURLOPT_XFERINFOFUNCTION, ftp_readback_progress);
  SETOPT(CURLOPT_XFERINFODATA, &readback);
  SETOPT(CURLOPT_TIMEOUT_MS, 0L);
  SETOPT(CURLOPT_LOW_SPEED_LIMIT, 1024L);
  SETOPT(CURLOPT_LOW_SPEED_TIME, 45L);
  long status;
  rc = perform(net, &status);
  if (readback.error) return readback.error;
  if (rc) return rc;
  if (readback.remaining || status < 200 || status >= 300) return -EIO;
  return 0;
}

static size_t discard_response(char *data, size_t size, size_t count, void *unused) {
  (void)data;
  (void)unused;
  return size * count;
}

static int net_mutation_request_at(bfpilot_net_t *net, const char *path, int collection,
                                   const char *method, struct curl_slist *headers) {
  int ftp = net->protocol == BFPILOT_NET_FTP;
  int rc = prepare(net, ftp ? "/" : path, ftp || collection);
  if (rc)
    return rc;
  CURL *easy = net->session;
  if (ftp) {
    SETOPT(CURLOPT_QUOTE, headers);
    SETOPT(CURLOPT_NOBODY, 1L);
  } else {
    SETOPT(CURLOPT_CUSTOMREQUEST, method);
    SETOPT(CURLOPT_HTTPHEADER, headers);
  }
  SETOPT(CURLOPT_WRITEFUNCTION, discard_response);
  long status;
  rc = perform(net, &status);
  if (ftp)
    return rc ? rc : status >= 200 && status < 300 ? 0 : -EIO;

  if (status == 412)
    return -EEXIST;
  if (status == 423)
    return -EBUSY;
  if (status == 507)
    return -ENOSPC;
  if (rc)
    return rc;
  if (!strcmp(method, "MKCOL") || !strcmp(method, "COPY"))
    return status == 201 ? 0 : -EIO;
  /* A WebDAV multi-status response can describe partial mutation. */
  return status == 200 || status == 201 || status == 204 ? 0 : -EIO;
}

static int net_mutation_request(bfpilot_net_t *net, const char *path,
                                const char *method, struct curl_slist *headers) {
  return net_mutation_request_at(net, path, 0, method, headers);
}

static int ftp_path_command(struct curl_slist **commands, const char *verb,
                            const char *resource) {
  char command[NET_PATH_MAX + 8];
  int n = snprintf(command, sizeof(command), "%s %s", verb, resource);
  if (n < 0 || (size_t)n >= sizeof(command))
    return -ENAMETOOLONG;
  return append_header(commands, command);
}

static int ftp_command(bfpilot_net_t *net, struct curl_slist **commands,
                       const char *verb, const char *path) {
  char resource[NET_PATH_MAX];
  int rc = resource_path(net, path, resource);
  return rc ? rc : ftp_path_command(commands, verb, resource);
}

/* FTP URLs resolve relative to the login directory, while absolute commands
 * must name the same location even if the control connection changed CWD. */
static int ftp_login_resource(bfpilot_net_t *net, const char *path,
                              char out[NET_PATH_MAX]) {
  char resource[NET_PATH_MAX];
  int rc = resource_path(net, path, resource);
  if (rc)
    return rc;
  char *login = NULL;
  if (curl_easy_getinfo(net->session, CURLINFO_FTP_ENTRY_PATH, &login) != CURLE_OK ||
      !login || login[0] != '/' || !valid_path(login))
    return -ENOTSUP;
  size_t prefix = strlen(login);
  if (login[prefix - 1] == '/') prefix--;
  int n = snprintf(out, NET_PATH_MAX, "%.*s%s", (int)prefix, login, resource);
  return n >= 0 && n < NET_PATH_MAX ? 0 : -ENAMETOOLONG;
}

int bfpilot_net_mkdir(bfpilot_net_t *net, const char *path) {
  if (!net || !child_path(path))
    return -EINVAL;
  struct curl_slist *commands = NULL;
  int rc = 0;
  if (net->protocol == BFPILOT_NET_FTP) {
    char resource[NET_PATH_MAX];
    struct stat st;
    rc = bfpilot_net_stat(net, path, &st);
    if (rc != -ENOENT) return rc ? rc : -EEXIST;
    rc = ftp_login_resource(net, path, resource);
    if (!rc) rc = ftp_path_command(&commands, "MKD", resource);
  }
  if (!rc)
    rc = net_mutation_request(net, path, "MKCOL", commands);
  curl_slist_free_all(commands);
  return rc;
}

int bfpilot_net_dav_unlink_version(bfpilot_net_t *net, const char *path,
                                   const char *etag) {
  if (!bfpilot_net_can_create_file(net) || !child_path(path) || !etag ||
      !strong_etag(etag))
    return -EINVAL;
  char match[sizeof("If-Match: ") + NET_ETAG_MAX];
  snprintf(match, sizeof(match), "If-Match: %s", etag);
  struct curl_slist *headers = NULL;
  int rc = append_header(&headers, match);
  if (!rc)
    rc = net_mutation_request(net, path, "DELETE", headers);
  curl_slist_free_all(headers);
  return rc == -EEXIST ? -ESTALE : rc;
}

int bfpilot_net_unlink(bfpilot_net_t *net, const char *path) {
  if (!net || !child_path(path))
    return -EINVAL;
  if (net->protocol == BFPILOT_NET_WEBDAV) {
    struct stat st;
    char etag[NET_ETAG_MAX] = "";
    const struct listing list = {.net = net, .path = path, .direct_etag = etag};
    int rc = listing_request(&list, &st);
    if (rc)
      return rc;
    if (!S_ISREG(st.st_mode))
      return -EISDIR;
    if (!etag[0]) {
      rc = dav_head_validator(net, path, st.st_size, etag);
      if (rc)
        return rc;
    }
    if (!etag[0])
      return -ENOTSUP;
    return bfpilot_net_dav_unlink_version(net, path, etag);
  }
  if (!net->ftp_typed_walk) {
    struct stat st;
    int rc = bfpilot_net_stat(net, path, &st);
    if (rc) return rc;
    if (!S_ISREG(st.st_mode)) return -EISDIR;
  }
  return bfpilot_net_ftp_delete_entry(net, path, 0);
}

int bfpilot_net_ftp_check_tree_path(bfpilot_net_t *net, const char *path,
                                      int (*cancelled)(void)) {
  if (!net || net->protocol != BFPILOT_NET_FTP) return -ENOTSUP;
  if (!valid_path(path)) return -EINVAL;
  net->ftp_typed_walk = 1;
  if (!*path || !strcmp(path, "/")) return cancelled && cancelled() ? -ECANCELED : 0;
  char parent[NET_PATH_MAX];
  strcpy(parent, path);
  size_t length = strlen(parent);
  if (parent[length - 1] == '/') parent[length - 1] = 0;
  for (char *end = parent + 1; ; ++end) {
    if (*end && *end != '/') continue;
    if (cancelled && cancelled()) return -ECANCELED;
    char saved = *end;
    *end = 0;
    struct stat st;
    int rc = bfpilot_net_stat(net, parent, &st);
    if (rc) return rc == -EEXIST ? -ENOENT : rc;
    if (!S_ISDIR(st.st_mode)) return -ENOTDIR;
    if (!saved) return 0;
    *end = saved;
  }
}

int bfpilot_net_ftp_delete_entry(bfpilot_net_t *net, const char *path, int directory) {
  if (!net || net->protocol != BFPILOT_NET_FTP || (directory && !net->ftp_typed_walk))
    return -ENOTSUP;
  if (!child_path(path) || path[strlen(path) - 1] == '/') return -EINVAL;
  char resource[NET_PATH_MAX];
  int rc = ftp_login_resource(net, path, resource);
  struct curl_slist *commands = NULL;
  if (!rc) rc = ftp_path_command(&commands, directory ? "RMD" : "DELE", resource);
  if (!rc) rc = net_mutation_request(net, path, "DELETE", commands);
  curl_slist_free_all(commands);
  return rc == -ETIMEDOUT || rc == -EIO ? -EINPROGRESS : rc;
}

static int dav_holder_path(const char *path) {
  if (!child_path(path)) return 0;
  const char *name = strrchr(path, '/');
  if (!name) return 0;
  ++name;
  size_t prefix_size = sizeof(BFPILOT_COLLECTION_STAGE_PREFIX) - 1;
  if (strncmp(name, BFPILOT_COLLECTION_STAGE_PREFIX, prefix_size)) return 0;
  const char *nonce = name + prefix_size;
  return strlen(nonce) == 2 * BFPILOT_COLLECTION_STAGE_NONCE_BYTES &&
         strspn(nonce, "0123456789abcdef") == 2 * BFPILOT_COLLECTION_STAGE_NONCE_BYTES;
}

int bfpilot_net_remove_staged_collection(bfpilot_net_t *net, const char *path) {
  if (!bfpilot_net_can_create_file(net) || !child_path(path)) return -ENOTSUP;
  if (!dav_holder_path(path)) return -EPERM;
  struct stat st;
  int rc = bfpilot_net_stat(net, path, &st);
  if (rc || !S_ISDIR(st.st_mode))
    return rc ? rc : -ENOTDIR;
  return net_mutation_request(net, path, "DELETE", NULL);
}

enum dav_lock_field {
  DAV_LOCK_OTHER, DAV_LOCK_PROP, DAV_LOCK_DISCOVERY, DAV_LOCK_ACTIVE, DAV_LOCK_SCOPE, DAV_LOCK_TYPE,
  DAV_LOCK_TOKEN, DAV_LOCK_EXCLUSIVE, DAV_LOCK_WRITE, DAV_LOCK_DEPTH, DAV_LOCK_TIMEOUT, DAV_LOCK_HREF
};

static enum dav_lock_field dav_lock_field(enum dav_lock_field parent, const char *name) {
  const char *colon = strchr(name, ':');
  if (colon) name = colon + 1;
  static const struct {
    enum dav_lock_field parent, field;
    const char *name;
  } tags[] = {
    {DAV_LOCK_OTHER, DAV_LOCK_PROP, "prop"}, {DAV_LOCK_PROP, DAV_LOCK_DISCOVERY, "lockdiscovery"},
    {DAV_LOCK_DISCOVERY, DAV_LOCK_ACTIVE, "activelock"}, {DAV_LOCK_ACTIVE, DAV_LOCK_SCOPE, "lockscope"},
    {DAV_LOCK_ACTIVE, DAV_LOCK_TYPE, "locktype"}, {DAV_LOCK_ACTIVE, DAV_LOCK_TOKEN, "locktoken"},
    {DAV_LOCK_SCOPE, DAV_LOCK_EXCLUSIVE, "exclusive"}, {DAV_LOCK_TYPE, DAV_LOCK_WRITE, "write"},
    {DAV_LOCK_ACTIVE, DAV_LOCK_DEPTH, "depth"}, {DAV_LOCK_ACTIVE, DAV_LOCK_TIMEOUT, "timeout"},
    {DAV_LOCK_TOKEN, DAV_LOCK_HREF, "href"},
  };
  for (size_t i = 0; i < sizeof(tags) / sizeof(tags[0]); ++i)
    if (tags[i].parent == parent && !strcmp(tags[i].name, name)) return tags[i].field;
  return DAV_LOCK_OTHER;
}

static int dav_lock_token_valid(const char *value) {
  size_t length = strlen(value);
  if (length < 4 || length >= sizeof(((bfpilot_dav_lock_t *)0)->token) ||
      value[0] != '<' || value[length - 1] != '>' || !strchr(value + 1, ':'))
    return 0;
  for (size_t i = 1; i + 1 < length; ++i) {
    unsigned char ch = (unsigned char)value[i];
    if (ch < 0x21 || ch > 0x7e || strchr("<>()\"\\", ch)) return 0;
  }
  return 1;
}

static int dav_lock_response(const struct body *response, const char *lock_token, uint64_t *seconds) {
  char xml_stack[2048], text[256];
  enum dav_lock_field stack[24] = {DAV_LOCK_OTHER};
  unsigned seen = 0;
  size_t depth = 0, length = 0;
  yxml_t parser;
  yxml_init(&parser, xml_stack, sizeof(xml_stack));
  for (size_t i = 0; i < response->size; ++i) {
    yxml_ret_t event = yxml_parse(&parser, (unsigned char)response->bytes[i]);
    if (event < 0) return -EPROTO;
    if (event == YXML_ELEMSTART) {
      if (depth + 1 >= sizeof(stack) / sizeof(stack[0]) || stack[depth] >= DAV_LOCK_DEPTH)
        return -EPROTO;
      enum dav_lock_field field = depth && stack[depth] == DAV_LOCK_OTHER ? DAV_LOCK_OTHER :
                                  dav_lock_field(stack[depth], parser.elem);
      stack[++depth] = field;
      if (field != DAV_LOCK_OTHER) {
        if (seen & (1U << field)) return -EPROTO;
        seen |= 1U << field;
      }
      if (field >= DAV_LOCK_DEPTH) length = 0;
    } else if (event == YXML_CONTENT && stack[depth] >= DAV_LOCK_DEPTH) {
      size_t added = strlen(parser.data);
      if (added >= sizeof(text) - length) return -EPROTO;
      memcpy(text + length, parser.data, added);
      length += added;
    } else if (event == YXML_ELEMEND) {
      if (!depth) return -EPROTO;
      enum dav_lock_field field = stack[depth--];
      if (field < DAV_LOCK_DEPTH) continue;
      text[length] = 0;
      char *value = text + strspn(text, " \n\r\t");
      length = strlen(value);
      while (length && strchr(" \n\r\t", value[length - 1])) value[--length] = 0;
      if (field == DAV_LOCK_DEPTH && strcasecmp(value, "infinity")) return -ENOTSUP;
      if (field == DAV_LOCK_TIMEOUT && (strncasecmp(value, "Second-", 7) ||
          decimal(value + 7, UINT32_MAX, seconds) || !*seconds)) return -ENOTSUP;
      if (field == DAV_LOCK_HREF &&
          (strlen(lock_token) != length + 2 || memcmp(lock_token + 1, value, length))) return -EPROTO;
    }
  }
  unsigned required = (1U << DAV_LOCK_EXCLUSIVE) | (1U << DAV_LOCK_WRITE) | (1U << DAV_LOCK_DEPTH) |
                      (1U << DAV_LOCK_TIMEOUT) | (1U << DAV_LOCK_HREF);
  return yxml_eof(&parser) == YXML_OK && (seen & required) == required ? 0 : -EPROTO;
}

static int64_t dav_lock_clock(void) {
  struct timespec now;
  return clock_gettime(CLOCK_MONOTONIC, &now) == 0 ?
           (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000 : -1;
}

static int dav_lock_request(bfpilot_net_t *net, bfpilot_dav_lock_t *lock, int refresh) {
  static const char xml[] = "<D:lockinfo xmlns:D=\"DAV:\"><D:lockscope><D:exclusive/>"
                            "</D:lockscope><D:locktype><D:write/></D:locktype></D:lockinfo>";
  int64_t started = dav_lock_clock();
  if (started < 0) return -EIO;
  int rc = prepare(net, lock->path, 1);
  if (rc) return rc;
  CURL *easy = net->session;
  char bytes[8192];
  struct body body = {.bytes = bytes, .limit = sizeof(bytes)};
  SETOPT(CURLOPT_CUSTOMREQUEST, "LOCK");
  SETOPT(CURLOPT_WRITEFUNCTION, collect);
  SETOPT(CURLOPT_WRITEDATA, &body);
  if (!refresh) {
    SETOPT(CURLOPT_POSTFIELDS, xml);
    SETOPT(CURLOPT_POSTFIELDSIZE, (long)(sizeof(xml) - 1));
  }
  struct curl_slist *headers = NULL;
  rc = append_header(&headers, "Timeout: Second-600");
  if (!rc && refresh) {
    char condition[sizeof(lock->token) + sizeof("If: ()")];
    snprintf(condition, sizeof(condition), "If: (%s)", lock->token);
    rc = append_header(&headers, condition);
  } else if (!rc) {
    rc = append_header(&headers, "Depth: infinity");
    if (!rc) rc = append_header(&headers, "Content-Type: application/xml; charset=utf-8");
  }
  long status = 0;
  if (!rc) {
    if (curl_easy_setopt(easy, CURLOPT_HTTPHEADER, headers) != CURLE_OK) rc = -EIO;
    else rc = perform(net, &status);
  }
  curl_slist_free_all(headers);
  if (status == 412 || status == 423) return refresh ? -ESTALE : -EBUSY;
  if (status != 200) return rc ? rc : -EPROTO;
  struct curl_header *header = NULL;
  if (!refresh) {
    if (curl_easy_header(easy, "Lock-Token", 0, CURLH_HEADER, -1, &header) != CURLHE_OK ||
        header->amount != 1 || !dav_lock_token_valid(header->value)) return -EPROTO;
    strcpy(lock->token, header->value);
  }
  if (rc || body.error) return body.error ? body.error : rc;
  uint64_t seconds = 0;
  rc = dav_lock_response(&body, lock->token, &seconds);
  if (rc) return rc;
  uint64_t interval = seconds > 600 ? 300000 : seconds * 500;
  lock->refresh_at = started + (int64_t)interval;
  return 0;
}

int bfpilot_net_dav_lock_holder(bfpilot_net_t *net, const char *path, bfpilot_dav_lock_t *lock) {
  if (!bfpilot_net_can_create_file(net) || !dav_holder_path(path) || !lock) return -EINVAL;
  memset(lock, 0, sizeof(*lock));
  strcpy(lock->path, path);
  return dav_lock_request(net, lock, 0);
}

static int dav_lock_refresh(bfpilot_net_t *net, bfpilot_dav_lock_t *lock) {
  if (!lock || !lock->refresh_at || !dav_lock_token_valid(lock->token)) return -EINVAL;
  int64_t now = dav_lock_clock();
  if (now < 0) return -EIO;
  return now < lock->refresh_at ? 0 : dav_lock_request(net, lock, 1);
}

static int dav_condition(struct curl_slist **headers, bfpilot_net_t *net,
                         const char *path, int directory, const char *parent,
                         const bfpilot_dav_lock_t *lock) {
  char resource[NET_URL_MAX], parent_url[NET_URL_MAX];
  char header[2 * NET_URL_MAX + 2 * sizeof(lock->token) + 32];
  int rc = resource_url(net, path, directory, resource);
  if (!rc && parent) rc = resource_url(net, parent, 1, parent_url);
  if (rc) return rc;
  if (parent)
    snprintf(header, sizeof(header), "If: <%s> (%s) <%s> (%s)", resource, lock->token, parent_url, lock->token);
  else
    snprintf(header, sizeof(header), "If: <%s> (%s)", resource, lock->token);
  return append_header(headers, header);
}

static int dav_member_of(const char *path, const char *holder) {
  size_t length = strlen(holder);
  return !strncmp(path, holder, length) && path[length] == '/';
}

int bfpilot_net_dav_stage_locked(bfpilot_net_t *net, const char *from, const char *to,
                                bfpilot_dav_lock_t *lock) {
  if (!bfpilot_net_can_create_file(net) || !child_path(from) || !child_path(to) || !lock ||
      !dav_member_of(to, lock->path) || dav_member_of(from, lock->path) || !strcmp(from, lock->path))
    return -EINVAL;
  int rc = dav_lock_refresh(net, lock);
  if (rc) return rc;
  char destination[sizeof("Destination: ") - 1 + NET_URL_MAX] = "Destination: ";
  rc = resource_url(net, to, 1, destination + sizeof("Destination: ") - 1);
  struct curl_slist *headers = NULL;
  if (!rc) rc = append_header(&headers, destination);
  if (!rc) rc = append_header(&headers, "Overwrite: F");
  if (!rc) rc = dav_condition(&headers, net, lock->path, 1, NULL, lock);
  if (!rc) rc = net_mutation_request_at(net, from, 1, "MOVE", headers);
  curl_slist_free_all(headers);
  return rc;
}

int bfpilot_net_dav_remove_locked(bfpilot_net_t *net, const char *path, int directory,
                                 bfpilot_dav_lock_t *lock) {
  if (!bfpilot_net_can_create_file(net) || !child_path(path) || !lock ||
      (!dav_member_of(path, lock->path) && strcmp(path, lock->path))) return -EINVAL;
  int rc = dav_lock_refresh(net, lock);
  if (rc) return rc;
  char parent[NET_PATH_MAX];
  int holder = !strcmp(path, lock->path);
  if (!holder) {
    strcpy(parent, path);
    *strrchr(parent, '/') = 0;
  }
  struct curl_slist *headers = NULL;
  rc = dav_condition(&headers, net, path, directory, holder ? NULL : parent, lock);
  if (!rc) rc = net_mutation_request_at(net, path, directory, "DELETE", headers);
  curl_slist_free_all(headers);
  if (!rc && holder) {
    struct stat still_present;
    rc = bfpilot_net_stat(net, path, &still_present);
    if (rc == -ENOENT) {
      lock->token[0] = 0;
      return 0;
    }
    if (!rc) rc = -EINPROGRESS;
  }
  return rc == -EEXIST ? -ESTALE : rc;
}

int bfpilot_net_dav_unlock_holder(bfpilot_net_t *net, bfpilot_dav_lock_t *lock) {
  if (!bfpilot_net_can_create_file(net) || !lock || !dav_holder_path(lock->path) ||
      !dav_lock_token_valid(lock->token)) return -EINVAL;
  char token_header[sizeof(lock->token) + sizeof("Lock-Token: ")];
  snprintf(token_header, sizeof(token_header), "Lock-Token: %s", lock->token);
  struct curl_slist *headers = NULL;
  int rc = append_header(&headers, token_header);
  if (!rc) rc = net_mutation_request_at(net, lock->path, 1, "UNLOCK", headers);
  curl_slist_free_all(headers);
  if (!rc) lock->token[0] = 0;
  return rc;
}

static int net_rename(bfpilot_net_t *net, const char *from, const char *to,
                      int replace, const char *etag) {
  if (!net || !child_path(from) || !child_path(to) || !strcmp(from, to))
    return -EINVAL;
  struct curl_slist *headers = NULL;
  int rc;
  if (net->protocol == BFPILOT_NET_FTP) {
    /* FTP has no interoperable atomic no-replace condition for RNTO. */
    if (!replace)
      return -ENOTSUP;
    rc = ftp_command(net, &headers, "RNFR", from);
    if (!rc)
      rc = ftp_command(net, &headers, "RNTO", to);
  } else {
    char destination[sizeof("Destination: ") - 1 + NET_URL_MAX] = "Destination: ";
    rc = resource_url(net, to, 0, destination + sizeof("Destination: ") - 1);
    if (!rc)
      rc = append_header(&headers, destination);
    if (!rc)
      rc = append_header(&headers, replace ? "Overwrite: T" : "Overwrite: F");
    if (!rc && etag) {
      char match[sizeof("If-Match: ") + NET_ETAG_MAX];
      snprintf(match, sizeof(match), "If-Match: %s", etag);
      rc = append_header(&headers, match);
    }
  }
  if (!rc)
    rc = net_mutation_request(net, from, "MOVE", headers);
  curl_slist_free_all(headers);
  return rc;
}

int bfpilot_net_rename(bfpilot_net_t *net, const char *from, const char *to,
                       int replace) {
  return net_rename(net, from, to, replace, NULL);
}

static int ftp_rename_checked_paths(bfpilot_net_t *net, const char *from, const char *to,
                                    int destination_exists) {
  char old_path[NET_PATH_MAX], new_path[NET_PATH_MAX];
  int rc = ftp_login_resource(net, from, old_path);
  if (!rc) rc = ftp_login_resource(net, to, new_path);
  if (rc)
    return rc;

  struct curl_slist *commands = NULL;
  rc = ftp_path_command(&commands, "RNFR", old_path);
  if (!rc) rc = ftp_path_command(&commands, "RNTO", new_path);
  if (!rc) rc = net_mutation_request(net, from, "MOVE", commands);
  curl_slist_free_all(commands);
  if (rc == -ENOENT && destination_exists) return -EEXIST;
  return rc == -EIO || rc == -ETIMEDOUT ? -EINPROGRESS : rc;
}

int bfpilot_net_ftp_rename_approved(bfpilot_net_t *net, const char *from, const char *to,
                                     int overwrite, int (*cancelled)(void)) {
  if (!net || net->protocol != BFPILOT_NET_FTP)
    return -ENOTSUP;
  if (!child_path(from) || !child_path(to) || !strcmp(from, to))
    return -EINVAL;
  struct stat source;
  int rc = bfpilot_net_stat(net, from, &source);
  if (rc) return rc;
  if (!S_ISREG(source.st_mode) && !S_ISDIR(source.st_mode)) return -EPERM;
  struct stat destination;
  rc = bfpilot_net_stat(net, to, &destination);
  if (rc && rc != -ENOENT) return rc;
  if (!rc && (!overwrite || !S_ISREG(source.st_mode) || !S_ISREG(destination.st_mode)))
    return -EEXIST;
  if (cancelled && cancelled()) return -ECANCELED;
  return ftp_rename_checked_paths(net, from, to, rc == 0);
}

int bfpilot_net_dav_move_version(bfpilot_net_t *net, const char *from, const char *to,
                                 const char *etag) {
  if (!bfpilot_net_can_create_file(net) || !etag || !strong_etag(etag))
    return -ENOTSUP;
  return net_rename(net, from, to, 0, etag);
}

int bfpilot_net_dav_copy_file(bfpilot_net_t *source, const char *from, const char *etag,
                               bfpilot_net_t *destination, const char *to) {
  if (!bfpilot_net_can_create_file(source) || !bfpilot_net_can_create_file(destination) ||
      !etag || !strong_etag(etag) || strcmp(source->origin, destination->origin) ||
      strcmp(source->base, destination->base) || strcmp(source->user, destination->user) ||
      strcmp(source->password, destination->password))
    return -ENOTSUP;
  if (!child_path(from) || !child_path(to) || !strcmp(from, to))
    return -EINVAL;

  char target[sizeof("Destination: ") - 1 + NET_URL_MAX] = "Destination: ";
  char match[sizeof("If-Match: ") + NET_ETAG_MAX];
  snprintf(match, sizeof(match), "If-Match: %s", etag);
  struct curl_slist *headers = NULL;
  int rc = resource_url(destination, to, 0, target + sizeof("Destination: ") - 1);
  if (!rc) rc = append_header(&headers, target);
  if (!rc) rc = append_header(&headers, "Overwrite: F");
  if (!rc) rc = append_header(&headers, match);
  if (!rc) rc = net_mutation_request(source, from, "COPY", headers);
  curl_slist_free_all(headers);
  /* A timeout or partial status may mean the server wrote to the stage. */
  return rc == -ETIMEDOUT || rc == -EIO ? -EINPROGRESS : rc;
}

#ifdef CURL_BFPILOT_FTP_STOU
struct ftp_unique_name {
  char directory[NET_PATH_MAX];
  char name[256];
  int reply_seen;
  int invalid;
};

static int ftp_stou_reply(CURL *easy, curl_infotype kind, char *bytes,
                          size_t length, void *context) {
  (void)easy;
  struct ftp_unique_name *receipt = context;
  if (kind != CURLINFO_HEADER_IN || length < 4 ||
      (memcmp(bytes, "125 ", 4) && memcmp(bytes, "150 ", 4)))
    return 0;
  if (receipt->reply_seen++ || length < 13 || length >= NET_PATH_MAX + 12 ||
      memcmp(bytes + 4, "FILE: ", 6) ||
      memcmp(bytes + length - 2, "\r\n", 2) ||
      memchr(bytes + 10, 0, length - 12)) {
    receipt->invalid = 1;
    return 0;
  }
  char path[NET_PATH_MAX];
  memcpy(path, bytes + 10, length - 12);
  path[length - 12] = 0;
  const char *name = path;
  if (path[0] == '/') {
    size_t prefix = strlen(receipt->directory);
    if (strncmp(path, receipt->directory, prefix) || path[prefix] != '/') {
      receipt->invalid = 1;
      return 0;
    }
    name = path + prefix + 1;
  }
  if (!valid_name(name)) receipt->invalid = 1;
  else strcpy(receipt->name, name);
  return 0;
}
#endif

struct upload_source {
  bfpilot_net_source_t read;
  int (*cancelled)(void *);
  void *context;
  off_t remaining;
  int error;
#ifdef CURL_BFPILOT_FTP_STOU
  struct ftp_unique_name *unique;
#endif
};

static size_t upload_read(char *buffer, size_t size, size_t count, void *context) {
  struct upload_source *source = context;
#ifdef CURL_BFPILOT_FTP_STOU
  if (source->unique && (source->unique->invalid || !source->unique->name[0])) {
    source->error = -EPROTO;
    return CURL_READFUNC_ABORT;
  }
#endif
  size_t length = size * count;
  if ((uintmax_t)length > (uintmax_t)source->remaining)
    length = (size_t)source->remaining;
  if (!length)
    return 0;
  ssize_t received = source->read(buffer, length, source->context);
  if (received <= 0 || (size_t)received > length) {
    source->error = received < 0 ? (int)received : -EIO;
    return CURL_READFUNC_ABORT;
  }
  source->remaining -= (off_t)received;
  return (size_t)received;
}

static int upload_progress(void *context, curl_off_t download_total,
                           curl_off_t download_now, curl_off_t upload_total,
                           curl_off_t upload_now) {
  (void)download_total;
  (void)download_now;
  (void)upload_total;
  (void)upload_now;
  struct upload_source *source = context;
  if (!source->cancelled || !source->cancelled(source->context))
    return 0;
  source->error = -ECANCELED;
  return 1;
}

/* An upload reads its source once, so it cannot be sent again after the server
 * asks for the login. Learn the scheme from the folder first: with one known
 * scheme curl sends Basic at once and starts Digest with an empty request. A
 * server that lets everyone read has not asked yet, so wait for its answer. */
static int store_login(bfpilot_net_t *net, const char *path, struct curl_slist **headers) {
  if (net->protocol != BFPILOT_NET_WEBDAV || !net->user[0])
    return 0;
  if (!net->login) {
    char parent[NET_PATH_MAX];
    struct stat folder;
    strcpy(parent, path);
    *strrchr(parent, '/') = 0;
    int rc = bfpilot_net_stat(net, parent, &folder);
    if (rc == -EACCES || rc == -ETIMEDOUT)
      return rc;
  }
  return net->login ? 0 : append_header(headers, "Expect: 100-continue");
}

static int store_request(bfpilot_net_t *net, const char *path, off_t length,
                         struct upload_source *source, struct curl_slist *headers) {
  int rc = prepare(net, path, 0);
  if (rc)
    return rc;
  CURL *easy = net->session;
  SETOPT(CURLOPT_UPLOAD, 1L);
  SETOPT(CURLOPT_INFILESIZE_LARGE, (curl_off_t)length);
  /* Each relay callback can require another FTP data connection for RETR. */
  const long relay_buffer = 1024L * 1024L;
  if (net->ftp_relay && length >= relay_buffer)
    SETOPT(CURLOPT_UPLOAD_BUFFERSIZE, relay_buffer);
  SETOPT(CURLOPT_READFUNCTION, upload_read);
  SETOPT(CURLOPT_READDATA, source);
  SETOPT(CURLOPT_WRITEFUNCTION, discard_response);
  SETOPT(CURLOPT_NOPROGRESS, 0L);
  SETOPT(CURLOPT_XFERINFOFUNCTION, upload_progress);
  SETOPT(CURLOPT_XFERINFODATA, source);
  SETOPT(CURLOPT_TIMEOUT_MS, 0L);
  SETOPT(CURLOPT_LOW_SPEED_LIMIT, 1024L);
  SETOPT(CURLOPT_LOW_SPEED_TIME, 45L);
  if (net->protocol == BFPILOT_NET_WEBDAV)
    SETOPT(CURLOPT_HTTPHEADER, headers);
#ifdef CURL_BFPILOT_FTP_STOU
  if (source->unique) {
    CURLcode configured = curl_bfpilot_ftp_stou(easy);
    if (configured != CURLE_OK)
      return configured == CURLE_OUT_OF_MEMORY ? -ENOMEM : -EIO;
    SETOPT(CURLOPT_VERBOSE, 1L);
    SETOPT(CURLOPT_DEBUGFUNCTION, ftp_stou_reply);
    SETOPT(CURLOPT_DEBUGDATA, source->unique);
  }
#endif
  long status;
  rc = perform(net, &status);
#ifdef CURL_BFPILOT_FTP_STOU
  if (source->unique) {
    if (status == 500 || status == 501 || status == 502 || status == 504)
      return -ENOTSUP;
    if (source->unique->invalid || (!rc && !source->unique->name[0]))
      return -EPROTO;
  }
#endif
  if (source->error)
    return source->error;
  if (status == 412)
    return -EEXIST;
  if (status == 507)
    return -ENOSPC;
  if (rc && !source->remaining && (rc == -ETIMEDOUT || rc == -EIO))
    return -EINPROGRESS;
  if (rc)
    return rc;
  if (source->remaining)
    return -EIO;
  return net->protocol == BFPILOT_NET_FTP
      ? (status >= 200 && status < 300 ? 0 : -EIO)
      : (status == 200 || status == 201 || status == 204 ? 0 : -EIO);
}

int bfpilot_net_store(bfpilot_net_t *net, const char *path, off_t length,
                      int create_only, bfpilot_net_source_t read,
                      int (*cancelled)(void *), void *context) {
  if (!net || !child_path(path) || length < 0 || !read)
    return -EINVAL;
  if (cancelled && cancelled(context))
    return -ECANCELED;
  struct curl_slist *headers = NULL;
  int rc = 0;
  if (create_only) {
    if (net->protocol == BFPILOT_NET_FTP)
      return -ENOTSUP;
    rc = append_header(&headers, "If-None-Match: *");
  }
  if (!rc)
    rc = store_login(net, path, &headers);
  if (!rc) {
    struct upload_source source = {.read = read, .cancelled = cancelled,
                                   .context = context, .remaining = length};
    rc = store_request(net, path, length, &source, headers);
  }
  curl_slist_free_all(headers);
  return rc;
}

int bfpilot_net_can_store_unique_ftp(void) {
#ifdef CURL_BFPILOT_FTP_STOU
  return 1;
#else
  return 0;
#endif
}

static int ftp_upload_folder(char name[48]) {
  const char prefix[] = "BFpilot-upload-";
  unsigned char bytes[16];
  int rc = bfpilot_random_bytes(bytes, sizeof(bytes));
  if (rc)
    return rc;
  memcpy(name, prefix, sizeof(prefix) - 1);
  for (size_t i = 0; i < sizeof(bytes); i++)
    snprintf(name + sizeof(prefix) - 1 + i * 2, 3, "%02x", bytes[i]);
  return 0;
}

static int ftp_directory_command_request(bfpilot_net_t *net,
                                          struct curl_slist *commands, long expected) {
  int rc = prepare(net, "/", 1);
  if (rc)
    return rc;
  CURL *easy = net->session;
  SETOPT(CURLOPT_NOBODY, 1L);
  SETOPT(CURLOPT_PREQUOTE, commands);
  long status;
  rc = perform(net, &status);
  return rc ? rc : status == expected ? 0 : -EIO;
}

static int ftp_upload_command(bfpilot_net_t *net, const char *verb,
                               const char *absolute_path, long status) {
  struct curl_slist *commands = NULL;
  int rc = ftp_path_command(&commands, verb, absolute_path);
  if (!rc)
    rc = ftp_directory_command_request(net, commands, status);
  curl_slist_free_all(commands);
  return rc;
}

static int ftp_join_child(char *path, size_t capacity, const char *parent,
                           const char *name) {
  size_t length = strlen(parent);
  int n = snprintf(path, capacity, "%s%s%s", parent,
                   length && parent[length - 1] == '/' ? "" : "/", name);
  return n >= 0 && (size_t)n < capacity ? 0 : -ENAMETOOLONG;
}

static int ftp_regular_target(bfpilot_net_t *net, const char *path,
                              int overwrite, int *exists) {
  struct stat st;
  int rc = bfpilot_net_stat(net, path, &st);
  *exists = rc == 0;
  if (rc == -ENOENT) return 0;
  if (rc) return rc;
  return overwrite && S_ISREG(st.st_mode) ? 0 : -EEXIST;
}

static int ftp_store_named(bfpilot_net_t *net, const char *path, off_t length,
                            bfpilot_net_source_t read, int (*cancelled)(void *),
                            int (*remember)(void *, const char *),
                            int (*validate)(bfpilot_net_t *, const char *, void *, int *),
                            int (*ready)(void *), int overwrite,
                            void *context, char *staged, size_t capacity) {
  if (!staged || !capacity) return -EINVAL;
  staged[0] = 0;
  if (!net || net->protocol != BFPILOT_NET_FTP) return -ENOTSUP;
  if (!child_path(path) || length < 0 || !read) return -EINVAL;
  if (cancelled && cancelled(context)) return -ECANCELED;

  struct stat st;
  int destination_exists;
  int rc = ftp_regular_target(net, path, overwrite, &destination_exists);
  if (rc) return rc;

  char name[48], absolute[NET_PATH_MAX], member[NET_PATH_MAX], absolute_member[NET_PATH_MAX];
  size_t parent = (size_t)(strrchr(path, '/') - path);
  rc = ftp_upload_folder(name);
  if (rc) return rc;
  int n = snprintf(staged, capacity, "%.*s/%s", (int)parent, path, name);
  if (n < 0 || (size_t)n >= capacity) rc = -ENAMETOOLONG;
  if (!rc) rc = ftp_login_resource(net, staged, absolute);
  if (!rc) rc = ftp_join_child(member, sizeof(member), staged, "payload");
  if (!rc) rc = ftp_join_child(absolute_member, sizeof(absolute_member), absolute, "payload");
  if (!rc && cancelled && cancelled(context)) rc = -ECANCELED;
  if (!rc && remember) rc = remember(context, staged);
  if (!rc) rc = ftp_upload_command(net, "MKD", absolute, 257);
  if (rc == -EIO || rc == -ETIMEDOUT) return -EINPROGRESS;
  if (rc) { staged[0] = 0; return rc; }

  rc = bfpilot_net_store(net, member, length, 0, read, cancelled, context);
  if (rc == -EINPROGRESS) return rc;
  if (!rc) rc = bfpilot_net_stat(net, member, &st);
  if (!rc && (!S_ISREG(st.st_mode) || st.st_size != length)) rc = -EIO;
  if (!rc && ready) rc = ready(context);
  if (!rc)
    rc = validate ? validate(net, path, context, &destination_exists) :
                    ftp_regular_target(net, path, overwrite, &destination_exists);
  if (!rc && cancelled && cancelled(context)) rc = -ECANCELED;
  if (!rc) rc = ftp_rename_checked_paths(net, member, path, destination_exists);
  if (rc == -EINPROGRESS) return rc;

  if (rc) (void)ftp_upload_command(net, "DELE", absolute_member, 250);
  if (ftp_upload_command(net, "RMD", absolute, 250)) return -EINPROGRESS;
  staged[0] = 0;
  return rc;
}

int bfpilot_net_store_named_ftp(bfpilot_net_t *net, const char *path, off_t length,
                                bfpilot_net_source_t read, int (*cancelled)(void *),
                                int (*remember)(void *, const char *),
                                int (*ready)(void *), int overwrite, void *context,
                                char *staged, size_t capacity) {
  return ftp_store_named(net, path, length, read, cancelled, remember, NULL,
                         ready, overwrite, context, staged, capacity);
}

int bfpilot_net_store_unique_ftp(bfpilot_net_t *net, const char *directory,
                                 off_t length, bfpilot_net_source_t read,
                                 int (*cancelled)(void *), void *context,
                                 char *stored, size_t capacity) {
  if (!stored || !capacity)
    return -EINVAL;
  stored[0] = 0;
  if (!net || !valid_path(directory) || !*directory || length < 0 || !read ||
      capacity < BFPILOT_FTP_STORED_MAX)
    return -EINVAL;
  if (net->protocol != BFPILOT_NET_FTP || !bfpilot_net_can_store_unique_ftp())
    return -ENOTSUP;
#ifndef CURL_BFPILOT_FTP_STOU
  (void)cancelled;
  (void)context;
  return -ENOTSUP;
#else
  if (cancelled && cancelled(context))
    return -ECANCELED;
  char folder[48], stage[NET_PATH_MAX], target[NET_PATH_MAX], resource[NET_PATH_MAX];
  const char placeholder[] = ".bfpilot-ftp-stou";
  struct ftp_unique_name receipt = {0};
  int rc = ftp_upload_folder(folder);
  if (!rc) rc = ftp_join_child(stage, sizeof(stage), directory, folder);
  if (!rc) rc = resource_path(net, stage, resource);
  if (!rc) rc = ftp_join_child(target, sizeof(target), stage, placeholder);
  if (rc)
    return rc;
  struct stat st;
  rc = bfpilot_net_stat(net, stage, &st);
  if (rc != -ENOENT)
    return rc ? rc : -EEXIST;
  /* A curl FTP URL is relative to the login directory. Pin the absolute
   * spelling of the same directory for MKD and error cleanup commands. */
  char *login = NULL;
  if (curl_easy_getinfo(net->session, CURLINFO_FTP_ENTRY_PATH, &login) != CURLE_OK ||
      !login || !*login || !valid_path(login))
    return -ENOTSUP;
  size_t login_size = strlen(login);
  int absolute_length = snprintf(receipt.directory, sizeof(receipt.directory),
      "%.*s%s", (int)(login_size - (login[login_size - 1] == '/')), login, resource);
  if (absolute_length < 0 || (size_t)absolute_length >= sizeof(receipt.directory) ||
      (size_t)absolute_length + 256 >= sizeof(receipt.directory))
    return -ENAMETOOLONG;
  if (cancelled && cancelled(context))
    return -ECANCELED;
  rc = ftp_upload_command(net, "MKD", receipt.directory, 257);
  if (rc) {
    if (rc == -EIO || rc == -ETIMEDOUT) {
      snprintf(stored, capacity, "%s", folder);
      return -EINPROGRESS;
    }
    return rc;
  }
  struct upload_source source = {.read = read, .cancelled = cancelled,
                                 .context = context, .remaining = length, .unique = &receipt};
  rc = store_request(net, target, length, &source, NULL);
  int named = !receipt.invalid && receipt.name[0] &&
              !ftp_join_child(target, sizeof(target), stage, receipt.name);
  if (!rc || rc == -EINPROGRESS) {
    int observed = named ? bfpilot_net_stat(net, target, &st) : -EPROTO;
    if (!observed && S_ISREG(st.st_mode) && st.st_size == length) {
      snprintf(stored, capacity, "%s/%s", folder, receipt.name);
      return rc;
    }
    if (observed != -ENOENT && (observed || !S_ISREG(st.st_mode))) {
      snprintf(stored, capacity, "%s", folder);
      return -EINPROGRESS;
    }
    rc = -EIO;
  }
  if (named && !ftp_join_child(target, sizeof(target), receipt.directory, receipt.name))
    (void)ftp_upload_command(net, "DELE", target, 250);
  if (ftp_upload_command(net, "RMD", receipt.directory, 250)) {
    snprintf(stored, capacity, "%s", folder);
    return -EINPROGRESS;
  }
  return rc;
#endif
}

static void dav_text_version(bfpilot_net_t *net, const char *path,
                             bfpilot_dav_text_version_t *version) {
  memset(version, 0, sizeof(*version));
  struct curl_header *header = NULL;
  if (curl_easy_header(net->session, "ETag", 0, CURLH_HEADER, -1, &header) == CURLHE_OK &&
      header->amount == 1 && strong_etag(header->value)) {
    strcpy(version->etag, header->value);
    version->scope = network_scope(net, path);
  }
}

static int net_text_get_body(bfpilot_net_t *net, const char *path, struct body *body) {
  int rc = prepare(net, path, 0);
  if (rc)
    return rc;
  CURL *easy = net->session;
  SETOPT(CURLOPT_WRITEFUNCTION, collect);
  SETOPT(CURLOPT_WRITEDATA, body);
  long status;
  rc = perform(net, &status);
  if (net->protocol == BFPILOT_NET_FTP)
    return body->error ? body->error : rc ? rc : status == 226 || status == 250 ? 0 : -EPROTO;
  if (rc)
    return body->error && status == 200 ? body->error : rc;
  return status == 200 ? 0 : -EPROTO;
}

int bfpilot_net_dav_text_get(bfpilot_net_t *net, const char *path, size_t limit,
                             char **out, size_t *size, bfpilot_dav_text_version_t *version) {
  if (!net || !out || !size || !version || !child_path(path) || limit == SIZE_MAX)
    return -EINVAL;
  if (net->protocol != BFPILOT_NET_WEBDAV)
    return -ENOTSUP;
  *out = NULL;
  *size = 0;
  memset(version, 0, sizeof(*version));
  struct stat st;
  int rc = bfpilot_net_stat(net, path, &st);
  if (rc)
    return rc;
  if (!S_ISREG(st.st_mode))
    return -EINVAL;
  if (st.st_size < 0 || (uintmax_t)st.st_size > limit)
    return -EFBIG;
  size_t capacity = (size_t)st.st_size;
  struct body body = {.bytes = malloc(capacity + 1), .limit = capacity};
  if (!body.bytes)
    return -ENOMEM;
  rc = net_text_get_body(net, path, &body);
  if (rc) {
    free(body.bytes);
    return rc == -EFBIG && capacity < limit ? -EAGAIN : rc;
  }
  body.bytes[body.size] = 0;
  *out = body.bytes;
  *size = body.size;
  dav_text_version(net, path, version);
  return 0;
}

int bfpilot_net_ftp_text_get(bfpilot_net_t *net, const char *path, size_t limit,
                             char **out, size_t *size, uint64_t *scope) {
  if (!net || net->protocol != BFPILOT_NET_FTP) return -ENOTSUP;
  if (!child_path(path) || !out || !size || !scope || limit == SIZE_MAX) return -EINVAL;
  *out = NULL;
  struct stat before, after;
  int rc = bfpilot_net_stat(net, path, &before);
  if (rc) return rc;
  if (!S_ISREG(before.st_mode)) return -EINVAL;
  if (before.st_size < 0 || (uintmax_t)before.st_size > limit) return -EFBIG;
  size_t capacity = (size_t)before.st_size;
  struct body body = {.bytes = malloc(capacity + 1), .limit = capacity};
  if (!body.bytes) return -ENOMEM;
  rc = net_text_get_body(net, path, &body);
  if (!rc) rc = bfpilot_net_stat(net, path, &after);
  if (!rc && (!S_ISREG(after.st_mode) || before.st_size != after.st_size ||
              before.st_mtime != after.st_mtime || body.size != capacity)) rc = -EAGAIN;
  if (rc) {
    free(body.bytes);
    return rc == -EFBIG ? -EAGAIN : rc;
  }
  body.bytes[body.size] = 0;
  *out = body.bytes;
  *size = body.size;
  *scope = network_scope(net, path);
  return 0;
}

struct ftp_text_write {
  const char *data, *expected;
  size_t position, size, expected_size;
  int (*cancelled)(void);
};

static ssize_t ftp_text_source(void *buffer, size_t capacity, void *context) {
  struct ftp_text_write *text = context;
  size_t left = text->size - text->position;
  size_t size = left < capacity ? left : capacity;
  memcpy(buffer, text->data + text->position, size);
  text->position += size;
  return (ssize_t)size;
}

static int ftp_text_cancelled(void *context) {
  const struct ftp_text_write *text = context;
  return text->cancelled && text->cancelled();
}

static int ftp_text_before_publish(bfpilot_net_t *net, const char *path,
                                    void *context, int *exists) {
  const struct ftp_text_write *text = context;
  if (!text->expected) {
    struct stat target;
    int rc = bfpilot_net_stat(net, path, &target);
    return rc == -ENOENT ? 0 : rc ? rc : -EEXIST;
  }
  char *observed = NULL;
  size_t size;
  uint64_t scope;
  int rc = bfpilot_net_ftp_text_get(net, path, text->expected_size, &observed, &size, &scope);
  if (rc == -ENOENT || rc == -EFBIG || rc == -EINVAL ||
      (!rc && (size != text->expected_size || memcmp(observed, text->expected, size)))) rc = -EAGAIN;
  free(observed);
  if (!rc) *exists = 1;
  return rc;
}

int bfpilot_net_ftp_text_put(bfpilot_net_t *net, const char *path, const char *data, size_t size,
                             const char *expected, size_t expected_size, int (*cancelled)(void),
                             uint64_t *scope, char *stage, size_t capacity) {
  if (!net || net->protocol != BFPILOT_NET_FTP) return -ENOTSUP;
  if (!data || !scope || size > INT64_MAX || !child_path(path)) return -EINVAL;
  *scope = 0;
  struct ftp_text_write text = {data, expected, 0, size, expected_size, cancelled};
  int exists = 0;
  int rc = expected ? 0 : ftp_text_before_publish(net, path, &text, &exists);
  if (!rc)
    rc = ftp_store_named(net, path, (off_t)size, ftp_text_source, ftp_text_cancelled, NULL,
                         ftp_text_before_publish, NULL, 1, &text, stage, capacity);
  if (rc) return rc;
  char *observed = NULL;
  size_t actual;
  uint64_t observed_scope;
  if (!bfpilot_net_ftp_text_get(net, path, size, &observed, &actual, &observed_scope) &&
      actual == size && !memcmp(data, observed, size))
    *scope = observed_scope;
  free(observed);
  return 0;
}

static int dav_text_put_body(bfpilot_net_t *net, const char *path, const char *bytes,
                             size_t size, struct curl_slist *headers) {
  int rc = prepare(net, path, 0);
  if (rc)
    return rc;
  CURL *easy = net->session;
  SETOPT(CURLOPT_CUSTOMREQUEST, "PUT");
  SETOPT(CURLOPT_FRESH_CONNECT, 1L);
  SETOPT(CURLOPT_HTTPHEADER, headers);
  SETOPT(CURLOPT_POSTFIELDSIZE_LARGE, (curl_off_t)size);
  SETOPT(CURLOPT_POSTFIELDS, bytes);
  SETOPT(CURLOPT_WRITEFUNCTION, discard_response);
  long status;
  rc = perform(net, &status);
  if (status == 412)
    return -EEXIST;
  if (status == 423)
    return -EBUSY;
  if (status == 507)
    return -ENOSPC;
  if (rc)
    return rc == -ETIMEDOUT || rc == -EIO ? -EINPROGRESS : rc;
  if (status >= 500)
    return -EINPROGRESS;
  if (status == 409)
    return -ENOENT;
  return status == 200 || status == 201 || status == 204 ? 0 : -EIO;
}

int bfpilot_net_dav_text_put(bfpilot_net_t *net, const char *path, const char *bytes,
                             size_t size, const bfpilot_dav_text_version_t *before,
                             bfpilot_dav_text_version_t *after) {
  if (!net || !bytes || !child_path(path) || size > INT64_MAX)
    return -EINVAL;
  if (net->protocol != BFPILOT_NET_WEBDAV)
    return -ENOTSUP;
  if (before && (!before->etag[0] || !strong_etag(before->etag)))
    return -ENOTSUP;
  if (before && before->scope != network_scope(net, path))
    return -EAGAIN;
  if (after)
    memset(after, 0, sizeof(*after));

  char match[sizeof("If-Match: ") + NET_ETAG_MAX];
  if (before)
    snprintf(match, sizeof(match), "If-Match: %s", before->etag);
  struct curl_slist *headers = NULL;
  int rc = append_header(&headers, before ? match : "If-None-Match: *");
  if (!rc)
    rc = append_header(&headers, "Content-Type: text/plain; charset=utf-8");
  if (!rc)
    rc = dav_text_put_body(net, path, bytes, size, headers);
  curl_slist_free_all(headers);
  if (rc)
    return rc == -EEXIST && before ? -EAGAIN : rc;
  if (after) {
    dav_text_version(net, path, after);
    if (!after->etag[0]) {
      /* Servers can omit the validator from PUT. Check the saved bytes before
       * issuing a new version, since another client could have edited them. */
      bfpilot_dav_text_version_t readback;
      char *observed = NULL;
      size_t length = 0;
      if (bfpilot_net_dav_text_get(net, path, size, &observed, &length, &readback) == 0 &&
          length == size && !memcmp(observed, bytes, size))
        *after = readback;
      free(observed);
    }
  }
  return 0;
}
#undef SETOPT
