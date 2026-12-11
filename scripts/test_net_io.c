#define _DEFAULT_SOURCE
#include "net_io.h"
#include "remote_io.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>

struct results {
  unsigned children;
  int unicode_found;
  int directory_found;
};

static int record(const char *name, const struct stat *st, void *arg) {
  struct results *seen = arg;
  ++seen->children;
  if (!strcmp(name, "Résumé & file.txt")) {
    assert(S_ISREG(st->st_mode));
    seen->unicode_found = 1;
  }
  if (!strcmp(name, "nested")) {
    assert(S_ISDIR(st->st_mode));
    seen->directory_found = 1;
  }
  return 0;
}

struct collected {
  unsigned char bytes[40000];
  size_t length;
};

static int collect(void *context, const void *data, size_t size) {
  struct collected *out = context;
  if (size > sizeof(out->bytes) - out->length) return -EOVERFLOW;
  memcpy(out->bytes + out->length, data, size);
  out->length += size;
  return 0;
}

static void exercise(bfpilot_net_protocol_t protocol, const char *server) {
  const bfpilot_net_config_t config = {protocol, server, "/media", NULL, NULL};
  bfpilot_net_t *net = NULL;
  assert(!bfpilot_net_open(&config, &net));
  struct results seen = {0};
  int rc = bfpilot_net_list(net, "/", record, &seen);
  if (rc)
    fprintf(stderr, "list protocol %d: %d\n", protocol, rc);
  assert(!rc);
  assert(seen.children >= 3 && seen.unicode_found && seen.directory_found);

  struct stat st;
  assert(!bfpilot_net_stat(net, "/transfer.bin", &st));
  assert(S_ISREG(st.st_mode) && st.st_size == 32768 && st.st_mtime > 0);
  unsigned char data[113];
  ssize_t count = bfpilot_net_read(net, "/transfer.bin", &st, 517, data, sizeof(data));
  if (count < 0)
    fprintf(stderr, "range protocol %d: %zd\n", protocol, count);
  assert(count == (ssize_t)sizeof(data));
  for (size_t i = 0; i < sizeof(data); ++i)
    assert(data[i] == (unsigned char)((517 + i) % 256));
  assert(bfpilot_net_read(net, "/transfer.bin", &st, 32767, data, sizeof(data)) == 1);
  assert(data[0] == 255);
  assert(bfpilot_net_read(net, "/transfer.bin", &st, 32768, data, sizeof(data)) == 0);
  static struct collected whole;
  int confirmed = -1;
  whole.length = 0;
  assert(!bfpilot_net_download(net, "/transfer.bin", &st, collect, NULL, &whole, &confirmed));
  assert(whole.length == 32768 && (confirmed == 0 || confirmed == 1));
  if (protocol == BFPILOT_NET_FTP) assert(!confirmed);
  for (size_t i = 0; i < whole.length; ++i)
    assert(whole.bytes[i] == (unsigned char)(i % 256));
  struct stat wrong = st;
  wrong.st_size = 32767; /* server sends more than listed */
  whole.length = 0;
  assert(bfpilot_net_download(net, "/transfer.bin", &wrong, collect, NULL, &whole, &confirmed) == -ESTALE);
  assert(!confirmed);
  wrong.st_size = 32769; /* server sends less than listed */
  whole.length = 0;
  assert(bfpilot_net_download(net, "/transfer.bin", &wrong, collect, NULL, &whole, &confirmed) == -ESTALE);
  wrong.st_mtim.tv_sec = st.st_mtim.tv_sec + 7;
  wrong.st_size = st.st_size; /* a listed time that the response contradicts */
  whole.length = 0;
  assert(!bfpilot_net_download(net, "/transfer.bin", &wrong, collect, NULL, &whole, &confirmed));
  assert(!confirmed && whole.length == 32768);
  printf("PASS protocol %s whole-file download, size guard and modification confirmation\n",
         protocol == BFPILOT_NET_FTP ? "FTP" : "WebDAV");
  assert(bfpilot_net_stat(net, "/missing", &st) == -ENOENT);
  assert(bfpilot_net_stat(net, "/../transfer.bin", &st) == -EINVAL);
  assert(bfpilot_net_stat(net, "/nested//child", &st) == -EINVAL);
  assert(!bfpilot_net_stat(net, "/Résumé & file.txt", &st));
  assert(S_ISREG(st.st_mode));
  bfpilot_net_close(net);
  printf("PASS protocol %s list, Unicode stat, exact ranges, and rejected unsafe paths\n",
         protocol == BFPILOT_NET_FTP ? "FTP" : "WebDAV");

  bfpilot_io_t *endpoint = NULL;
  assert(!bfpilot_io_network_endpoint("/net/test", &config, &endpoint));
  assert(bfpilot_io_virtual_path("/net/test") && bfpilot_io_remote(endpoint));
  assert(!strcmp(bfpilot_io_root(endpoint), "/net/test"));
  assert(bfpilot_io_lstat(endpoint, "/net/other/transfer.bin", &st) == -EXDEV);
  bfpilot_io_space_t space;
  rc = bfpilot_io_space(endpoint, "/net/test", &space);
  if (protocol == BFPILOT_NET_WEBDAV) {
    assert(!rc && space.total == 8388608 && space.available == 6291456);
    assert(space.free_bytes == space.available);
  } else {
    assert(rc == -ENOTSUP);
  }
  bfpilot_io_dir_t *dir = NULL;
  assert(!bfpilot_io_opendir(endpoint, "/net/test", &dir));
  memset(&seen, 0, sizeof(seen));
  char name[256];
  while ((rc = bfpilot_io_readdir(dir, name, sizeof(name), &st)) > 0)
    assert(!record(name, &st, &seen));
  assert(!rc && seen.children >= 3 && seen.unicode_found && seen.directory_found);
  assert(!bfpilot_io_closedir(dir));
  bfpilot_io_file_t *file = NULL;
  const char *path = "/net/test/transfer.bin";
  assert(bfpilot_io_open(endpoint, path, O_WRONLY, 0, &file) == -ENOTSUP);
  assert(!bfpilot_io_open(endpoint, path, O_RDONLY, 0, &file));
  assert(!bfpilot_io_seek(file, 517));
  assert(bfpilot_io_read(file, data, sizeof(data)) == (ssize_t)sizeof(data));
  assert(data[0] == 5 && data[sizeof(data) - 1] == 117);
  assert(bfpilot_io_read(file, data, 1) == 1 && data[0] == 118);
  assert(!bfpilot_io_fstat(file, &st) && st.st_size == 32768);
  assert(!bfpilot_io_close(file));
  assert(bfpilot_io_remove(endpoint, path, 1) == -ENOTSUP);
  char child[96];
  snprintf(child, sizeof(child), "/net/test/io-%s/created folder",
           protocol == BFPILOT_NET_FTP ? "ftp" : "dav");
  assert(!bfpilot_io_mkdirs(endpoint, child, 0700));
  assert(!bfpilot_io_lstat(endpoint, child, &st) && S_ISDIR(st.st_mode));
  bfpilot_io_end(endpoint);
  printf("PASS opaque endpoint dispatch and read-only mutation gates\n");
}

int main(int argc, char **argv) {
  if (argc != 3)
    return 2;
  exercise(BFPILOT_NET_FTP, argv[1]);
  exercise(BFPILOT_NET_WEBDAV, argv[2]);
  return 0;
}
