/* Compile net_records.c with BFPILOT_NET_DIR pointing to a unique fixture. */
#include "net_records.h"

#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int listed(const bfpilot_net_record_t *record, int has_password,
                  void *context) {
  const bfpilot_net_record_t *expected = context;
  assert(!strcmp(record->id, expected->id));
  assert(!strcmp(record->label, expected->label));
  assert(!strcmp(record->base, expected->base));
  assert(has_password && record->password[0] == 0);
  return 0;
}

static int counted(const bfpilot_net_record_t *record, int has_password, void *context) {
  (void)record;
  (void)has_password;
  ++*(unsigned *)context;
  return 0;
}

int main(void) {
  const char *fixture_password = "fixture-password";
  bfpilot_net_record_t record = {
    .protocol = "webdav",
    .server = "127.0.0.1:18193",
    .base = "/Résumé & files",
    .user = "fixture-user",
    .label = "Test WebDAV",
  };
  strcpy(record.password, fixture_password);
  assert(bfpilot_net_record_save(&record, 1) == -EINVAL);
  assert(bfpilot_net_record_save(&record, 0) == 0);
  assert(bfpilot_net_id_valid(record.id));
  assert(bfpilot_net_records(listed, &record) == 0);
  struct stat st;
  assert(stat(BFPILOT_NET_DIR, &st) == 0 && (st.st_mode & 0777) == 0700);
  char on_disk[1024];
  snprintf(on_disk, sizeof(on_disk), BFPILOT_NET_DIR "/net-%s.cfg", record.id);
  assert(stat(on_disk, &st) == 0 && (st.st_mode & 0777) == 0600);
  char path[128];
  snprintf(path, sizeof(path), "/net/%s/nested", record.id);
  assert(bfpilot_net_validate_path(path) == 0);
  strcat(path, "/../other");
  assert(bfpilot_net_validate_path(path) == -EINVAL);
  assert(bfpilot_net_validate_path("/net/not-an-id") == -EINVAL);

  bfpilot_net_record_t update = record, loaded;
  strcpy(update.label, "Renamed");
  strcpy(update.base, "/nested");
  update.password[0] = 0;
  assert(bfpilot_net_record_save(&update, 1) == 0);
  assert(bfpilot_net_record_get(record.id, &loaded) == 0);
  assert(!strcmp(loaded.password, fixture_password) && !strcmp(loaded.base, update.base));
  strcpy(update.server, "127.0.0.1:18195");
  update.password[0] = 0;
  assert(bfpilot_net_record_save(&update, 1) == -EINVAL);
  assert(bfpilot_net_record_get(record.id, &loaded) == 0);
  assert(!strcmp(loaded.server, record.server) && !strcmp(loaded.password, fixture_password));
  assert(bfpilot_net_record_save(&update, 0) == 0);
  assert(bfpilot_net_record_get(record.id, &loaded) == 0);
  assert(!loaded.password[0] && !strcmp(loaded.server, update.server));

  /* A recursive 0777 on /data must not lose the saved connections, and one
   * damaged record must not hide the others. */
  assert(chmod(BFPILOT_NET_DIR, 0777) == 0 && chmod(on_disk, 0777) == 0);
  const char *damaged = BFPILOT_NET_DIR "/net-0123456789abcdef.cfg";
  FILE *bad = fopen(damaged, "w");
  assert(bad && fputc('x', bad) == 'x' && fclose(bad) == 0);
  unsigned found = 0;
  assert(bfpilot_net_records(counted, &found) == 0 && found == 1);
  assert(stat(BFPILOT_NET_DIR, &st) == 0 && (st.st_mode & 0777) == 0700);
  assert(stat(on_disk, &st) == 0 && (st.st_mode & 0777) == 0600);
  assert(bfpilot_net_record_save(&update, 1) == 0);
  assert(unlink(damaged) == 0);

  assert(bfpilot_net_record_remove(record.id) == 0);
  assert(bfpilot_net_record_get(record.id, &loaded) == -ENOENT);
  assert(bfpilot_net_record_remove(record.id) == -ENOENT);
  /* Asking for a deleted connection must not close a file of someone else. */
  assert(fstat(0, &st) == 0 && fstat(1, &st) == 0 && fstat(2, &st) == 0);
  assert(rmdir(BFPILOT_NET_DIR) == 0);
  bfpilot_net_record_clear(&record);
  bfpilot_net_record_clear(&update);
  bfpilot_net_record_clear(&loaded);
  puts("PASS network records preserve stable IDs, private storage, credential scope and connection labels");
  return 0;
}
