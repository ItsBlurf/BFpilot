#pragma once

#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

/* Try the actual listening socket instead of reserving or probing a second one. */
static inline int bfpilot_bind_web_port(int fd, unsigned short *port,
                                        unsigned short last_port) {
  struct sockaddr_in address = {
    .sin_family = AF_INET,
    .sin_addr.s_addr = htonl(INADDR_ANY),
  };
  for(;;) {
    address.sin_port = htons(*port);
    if(!bind(fd, (struct sockaddr *)&address, sizeof(address))) return 0;
    if(errno != EADDRINUSE || *port >= last_port) return -errno;
    ++*port;
  }
}

static inline int bfpilot_connect_loopback(unsigned short port, int timeout_ms) {
  int fd = socket(AF_INET, SOCK_STREAM, 0);
  if(fd < 0) return -errno;
  struct sockaddr_in address = {
    .sin_family = AF_INET,
    .sin_port = htons(port),
    .sin_addr.s_addr = htonl(INADDR_LOOPBACK),
  };
  int flags = fcntl(fd, F_GETFL, 0);
  int error = 0;
  if(flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK)) {
    error = errno;
  } else if(connect(fd, (struct sockaddr *)&address, sizeof(address))) {
    error = errno;
    if(error == EINPROGRESS) {
      struct pollfd connection = {.fd = fd, .events = POLLOUT};
      socklen_t length = sizeof(error);
      int ready = poll(&connection, 1, timeout_ms);
      if(ready < 0) error = errno;
      else if(!ready) error = ETIMEDOUT;
      else if(getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &length)) error = errno;
    }
  }
  if(!error && fcntl(fd, F_SETFL, flags)) error = errno;
  if(!error) return fd;
  close(fd);
  return -error;
}

static inline int bfpilot_loopback_listener_absent(unsigned short port) {
  int fd = bfpilot_connect_loopback(port, 100);
  if(fd >= 0) close(fd);
  return fd == -ECONNREFUSED;
}

/* All BFpilot listeners share this lock irrespective of the chosen TCP port. */
static inline int bfpilot_listener_lock(const char *path, unsigned int attempts) {
  int fd = open(path, O_CREAT | O_RDWR | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC, 0600);
  if(fd < 0) return -errno;
  struct stat st;
  int rc = fstat(fd, &st) ? -errno : 0;
  if(!rc && (!S_ISREG(st.st_mode) || st.st_nlink != 1 ||
             st.st_size != 0 ||
             (st.st_uid != geteuid() && st.st_uid != 0))) rc = -EACCES;
  for(unsigned int retry = 0; !rc; retry++) {
    if(!flock(fd, LOCK_EX | LOCK_NB)) {
      /* A recursive permission change can make this empty marker public.
       * Keep the original inode locked throughout repair. Never unlink it,
       * follow links or change permissions on a different owner's file. */
      struct stat named;
      if(fstat(fd, &st) || lstat(path, &named)) rc = -errno;
      else if(st.st_nlink != 1 || st.st_size || named.st_dev != st.st_dev ||
              named.st_ino != st.st_ino ||
              (st.st_uid != geteuid() && st.st_uid != 0)) rc = -EACCES;
      else if((st.st_mode & 07777) != 0600) {
        if(st.st_uid != geteuid()) rc = -EACCES;
        else if(fchmod(fd, 0600) || fstat(fd, &st)) rc = -errno;
        else if((st.st_mode & 07777) != 0600 || st.st_nlink != 1 || st.st_size)
          rc = -EACCES;
      }
      if(!rc) return fd;
      break;
    }
    if((errno != EWOULDBLOCK && errno != EAGAIN) || retry >= attempts) {
      rc = -errno;
      break;
    }
    usleep(100000);
  }
  close(fd);
  return rc;
}
