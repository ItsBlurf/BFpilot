#ifndef __FreeBSD__
#define _DEFAULT_SOURCE
#endif
#include "net_io.h"

#include <curl/curl.h>
#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <yxml.h>

#define NET_PATH_MAX 1024
#define NET_LIST_MAX (8u * 1024u * 1024u)
#define NET_READ_MAX (2u * 1024u * 1024u)

struct bfpilot_net {
  bfpilot_net_protocol_t protocol;
  CURL *session;
  char origin[288];
  char *base;
  char *user;
  char *password;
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

static int prepare(bfpilot_net_t *net, const char *path, int collection) {
  char resource[NET_PATH_MAX];
  int rc = resource_path(net, path, resource);
  if (rc)
    return rc;
  char url[sizeof(net->origin) + NET_PATH_MAX * 3 + 2];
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
  } else if (net->user[0]) {
    SETOPT(CURLOPT_HTTPAUTH, (long)CURLAUTH_BASIC);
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

static uint64_t identity_hash(const char *text, uint64_t value) {
  for (const unsigned char *p = (const unsigned char *)text; *p; ++p)
    value = (value ^ *p) * UINT64_C(1099511628211);
  return value;
}

static void stat_entry(const bfpilot_net_t *net, const char *path, int dir,
                       uint64_t size, time_t modified, struct stat *st) {
  memset(st, 0, sizeof(*st));
  uint64_t origin = identity_hash(net->origin, UINT64_C(14695981039346656037));
  st->st_dev = (dev_t)(0x60000000u | ((unsigned)origin & 0x1fffffffu));
  st->st_ino = (ino_t)(identity_hash(path, origin) | 1);
  st->st_mode = dir ? S_IFDIR | 0555 : S_IFREG | 0444;
  st->st_size = (off_t)size;
  st->st_mtime = modified;
}

struct listing {
  bfpilot_net_t *net;
  const char *path;
  bfpilot_net_entry_t entry;
  void *context;
};

static int emit_entry(const struct listing *list, const char *name,
                      int dir, uint64_t size, time_t modified) {
  if (!valid_name(name))
    return -EPROTO;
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

enum dav_field {
  DAV_OTHER, DAV_ROOT, DAV_RESPONSE, DAV_HREF, DAV_PROPSTAT, DAV_PROP,
  DAV_STATUS, DAV_RESOURCETYPE, DAV_COLLECTION, DAV_LENGTH, DAV_MODIFIED
};

struct dav_props {
  int success;
  int directory;
  int has_size;
  uint64_t size;
  time_t modified;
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
  return DAV_OTHER;
}

static int dav_status(const char *text) {
  const char *code = strchr(text, ' ');
  return !strncmp(text, "HTTP/", 5) && code && strlen(code) >= 4 && code[1] == '2' &&
         code[2] >= '0' && code[2] <= '9' && code[3] >= '0' && code[3] <= '9' &&
         (!code[4] || code[4] == ' ');
}

static int dav_entry(const struct listing *list, const char *requested,
                     const char *href, const struct dav_props *properties,
                     struct stat *direct) {
  if (!properties->success || !href[0])
    return 0;
  /* DAV permits an absolute URI or a path. Keep the configured origin fixed. */
  size_t origin_size = strlen(list->net->origin);
  if (!strncmp(href, list->net->origin, origin_size) && href[origin_size] == '/')
    href += origin_size;
  if (*href != '/' || strchr(href, '?') || strchr(href, '#'))
    return 0;
  int path_size = 0;
  char *path = curl_easy_unescape(list->net->session, href, 0, &path_size);
  if (!path)
    return -ENOMEM;
  int rc = 0;
  if ((size_t)path_size != strlen(path) || !valid_path(path)) {
    rc = -EPROTO;
  } else {
    if (path_size > 1 && path[path_size - 1] == '/')
      path[--path_size] = 0;
    size_t size = strlen(requested);
    if (direct && !strcmp(requested, path)) {
      if (!properties->directory && !properties->has_size)
        rc = -ENOTSUP;
      else
        stat_entry(list->net, list->path, properties->directory, properties->size,
                   properties->modified, direct);
    } else if (!direct && !strncmp(path, requested, size) &&
               ((size == 1 && requested[0] == '/') || path[size] == '/')) {
      const char *name = path + size + (size != 1);
      if (*name && !strchr(name, '/')) {
        if (!properties->directory && !properties->has_size)
          rc = -ENOTSUP;
        else
          rc = emit_entry(list, name, properties->directory, properties->size,
                          properties->modified);
      }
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
                fields[depth] == DAV_LENGTH || fields[depth] == DAV_MODIFIED)) {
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

static int listing_request(const struct listing *list, struct stat *direct) {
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
    "<getlastmodified/></prop></propfind>";
  if (net->protocol == BFPILOT_NET_FTP) {
    if (curl_easy_setopt(easy, CURLOPT_CUSTOMREQUEST, "MLSD") != CURLE_OK)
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
  if (!rc) {
    body.bytes[body.size] = 0;
    if (net->protocol == BFPILOT_NET_FTP)
      rc = status >= 200 && status < 300 ? ftp_listing(list, body.bytes) : -ENOTSUP;
    else
      rc = status == 207 ? dav_listing(list, &body, direct) : -EPROTO;
  }
  curl_slist_free_all(headers);
  free(body.bytes);
  return rc;
}

int bfpilot_net_list(bfpilot_net_t *net, const char *path,
                      bfpilot_net_entry_t entry, void *context) {
  if (!net || !entry || !valid_path(path))
    return -EINVAL;
  const struct listing list = {net, *path ? path : "/", entry, context};
  return listing_request(&list, NULL);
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
    const struct listing list = {net, path, NULL, NULL};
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
  int rc = bfpilot_net_list(net, parent, stat_child, &lookup);
  return rc ? rc : lookup.found ? 0 : -ENOENT;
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

ssize_t bfpilot_net_read(bfpilot_net_t *net, const char *path,
                         const struct stat *st, off_t offset, void *buffer,
                         size_t length) {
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
  long status = 0;
  rc = perform(net, &status);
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
#undef SETOPT
