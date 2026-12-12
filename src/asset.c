/*
 * BFpilot - embedded static assets.
 */

#include <limits.h>
#include <stdlib.h>
#include <string.h>

#include "../third_party/miniz/miniz.h"
#include "asset.h"
#include "websrv.h"


#define PAGE_404 \
  "<!doctype html><html><head><title>Not found</title></head>" \
  "<body>Not found</body></html>"


typedef struct asset {
  const char   *path;
  const char   *mime;
  const void   *data;
  size_t        size;
  size_t        page_size;
  struct asset *next;
} asset_t;


static asset_t *g_asset_head = NULL;


static void
asset_normalize_path(const char *url, char *path, size_t path_size) {
  char *ptr = path;
  char *end = path + path_size - 1;

  if(path_size == 0) return;

  for(size_t i = 0; url && url[i] && ptr < end; i++) {
    if(url[i] == '/' && url[i + 1] == '/') continue;
    *ptr++ = url[i];
  }
  *ptr = 0;
}


void
asset_register(const char *path, const void *data, size_t size,
               size_t page_size, const char *mime) {
  asset_t *a = calloc(1, sizeof(*a));
  if(!a) return;

  a->path = path;
  a->mime = mime;
  a->data = data;
  a->size = size;
  a->page_size = page_size;
  a->next = g_asset_head;
  g_asset_head = a;
}


/* A gzip member from scripts/pack_blob.py: 10 header and 8 trailer bytes. */
static int
asset_send_unpacked(int fd, const asset_t *a) {
  char *page = malloc(a->page_size);
  if(!page) return websrv_send_error_json(fd, 503, "out of memory");
  size_t n = tinfl_decompress_mem_to_mem(page, a->page_size,
                                         (const char *)a->data + 10, a->size - 18, 0);
  int rc = n == a->page_size ? websrv_send(fd, 200, a->mime, page, n)
                             : websrv_send_error_json(fd, 500, "page is damaged");
  free(page);
  return rc;
}


int
asset_request(const http_request_t *req, const char *url) {
  char path[PATH_MAX];

  asset_normalize_path(url, path, sizeof(path));

  for(asset_t *a = g_asset_head; a; a = a->next) {
    if(strcmp(path, a->path)) continue;
    if(!a->page_size) return websrv_send(req->fd, 200, a->mime, a->data, a->size);
    if(!websrv_conn_accepts_gzip()) return asset_send_unpacked(req->fd, a);
    if(websrv_send_headers(req->fd, 200, a->mime, a->size,
                           "Vary: Accept-Encoding\r\nContent-Encoding: gzip\r\n") != 0) return -1;
    return websrv_write_all(req->fd, a->data, a->size);
  }

  return websrv_send(req->fd, 404, "text/html", PAGE_404, strlen(PAGE_404));
}
