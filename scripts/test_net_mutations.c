/* Integration checks against isolated, disposable FTP and WebDAV trees. */
#include "net_io.h"

#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>

static void expect_text(bfpilot_net_t *net, const char *path, const char *text) {
  struct stat st;
  char buffer[32] = {0};
  assert(bfpilot_net_stat(net, path, &st) == 0 && S_ISREG(st.st_mode));
  assert(st.st_size == (off_t)strlen(text));
  assert(bfpilot_net_read(net, path, &st, 0, buffer, sizeof(buffer)) == st.st_size);
  assert(!strcmp(buffer, text));
}

struct upload {
  const char *text;
  int abort;
};

static ssize_t upload_piece(void *buffer, size_t max, void *context) {
  struct upload *source = context;
  size_t length = strlen(source->text);
  if (length > max)
    length = max;
  if (length > 3)
    length = 3;
  memcpy(buffer, source->text, length);
  source->text += length;
  return (ssize_t)length;
}

static int upload_cancelled(void *context) {
  const struct upload *source = context;
  return source->abort;
}

static void exercise(bfpilot_net_protocol_t protocol, const char *server) {
  bfpilot_net_config_t config = {
    .protocol = protocol, .server = server, .base = "/media",
  };
  bfpilot_net_t *net = NULL;
  assert(bfpilot_net_open(&config, &net) == 0);
  struct stat st;
  const char *directory = "/test & folder";
  assert(bfpilot_net_mkdir(net, "/") == -EINVAL);
  assert(bfpilot_net_unlink(net, "/") == -EINVAL);
  assert(bfpilot_net_mkdir(net, directory) == 0);
  assert(bfpilot_net_stat(net, directory, &st) == 0 && S_ISDIR(st.st_mode));
  assert(bfpilot_net_unlink(net, directory) < 0);
  assert(bfpilot_net_stat(net, directory, &st) == 0 && S_ISDIR(st.st_mode));
  int expected = protocol == BFPILOT_NET_FTP ? -ENOTSUP : -EEXIST;
  assert(bfpilot_net_rename(net, "/source.txt", "/destination.txt", 0) == expected);
  expect_text(net, "/source.txt", "source");
  expect_text(net, "/destination.txt", "original");
  if (protocol == BFPILOT_NET_WEBDAV) {
    assert(bfpilot_net_unlink(net, "/no-etag.txt") == -ENOTSUP);
    expect_text(net, "/no-etag.txt", "no-tag");
    assert(bfpilot_net_unlink(net, "/changed.txt") == -ESTALE);
    expect_text(net, "/changed.txt", "different");
  }
  assert(bfpilot_net_rename(net, "/source.txt", "/destination.txt", 1) == 0);
  expect_text(net, "/destination.txt", "source");
  assert(bfpilot_net_stat(net, "/source.txt", &st) == -ENOENT);
  assert(bfpilot_net_unlink(net, "/destination.txt") == 0);
  assert(bfpilot_net_stat(net, "/destination.txt", &st) == -ENOENT);
  int create_only = protocol == BFPILOT_NET_WEBDAV;
  struct upload source = {"new file", 0};
  const char *uploaded = "/test & folder/received.txt";
  assert(bfpilot_net_store(net, uploaded, 8, create_only,
                          upload_piece, upload_cancelled, &source) == 0);
  expect_text(net, uploaded, "new file");
  source = (struct upload){"overwrite", 0};
  assert(bfpilot_net_store(net, uploaded, 9, 1,
                          upload_piece, upload_cancelled, &source) == expected);
  expect_text(net, uploaded, "new file");
  source = (struct upload){"short", 0};
  assert(bfpilot_net_store(net, "/private-stage", 10, create_only,
                          upload_piece, upload_cancelled, &source) == -EIO);
  source = (struct upload){"no data", 1};
  assert(bfpilot_net_store(net, "/cancelled", 7, create_only,
                          upload_piece, upload_cancelled, &source) == -ECANCELED);
  assert(bfpilot_net_stat(net, "/cancelled", &st) == -ENOENT);
  bfpilot_net_close(net);
}

int main(int argc, char **argv) {
  assert(argc == 3);
  exercise(BFPILOT_NET_FTP, argv[1]);
  puts("PASS FTP directory creation, overwrite policy, streamed STOR, rename and deletion");
  exercise(BFPILOT_NET_WEBDAV, argv[2]);
  puts("PASS WebDAV MKCOL, streamed conditional PUT, DELETE with If-Match and MOVE with Overwrite");
  return 0;
}
