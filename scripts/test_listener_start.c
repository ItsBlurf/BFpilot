/* Host controls for BFpilot's startup socket, owner lock and installed tile URI. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/wait.h>

#include "../src/listener_start.h"
#include "../src/tile_param.h"

static int listener_socket(void) {
  int fd = socket(AF_INET, SOCK_STREAM, 0);
  assert(fd >= 0);
  int enabled = 1;
  assert(!setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &enabled, sizeof(enabled)));
  return fd;
}

static unsigned short socket_port(int fd) {
  struct sockaddr_in address;
  socklen_t size = sizeof(address);
  assert(!getsockname(fd, (struct sockaddr *)&address, &size));
  return ntohs(address.sin_port);
}

static void test_ports(void) {
  int first, second;
  unsigned short port = 0;
  unsigned short middle = 0;
  for(int attempt = 0; attempt < 20; attempt++) {
    first = listener_socket();
    port = 0;
    assert(!bfpilot_bind_web_port(first, &port, 0));
    assert(!listen(first, 4));
    port = socket_port(first);
    assert(port && port < 65533);
    second = listener_socket();
    middle = port + 1;
    if(!bfpilot_bind_web_port(second, &middle, middle) && !listen(second, 4)) break;
    close(first);
    close(second);
    port = 0;
  }
  assert(port);
  int candidate = listener_socket();
  unsigned short selected = port;
  assert(bfpilot_bind_web_port(candidate, &selected, port) == -EADDRINUSE);
  assert(selected == port);
  assert(bfpilot_bind_web_port(candidate, &selected, middle) == -EADDRINUSE);
  assert(selected == middle);
  assert(!bfpilot_loopback_listener_absent(port));
  assert(!bfpilot_loopback_listener_absent(middle));
  close(second);
  assert(bfpilot_loopback_listener_absent(middle));
  selected = port;
  assert(!bfpilot_bind_web_port(candidate, &selected, middle));
  assert(selected == middle && socket_port(candidate) == middle);
  assert(!listen(candidate, 4));
  assert(!bfpilot_loopback_listener_absent(port));
  assert(!bfpilot_loopback_listener_absent(middle));
  assert(bfpilot_bind_web_port(-1, &selected, middle + 1) == -EBADF);
  assert(selected == middle);
  close(candidate);
  close(first);
  puts("PASS bounded direct bind skips occupied ports, stays fixed when requested, and retains the incumbent");
  puts("PASS loopback check distinguishes an idle listening socket from a refused connection");
}

static void test_owner_lock(void) {
  char dir[] = "/tmp/bfpilot-listener-XXXXXX";
  assert(mkdtemp(dir));
  char path[128];
  assert(snprintf(path, sizeof(path), "%s/owner", dir) > 0);
  int owner = bfpilot_listener_lock(path, 0);
  assert(owner >= 0);
  pid_t child = fork();
  assert(child >= 0);
  if(!child) {
    close(owner);
    int rc = bfpilot_listener_lock(path, 0);
    _exit(rc == -EWOULDBLOCK || rc == -EAGAIN ? 0 : 1);
  }
  int status;
  assert(waitpid(child, &status, 0) == child && WIFEXITED(status) && !WEXITSTATUS(status));
  close(owner);
  owner = bfpilot_listener_lock(path, 0);
  assert(owner >= 0);
  close(owner);
  assert(!chmod(path, 0777));
  owner = bfpilot_listener_lock(path, 0);
  struct stat st;
  assert(owner >= 0 && !fstat(owner, &st) && (st.st_mode & 07777) == 0600);
  assert(!chmod(path, 0755));
  int busy = bfpilot_listener_lock(path, 0);
  assert(busy == -EWOULDBLOCK || busy == -EAGAIN);
  assert(!stat(path, &st) && (st.st_mode & 07777) == 0755);
  close(owner);
  char other[128];
  assert(snprintf(other, sizeof(other), "%s/other", dir) > 0);
  assert(!link(path, other));
  assert(bfpilot_listener_lock(path, 0) == -EACCES);
  assert(!stat(other, &st) && (st.st_mode & 07777) == 0755);
  assert(!unlink(other));
  int f = open(path, O_WRONLY);
  assert(f >= 0 && write(f, "x", 1) == 1 && !close(f));
  assert(bfpilot_listener_lock(path, 0) == -EACCES);
  assert(!stat(path, &st) && st.st_size == 1 && (st.st_mode & 07777) == 0755);
  assert(!unlink(path));
  puts("PASS repairs only the empty, unshared, unlocked owner file after chmod");
  assert(!symlink("missing", path));
  assert(bfpilot_listener_lock(path, 0) == -ELOOP);
  assert(!unlink(path));
  assert(!rmdir(dir));
  puts("PASS active owner excludes a second process, releases on close, and refuses a link");
}

static void test_tile(const char *path) {
  unsigned char original[1024], rendered[1024], expected[1024];
  const unsigned char *result;
  size_t size, result_size;
  FILE *file = fopen(path, "rb");
  assert(file);
  size = fread(original, 1, sizeof(original) - 1, file);
  assert(feof(file) && !ferror(file) && !fclose(file));
  assert(!bfpilot_tile_param_for_port(original, size, BFPILOT_DEFAULT_WEB_PORT,
      rendered, sizeof(rendered), &result, &result_size));
  assert(result == original && result_size == size);
  original[size] = 0;
  const unsigned char *uri = (const unsigned char *)strstr((const char *)original, BFPILOT_DEEPLINK_URI);
  assert(uri);
  size_t prefix = (size_t)(uri - original);
  size_t old_uri = strlen(BFPILOT_DEEPLINK_URI);
  unsigned short ports[] = {7, 5906, 5912, 65535};
  for(size_t i = 0; i < sizeof(ports) / sizeof(ports[0]); i++) {
    memcpy(expected, original, prefix);
    int added = snprintf((char *)expected + prefix, sizeof(expected) - prefix,
                         "http://127.0.0.1:%u/", (unsigned int)ports[i]);
    assert(added > 0);
    memcpy(expected + prefix + (size_t)added, original + prefix + old_uri,
           size - prefix - old_uri);
    assert(!bfpilot_tile_param_for_port(original, size, ports[i],
        rendered, sizeof(rendered), &result, &result_size));
    assert(result == rendered && result_size == size - old_uri + (size_t)added);
    assert(!memcmp(result, expected, result_size));
  }
  assert(bfpilot_tile_param_for_port(original, size, 5906, rendered, size - 1,
      &result, &result_size) == -ENOSPC);
  assert(bfpilot_tile_param_for_port(original, size, 0, rendered, sizeof(rendered),
      &result, &result_size) == -EINVAL);
  const unsigned char duplicate[] = "{\"deeplinkUri\": \"" BFPILOT_DEEPLINK_URI
      "\",\"deeplinkUri\": \"" BFPILOT_DEEPLINK_URI "\"}";
  assert(bfpilot_tile_param_for_port(duplicate, sizeof(duplicate) - 1, 5906,
      rendered, sizeof(rendered), &result, &result_size) == -EINVAL);
  puts("PASS actual default tile is byte-identical and fallback modifies only its URI");
  puts("PASS tile renderer rejects invalid ports, short output and ambiguous templates");
}

int main(int argc, char **argv) {
  assert(argc == 2);
  test_ports();
  test_owner_lock();
  test_tile(argv[1]);
  return 0;
}
