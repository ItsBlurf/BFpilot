#ifndef BFPILOT_NET_IO_H
#define BFPILOT_NET_IO_H

#include <stddef.h>
#include <sys/stat.h>
#include <sys/types.h>

typedef enum {
  BFPILOT_NET_FTP,
  BFPILOT_NET_WEBDAV
} bfpilot_net_protocol_t;

typedef struct {
  bfpilot_net_protocol_t protocol;
  const char *server;
  const char *base;
  const char *user;
  const char *password;
} bfpilot_net_config_t;

typedef struct bfpilot_net bfpilot_net_t;
typedef int (*bfpilot_net_entry_t)(const char *, const struct stat *, void *);

/* Each caller owns its endpoint. Paths are relative to its configured root. */
int bfpilot_net_open(const bfpilot_net_config_t *, bfpilot_net_t **);
void bfpilot_net_close(bfpilot_net_t *);
int bfpilot_net_list(bfpilot_net_t *, const char *, bfpilot_net_entry_t, void *);
int bfpilot_net_stat(bfpilot_net_t *, const char *, struct stat *);
ssize_t bfpilot_net_read(bfpilot_net_t *, const char *, const struct stat *,
                        off_t, void *, size_t);

#endif
