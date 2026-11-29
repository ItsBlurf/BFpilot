#ifndef BFPILOT_NET_RECORDS_H
#define BFPILOT_NET_RECORDS_H

#include "net_io.h"

typedef struct {
  char id[17];
  char protocol[8];
  char label[128];
  char server[256];
  char base[1024];
  char user[256];
  char password[256];
} bfpilot_net_record_t;

int bfpilot_net_id_valid(const char *id);
int bfpilot_net_path(const char *path);
int bfpilot_net_validate_path(const char *path);
int bfpilot_net_record_config(const bfpilot_net_record_t *, bfpilot_net_config_t *);
int bfpilot_net_record_get(const char *id, bfpilot_net_record_t *);
int bfpilot_net_record_save(bfpilot_net_record_t *, int keep_password);
int bfpilot_net_record_remove(const char *id);
int bfpilot_net_records(int (*each)(const bfpilot_net_record_t *, int, void *), void *);
void bfpilot_net_record_clear(bfpilot_net_record_t *);

#endif
