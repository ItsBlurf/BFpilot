/* Exercise the ordinary copy and move workers against owned network servers. */
#include <assert.h>
#include "../src/transfer.c"
__attribute__((weak)) void bfpilot_notify_job(const char *title, const char *detail, long elapsed_ms) { (void)title; (void)detail; (void)elapsed_ms; }

void bfpilot_log(const char *format, ...) { (void)format; }

int main(int argc, char **argv) {
  const int move_local = argc == 9 && !strcmp(argv[8], "move-local");
  const int move_smb = argc == 10 && !strcmp(argv[8], "move-smb");
  const int move_dav = (argc == 9 || argc == 11) && !strcmp(argv[8], "move-dav-source");
  const int move_network = move_dav || ((argc == 9 || argc == 11) && !strcmp(argv[8], "move-ftp-source"));
  const char *protocol = move_network && argc == 11 ? argv[9] : "";
  const int ftp_target = !strcmp(protocol, "ftp");
  const int dav_target = !strcmp(protocol, "webdav");
  const int smb_target = !strcmp(protocol, "smb");
  assert(argc == 8 || move_local || move_smb || move_network);
  assert(!*protocol || ftp_target || dav_target || smb_target);
  bfpilot_net_record_t record = {.protocol = "ftp", .label = "Owned FTP folder fixture"};
  if (move_dav) strcpy(record.protocol, "webdav");
  snprintf(record.server, sizeof(record.server), "%s", argv[1]);
  snprintf(record.base, sizeof(record.base), "%s", argv[2]);
  snprintf(record.user, sizeof(record.user), "%s", argv[3]);
  snprintf(record.password, sizeof(record.password), "%s", argv[4]);
  assert(!bfpilot_net_record_save(&record, 0));

  bfpilot_smb_record_t smb = {.label = "Owned SMB fixture", .encrypt = 2, .user = "guest"};
  if (move_smb || smb_target) {
    const char *user = getenv("BFPILOT_TEST_SMB_USER");
    const char *password = getenv("BFPILOT_TEST_SMB_PASSWORD");
    if (user) snprintf(smb.user, sizeof(smb.user), "%s", user);
    if (password) snprintf(smb.password, sizeof(smb.password), "%s", password);
    snprintf(smb.server, sizeof(smb.server), "%s", argv[move_smb ? 9 : 10]);
    assert(!bfpilot_smb_save(&smb, password != NULL));
  }
  bfpilot_net_record_t target = {.label = "Owned network destination"};
  if (ftp_target || dav_target) {
    snprintf(target.protocol, sizeof(target.protocol), "%s", protocol);
    snprintf(target.server, sizeof(target.server), "%s", argv[10]);
    if (ftp_target) {
      snprintf(target.base, sizeof(target.base), "%s", record.base);
      snprintf(target.user, sizeof(target.user), "%s", record.user);
      snprintf(target.password, sizeof(target.password), "%s", record.password);
    } else {
      snprintf(target.base, sizeof(target.base), "/");
    }
    assert(!bfpilot_net_record_save(&target, 0));
  }
  struct copy_arg copy = {.ftp_publish = !move_network || ftp_target,
                          .is_move = move_local || move_smb || move_network};
  int length;
  if (move_local)
    length = snprintf(copy.src, sizeof(copy.src), "%s", argv[5]);
  else if (move_smb)
    length = snprintf(copy.src, sizeof(copy.src), "/smb/%s/owned%s", smb.id, argv[5]);
  else
    length = snprintf(copy.src, sizeof(copy.src), "/net/%s%s", record.id, argv[5]);
  assert(length > 0 && (size_t)length < sizeof(copy.src));
  if (ftp_target || dav_target)
    length = snprintf(copy.dst, sizeof(copy.dst), "/net/%s%s", target.id, argv[6]);
  else if (smb_target)
    length = snprintf(copy.dst, sizeof(copy.dst), "/smb/%s/owned%s", smb.id, argv[6]);
  else if (move_network)
    length = snprintf(copy.dst, sizeof(copy.dst), "%s", argv[6]);
  else
    length = snprintf(copy.dst, sizeof(copy.dst), "/net/%s%s", record.id, argv[6]);
  assert(length > 0 && (size_t)length < sizeof(copy.dst));

  assert(job_begin(copy.is_move ? "move" : "copy"));
  int rc = remote_copy_run(&copy);
  printf("rc=%d files=%d current=%s detail=%s\n", rc, atomic_load(&g_job.done_files), g_job.current, g_job.error);
  fflush(stdout);
  assert(rc == -atoi(argv[7]));
  if (move_smb || smb_target) assert(!bfpilot_smb_remove(smb.id));
  if (ftp_target || dav_target) assert(!bfpilot_net_record_remove(target.id));
  bfpilot_net_record_clear(&target);
  assert(!bfpilot_net_record_remove(record.id));
  bfpilot_net_record_clear(&record);
  return 0;
}
