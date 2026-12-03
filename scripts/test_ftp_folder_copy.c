/* Exercise the ordinary copy and move workers against an isolated FTP test server. */
#include <assert.h>
#include "../src/transfer.c"

void bfpilot_log(const char *format, ...) { (void)format; }

int main(int argc, char **argv) {
  const int move_local = argc == 9 && !strcmp(argv[8], "move-local");
  const int move_smb = argc == 10 && !strcmp(argv[8], "move-smb");
  assert(argc == 8 || move_local || move_smb);
  bfpilot_net_record_t record = {.protocol = "ftp", .label = "Owned FTP folder fixture"};
  snprintf(record.server, sizeof(record.server), "%s", argv[1]);
  snprintf(record.base, sizeof(record.base), "%s", argv[2]);
  snprintf(record.user, sizeof(record.user), "%s", argv[3]);
  snprintf(record.password, sizeof(record.password), "%s", argv[4]);
  assert(!bfpilot_net_record_save(&record, 0));

  bfpilot_smb_record_t smb = {.label = "Owned SMB source", .encrypt = 2, .user = "guest"};
  if (move_smb) {
    snprintf(smb.server, sizeof(smb.server), "%s", argv[9]);
    assert(!bfpilot_smb_save(&smb, 0));
  }
  struct copy_arg copy = {.ftp_publish = 1, .is_move = move_local || move_smb};
  int length;
  if (move_local)
    length = snprintf(copy.src, sizeof(copy.src), "%s", argv[5]);
  else if (move_smb)
    length = snprintf(copy.src, sizeof(copy.src), "/smb/%s/owned%s", smb.id, argv[5]);
  else
    length = snprintf(copy.src, sizeof(copy.src), "/net/%s%s", record.id, argv[5]);
  assert(length > 0 && (size_t)length < sizeof(copy.src));
  length = snprintf(copy.dst, sizeof(copy.dst), "/net/%s%s", record.id, argv[6]);
  assert(length > 0 && (size_t)length < sizeof(copy.dst));

  assert(job_begin(copy.is_move ? "move" : "copy"));
  int rc = remote_copy_run(&copy);
  printf("rc=%d files=%d detail=%s\n", rc, atomic_load(&g_job.done_files), g_job.error);
  assert(rc == -atoi(argv[7]));
  if (move_smb) assert(!bfpilot_smb_remove(smb.id));
  assert(!bfpilot_net_record_remove(record.id));
  bfpilot_net_record_clear(&record);
  return 0;
}
