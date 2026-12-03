/* Exercise the ordinary copy and move workers against an isolated FTP test server. */
#include <assert.h>
#include "../src/transfer.c"

void bfpilot_log(const char *format, ...) { (void)format; }

int main(int argc, char **argv) {
  assert(argc == 8 || (argc == 9 && !strcmp(argv[8], "move-local")));
  bfpilot_net_record_t record = {.protocol = "ftp", .label = "Owned FTP folder fixture"};
  snprintf(record.server, sizeof(record.server), "%s", argv[1]);
  snprintf(record.base, sizeof(record.base), "%s", argv[2]);
  snprintf(record.user, sizeof(record.user), "%s", argv[3]);
  snprintf(record.password, sizeof(record.password), "%s", argv[4]);
  assert(!bfpilot_net_record_save(&record, 0));

  struct copy_arg copy = {.ftp_publish = 1, .is_move = argc == 9};
  int length = copy.is_move ? snprintf(copy.src, sizeof(copy.src), "%s", argv[5]) :
                             snprintf(copy.src, sizeof(copy.src), "/net/%s%s", record.id, argv[5]);
  assert(length > 0 && (size_t)length < sizeof(copy.src));
  length = snprintf(copy.dst, sizeof(copy.dst), "/net/%s%s", record.id, argv[6]);
  assert(length > 0 && (size_t)length < sizeof(copy.dst));

  assert(job_begin(copy.is_move ? "move" : "copy"));
  int rc = remote_copy_run(&copy);
  printf("rc=%d files=%d detail=%s\n", rc, atomic_load(&g_job.done_files), g_job.error);
  assert(rc == -atoi(argv[7]));
  assert(!bfpilot_net_record_remove(record.id));
  bfpilot_net_record_clear(&record);
  return 0;
}
