/* Execute the production queue with a deterministic Sony boundary. This tests
 * batching/status/order, not licensed package acceptance or installation. */
#include <stdio.h>
#include <stdarg.h>
#include <unistd.h>
#include <stdatomic.h>
#include <sys/stat.h>
#include "../src/paths.h"
#include "../src/url_codec.h"
static char test_root[256], status_path[300], status_tmp[300], log_path[300];
#undef BFPILOT_DATA_DIR
#undef BFPILOT_PKG_STATUS_PATH
#undef BFPILOT_PKG_STATUS_TMP
#undef BFPILOT_PKG_LOG_PATH
#define BFPILOT_DATA_DIR test_root
#define BFPILOT_PKG_STATUS_PATH status_path
#define BFPILOT_PKG_STATUS_TMP status_tmp
#define BFPILOT_PKG_LOG_PATH log_path
#include "../src/pkg_install.c"
#ifdef BFPILOT_NATIVE_TEST
#include <ps5/payload.h>
#endif
static atomic_int calls;
static atomic_int release_submission;
static int reject, wrong_order, pause_only;
static atomic_int finish_during_validation;
static bfpilot_pkg_outcome_t reject_outcome;
static char api_status[4096];
static int http_error;

int websrv_send(int fd, int code, const char *mime, const void *body, size_t size) {
  (void)fd;
  if(code != 200 || strcmp(mime, "application/json") || size >= sizeof(api_status)) return -1;
  memcpy(api_status, body, size);
  api_status[size] = 0;
  return 0;
}
int websrv_send_text(int fd, int code, const char *mime, const char *body) {
  return websrv_send(fd, code, mime, body, strlen(body));
}
int websrv_send_error_json(int fd, int code, const char *message) {
  (void)fd; (void)message;
  http_error = code;
  return -1;
}
int websrv_get_query_arg(const http_request_t *req, const char *name,
                         char *out, size_t out_size) {
  return bfpilot_form_arg(req->query, name, out, out_size);
}
void bfpilot_log(const char *fmt, ...) { (void)fmt; }
void bfpilot_notify(const char *title, const char *message) { (void)title; (void)message; }
int bfpilot_pkg_file_validate(const char *path, bfpilot_pkg_file_info_t *info, char *error, size_t cap) {
  (void)error; (void)cap; memset(info, 0, sizeof(*info)); info->size = 4096;
  if(atomic_exchange(&finish_during_validation, 0)) {
    /* An overlapping selection finishes validation just after item 5. */
    atomic_store(&release_submission, 1);
    for(int wait = 0; wait < 5000 && bfpilot_pkg_is_busy(); wait++) usleep(1000);
  }
  snprintf(info->content_id, sizeof(info->content_id), "TEST-%s", base_name(path));
  return 0;
}
int bfpilot_pkg_file_is_system(const bfpilot_pkg_file_info_t *info) { (void)info; return 0; }
int bfpilot_appinst_install_pkg(const char *path, const char *name, bfpilot_appinst_result_t *result) {
  (void)name; memset(result, 0, sizeof(*result));
  int index = atomic_fetch_add(&calls, 1), actual = -1;
  sscanf(base_name(path), "part-%d.pkg", &actual);
  if(actual != index) wrong_order = 1;
  usleep(2000);
  result->used_embedded_worker = 1;
  if(index == reject) {
    while(!atomic_load(&release_submission)) usleep(1000);
    if(pause_only) return 0;
    result->pkg_outcome = reject_outcome;
    return reject_outcome == BFPILOT_PKG_OUTCOME_KNOWN ? -EIO : -ETIMEDOUT;
  }
  return 0;
}

static void read_status(char *status, size_t capacity) {
  status[0] = 0;
  FILE *file = fopen(status_path, "rb");
  if(file) {
    size_t size = fread(status, 1, capacity - 1, file);
    status[size] = 0;
    fclose(file);
  }
}

static void reopen_queue(void) {
  close(g_pkg_owner);
  close(g_pkg_directory);
  g_pkg_owner = -1;
  g_pkg_directory = -1;
  free(g_pkg_queue.items);
  memset(&g_pkg_queue, 0, sizeof(g_pkg_queue));
}
int main(void) {
#ifdef BFPILOT_NATIVE_TEST
  snprintf(test_root, sizeof(test_root), "/data/test/bfpilot-pkg-queue-r3");
#else
  snprintf(test_root, sizeof(test_root), "/tmp/bfpilot-queue-%ld", (long)getpid());
#endif
  if(mkdir(test_root, 0700) != 0) return 2;
  snprintf(status_path,sizeof(status_path),"%s/status.json",test_root);
  snprintf(status_tmp,sizeof(status_tmp),"%s/status.tmp",test_root);
  snprintf(log_path,sizeof(log_path),"%s/queue.log",test_root);
  char report_path[300];snprintf(report_path,sizeof(report_path),"%s/results.txt",test_root);
#ifdef BFPILOT_NATIVE_TEST
  FILE *out=fopen(report_path,"wx");
#else
  FILE *out=stdout;
#endif
  if(!out)return 3;
  char names[21][100], error[256]; const char *paths[21];
  for(int i=0;i<21;i++){snprintf(names[i],sizeof(names[i]),"/data/test/part-%d.pkg",i);paths[i]=names[i];}
  int failures=0;
  const http_request_t request = {0};
  bfpilot_pkg_admission_t admission;
  char ack[BFPILOT_PKG_QUEUE_ID_CAPACITY] = "";
  atomic_store(&release_submission, 1);
  for(int run=0;run<2;run++) {
    reject=run==0?-1:12;wrong_order=0;atomic_store(&calls,0);
    int rc=bfpilot_pkg_install_start(paths,21,NULL,&admission,error,sizeof(error));
    for(int wait=0;wait<10000 && bfpilot_pkg_is_busy();wait++)usleep(1000);
    char status[4096]; read_status(status,sizeof(status));
    const char *state=run==0?"\"state\":\"accepted\"":"\"state\":\"completed_with_errors\"";
    const char *counts=run==0?"\"submitted\":21,\"completed\":0,\"failed\":0":"\"submitted\":20,\"completed\":0,\"failed\":1";
    int pass=rc==0 && admission.added==21 && !bfpilot_pkg_is_busy() && atomic_load(&calls)==21 && !wrong_order && strstr(status,state) && strstr(status,counts) && strstr(status,"\"busy\":false") && strstr(status,"\"packageCount\":21");
    pass = pass && bfpilot_pkg_status_request(&request) == 0 && !strcmp(api_status, status);
    fprintf(out,"%s 21-item %s queue preserves order/counts and submission semantics\n",pass?"PASS":"FAIL",run==0?"accepted":"mixed-result");
    if(!pass){failures++;fprintf(out,"DETAIL rc=%d calls=%d status=%s\n",rc,atomic_load(&calls),status);}
  }

  http_request_t page_request = {0};
  snprintf(page_request.query, sizeof(page_request.query), "id=%s&offset=16", admission.id);
  int second_page = bfpilot_pkg_results_request(&page_request) == 0 &&
      strstr(api_status, "\"offset\":16,\"previousOffset\":0,\"nextOffset\":null") &&
      strstr(api_status, ":17\",\"position\":17") && strstr(api_status, ":21\",\"position\":21") &&
      !strstr(api_status, ":16\",\"position\":16");
  snprintf(page_request.query, sizeof(page_request.query), "id=stale&offset=16");
  int wrong_generation = bfpilot_pkg_results_request(&page_request) == -1 && http_error == 409;
  snprintf(page_request.query, sizeof(page_request.query), "offset=2049");
  int wrong_offset = bfpilot_pkg_results_request(&page_request) == -1 && http_error == 400;
  int pages_ok = second_page && wrong_generation && wrong_offset;
  fprintf(out, "%s package results paginate by generation and reject invalid cursors\n",
          pages_ok ? "PASS" : "FAIL");
  failures += !pages_ok;

  /* Issue #20: item two is still waiting on the worker. A status file
   * failure must never show the result of an earlier queue as today's. */
  reject = 1;
  pause_only = 1;
  wrong_order = 0;
  atomic_store(&calls, 0);
  atomic_store(&release_submission, 0);
  int blocked_status = !mkdir(status_tmp, 0700);
  int start5 = bfpilot_pkg_install_start(paths, 5, NULL, &admission, error, sizeof(error));
  snprintf(ack, sizeof(ack), "%s", admission.id);
  for(int wait = 0; wait < 5000 && atomic_load(&calls) < 2; wait++) usleep(1000);
  int waiting = blocked_status && !start5 && atomic_load(&calls) == 2 && bfpilot_pkg_is_busy();
  for(int poll = 0; poll < 3 && waiting; poll++) {
    waiting = !bfpilot_pkg_status_request(&request) && strstr(api_status, ack) &&
        strstr(api_status, "\"busy\":true") && strstr(api_status, "\"currentIndex\":2") &&
        strstr(api_status, "\"packageCount\":5") && strstr(api_status, "\"submitted\":1") &&
        strstr(api_status, "part-1.pkg") && atomic_load(&calls) == 2;
  }
  atomic_store(&finish_during_validation, 1);
  int duplicate = bfpilot_pkg_install_start(paths, 5, NULL, &admission, error, sizeof(error));
  atomic_store(&release_submission, 1);
  for(int wait = 0; wait < 5000 && bfpilot_pkg_is_busy(); wait++) usleep(1000);
  int ended = !bfpilot_pkg_is_busy() && !bfpilot_pkg_status_request(&request) &&
      strstr(api_status, ack) && strstr(api_status, "\"busy\":false") &&
      strstr(api_status, "\"state\":\"accepted\"") && strstr(api_status, "\"submitted\":5");
  int once = duplicate == -ESTALE && atomic_load(&calls) == 5 && !wrong_order;
  fprintf(out, "%s five-item queue shows item 2 then all five accepted despite blocked status writes\n",
          waiting && ended ? "PASS" : "FAIL");
  fprintf(out, "%s slow overlapping selection cannot replay the completed queue\n", once ? "PASS" : "FAIL");
  failures += !(waiting && ended);
  failures += !once;
  if(blocked_status && rmdir(status_tmp)) failures++;

  /* A separate batch may still start. It must clear the unsaved snapshot. */
  wrong_order = 0;
  atomic_store(&calls, 0);
  atomic_store(&release_submission, 0);
  int first = bfpilot_pkg_install_start(paths, 2, NULL, &admission, error, sizeof(error));
  for(int wait = 0; wait < 5000 && atomic_load(&calls) < 2; wait++) usleep(1000);
  atomic_store(&finish_during_validation, 1);
  int distinct = bfpilot_pkg_install_start(paths + 2, 3, NULL, &admission, error, sizeof(error));
  atomic_store(&release_submission, 1);
  for(int wait = 0; wait < 5000 && bfpilot_pkg_is_busy(); wait++) usleep(1000);
  char saved_status[4096];
  read_status(saved_status, sizeof(saved_status));
  int separate = !first && !distinct && admission.added == 3 && !bfpilot_pkg_is_busy() &&
      atomic_load(&calls) == 5 && !wrong_order &&
      !bfpilot_pkg_status_request(&request) && !strcmp(api_status, saved_status) &&
      strstr(api_status, admission.id) && strstr(api_status, "\"submitted\":3");
  fprintf(out, "%s distinct delayed batch starts normally and status file recovers\n",
          separate ? "PASS" : "FAIL");
  failures += !separate;
  pause_only = 0;
  ack[0] = 0;

  reject = 1;
  wrong_order = 0;
  atomic_store(&calls, 0);
  atomic_store(&release_submission, 0);
  int started = bfpilot_pkg_install_start(paths, 3, NULL, &admission, error, sizeof(error));
  snprintf(ack, sizeof(ack), "%s", admission.id);
  for(int wait = 0; wait < 1000 && atomic_load(&calls) < 2; wait++) usleep(1000);
  const char *append[] = {paths[1], paths[3], paths[4]};
  int appended = bfpilot_pkg_install_start(append, 3, NULL, &admission, error, sizeof(error));
  int append_ok = !started && !appended && admission.added == 2 &&
      admission.count == 5 && !strcmp(ack, admission.id) &&
      bfpilot_pkg_results_request(&request) == 0 &&
      strstr(api_status, "\"state\":\"submitting\"") &&
      strstr(api_status, "\"state\":\"pending\"");
  atomic_store(&release_submission, 1);
  for(int wait=0;wait<10000 && bfpilot_pkg_is_busy();wait++)usleep(1000);
  append_ok = append_ok && !bfpilot_pkg_is_busy() && atomic_load(&calls) == 5 && !wrong_order;
  fprintf(out, "%s active queue appends in order and keeps duplicate item IDs\n",
          append_ok ? "PASS" : "FAIL");
  failures += !append_ok;
  ack[0] = 0;

  for(int run = -1; run < 2; run++) {
    reject = run < 0 ? 1 : 2;
    reject_outcome = run <= 0 ? BFPILOT_PKG_OUTCOME_UNCONFIRMED
                              : BFPILOT_PKG_OUTCOME_WORKER_TIMEOUT;
    wrong_order = 0;
    atomic_store(&calls, 0);
    atomic_store(&release_submission, 0);
    int rc = bfpilot_pkg_install_start(paths, 5, ack, &admission, error, sizeof(error));
    for(int wait = 0; wait < 5000 && atomic_load(&calls) < reject + 1; wait++) usleep(1000);
    char status[4096];
    const char *accepted = run < 0 ? "\"submitted\":1" : "\"submitted\":2";
    int active = rc == 0 && atomic_load(&calls) == reject + 1 && bfpilot_pkg_is_busy() &&
        bfpilot_pkg_status_request(&request) == 0 &&
        strstr(api_status, "\"state\":\"submitting\"") &&
        strstr(api_status, admission.id) &&
        strstr(api_status, "\"busy\":true") &&
        strstr(api_status, accepted) &&
        strstr(api_status, run < 0 ? "\"currentIndex\":2" : "\"currentIndex\":3") &&
        strstr(api_status, run < 0 ? "part-1.pkg" : "part-2.pkg");
    atomic_store(&release_submission, 1);
    for(int wait = 0; wait < 1000 && bfpilot_pkg_is_busy(); wait++) usleep(1000);
    read_status(status, sizeof(status));
    const char *unconfirmed = run <= 0 ? "\"unconfirmed\":1" : "\"unconfirmed\":0";
    const char *not_attempted = run == 0 ? "\"notAttempted\":2" : "\"notAttempted\":3";
    int stopped = !bfpilot_pkg_is_busy() && atomic_load(&calls) == reject + 1 &&
        !wrong_order && strstr(status, "\"state\":\"stopped\"") &&
        strstr(status, "\"busy\":false") && strstr(status, accepted) &&
        strstr(status, admission.id) &&
        strstr(status, "\"failed\":0") && strstr(status, unconfirmed) &&
        strstr(status, not_attempted) &&
        bfpilot_pkg_status_request(&request) == 0 && !strcmp(api_status, status);
    fprintf(out, "%s five-item queue identifies active package %d and stops after %s\n",
            active && stopped ? "PASS" : "FAIL", reject + 1,
            run <= 0 ? "unconfirmed submission" : "worker readiness timeout");
    if(!active || !stopped) {
      failures++;
      fprintf(out, "DETAIL rc=%d active=%d stopped=%d calls=%d status=%s\n",
              rc, active, stopped, atomic_load(&calls), status);
    }
    FILE *log = fopen(log_path, "r");
    char line[2048];
    int validated = 0, submitted = 0, item_result = 0, terminal = 0;
    while(log && fgets(line, sizeof(line), log)) {
      if(!strstr(line, admission.id)) continue;
      int current = strstr(line, run < 0 ? "item=2 " : "item=3 ") != NULL;
      validated |= current && strstr(line, "phase=validate bytes=");
      submitted |= current && validated && strstr(line, "phase=appinst-submit validationMs=");
      item_result |= current && submitted && strstr(line, "phase=item-result") &&
          strstr(line, "appInstMs=") && strstr(line, "journal=0");
      terminal |= item_result && strstr(line, "phase=terminal state=stopped") &&
          strstr(line, "unconfirmed=") && strstr(line, "elapsedMs=");
    }
    if(log) fclose(log);
    fprintf(out, "%s package log ties validation, submission, and terminal state to one queue\n",
            terminal ? "PASS" : "FAIL");
    failures += !terminal;
    if(run <= 0) {
      snprintf(ack, sizeof(ack), "%s", admission.id);
      reopen_queue();
      int stale = bfpilot_pkg_install_start(paths, 5, "stale", &admission, error, sizeof(error));
      int blocked = bfpilot_pkg_install_start(paths, 5, NULL, &admission, error, sizeof(error));
      int retained = stale == -ESTALE && blocked == -EALREADY && !strcmp(ack, admission.id) &&
          atomic_load(&calls) == reject + 1 && bfpilot_pkg_results_request(&request) == 0 &&
          strstr(api_status, ack) && strstr(api_status, "\"state\":\"unconfirmed\"") &&
          strstr(api_status, "\"state\":\"unattempted\"") &&
          strstr(api_status, "\"state\":\"accepted\"");
      fprintf(out, "%s reload retains item results and rejects retry without the current acknowledgment\n",
              retained ? "PASS" : "FAIL");
      failures += !retained;
    }
  }

  int journal = openat(g_pkg_directory, "current.bin", O_RDWR);
  int truncated = journal >= 0 && g_pkg_queue.journal_size > 3 &&
      !ftruncate(journal, (off_t)g_pkg_queue.journal_size - 3);
  if(journal >= 0) close(journal);
  int calls_before = atomic_load(&calls);
  reopen_queue();
  int torn = truncated && bfpilot_pkg_results_request(&request) == 0 &&
      strstr(api_status, "\"state\":\"unconfirmed\"") &&
      strstr(api_status, "\"state\":\"unattempted\"") &&
      atomic_load(&calls) == calls_before && !bfpilot_pkg_is_busy();
  fprintf(out, "%s torn terminal event keeps earlier results, never replays\n", torn ? "PASS" : "FAIL");
  failures += !torn;

  journal = openat(g_pkg_directory, "current.bin", O_RDWR);
  int damaged = journal >= 0 && pwrite(journal, "XXXX", 4, 20) == 4;
  if(journal >= 0) close(journal);
  reopen_queue();
  int recovered = damaged && bfpilot_pkg_results_request(&request) == 0 && !g_pkg_store_error &&
      !faccessat(g_pkg_directory, "damaged.bin", F_OK, 0);
  reject = -1;
  wrong_order = 0;
  atomic_store(&calls, 0);
  recovered = recovered && !bfpilot_pkg_install_start(paths, 2, NULL, &admission, error, sizeof(error));
  for(int wait = 0; wait < 10000 && bfpilot_pkg_is_busy(); wait++) usleep(1000);
  recovered = recovered && atomic_load(&calls) == 2;
  fprintf(out, "%s a damaged journal is set aside and packages install again\n", recovered ? "PASS" : "FAIL");
  failures += !recovered;

  g_pkg_store_error = -EIO; /* as after a write that failed on a full drive */
  atomic_store(&calls, 0);
  int retried = !bfpilot_pkg_install_start(paths, 2, NULL, &admission, error, sizeof(error));
  for(int wait = 0; wait < 10000 && bfpilot_pkg_is_busy(); wait++) usleep(1000);
  retried = retried && atomic_load(&calls) == 2;
  fprintf(out, "%s a past storage error does not block later packages\n", retried ? "PASS" : "FAIL");
  failures += !retried;

  /* chmod -R 777 on the data folder: old records go aside, packages install again. */
  char store[300], held[400];
  snprintf(store, sizeof(store), "%s/pkg-queue", test_root);
  snprintf(held, sizeof(held), "%s/pkg-queue-held-%ld-0", test_root, (long)getpid());
  fchmodat(g_pkg_directory, "current.bin", 0777, 0);
  fchmodat(g_pkg_directory, ".owner", 0777, 0);
  chmod(store, 0777);
  int other_directory = -1, other_lock = -1;
  int busy_store = bfpilot_pkg_queue_open(store, &other_directory, &other_lock);
  struct stat mode;
  int kept = busy_store == -EWOULDBLOCK && other_lock < 0 && !stat(store, &mode) && (mode.st_mode & 0777) == 0777;
  reopen_queue();
  atomic_store(&calls, 0);
  int exposed = kept && !bfpilot_pkg_install_start(paths, 2, NULL, &admission, error, sizeof(error));
  for(int wait = 0; wait < 10000 && bfpilot_pkg_is_busy(); wait++) usleep(1000);
  char old_journal[500];
  snprintf(old_journal, sizeof(old_journal), "%s/pkg-queue/current.bin", held);
  exposed = exposed && atomic_load(&calls) == 2 && !stat(old_journal, &mode) &&
      !stat(store, &mode) && (mode.st_mode & 0777) == 0700;
  fprintf(out, "%s an exposed package queue is kept aside once no process holds it\n", exposed ? "PASS" : "FAIL");
  failures += !exposed;

  /* The same change while packages were being submitted, without a restart. */
  fchmodat(g_pkg_directory, "current.bin", 0777, 0);
  fchmodat(g_pkg_directory, ".owner", 0777, 0);
  chmod(store, 0777);
  g_pkg_store_error = -EACCES;
  atomic_store(&calls, 0);
  int during = !bfpilot_pkg_install_start(paths, 2, NULL, &admission, error, sizeof(error));
  for(int wait = 0; wait < 10000 && bfpilot_pkg_is_busy(); wait++) usleep(1000);
  char held_again[400];
  snprintf(held_again, sizeof(held_again), "%s/pkg-queue-held-%ld-1", test_root, (long)getpid());
  snprintf(old_journal, sizeof(old_journal), "%s/pkg-queue/current.bin", held_again);
  during = during && atomic_load(&calls) == 2 && !stat(old_journal, &mode) &&
      !stat(store, &mode) && (mode.st_mode & 0777) == 0700;
  fprintf(out, "%s a queue exposed during installation recovers without a restart\n", during ? "PASS" : "FAIL");
  failures += !during;

  const char *running_states[] = {"queued", "starting", "submitting"};
  for(size_t i = 0; i < sizeof(running_states) / sizeof(running_states[0]); i++) {
    int count_before = atomic_load(&calls);
    int saved = write_status(running_states[i], paths[2], "waiting for AppInst",
                             "TEST", "", 5, 2, 0, 20480, 3, 0, 0, 40, NULL, 0);
    char before[4096], after[4096];
    read_status(before, sizeof(before));
    int fetched = bfpilot_pkg_status_request(&request);
    read_status(after, sizeof(after));
    int pass = saved == 0 && fetched == 0 &&
        strstr(api_status, "\"state\":\"interrupted\",\"busy\":false") &&
        strstr(api_status, "\"lastKnown\":") && strstr(api_status, before) &&
        !strcmp(before, after) &&
        !bfpilot_pkg_is_busy() && atomic_load(&calls) == count_before;
    fprintf(out, "%s orphaned %s status is terminal and keeps the last known snapshot\n",
            pass ? "PASS" : "FAIL", running_states[i]);
    if(!pass) failures++;
  }

  paths[20]=paths[0];
  int rc=bfpilot_pkg_install_start(paths,21,NULL,&admission,error,sizeof(error));
  int pass=rc==-EINVAL && !bfpilot_pkg_is_busy();
  fprintf(out,"%s duplicate queue rejected without acquiring a lasting busy slot\nSUMMARY failures=%d\n",pass?"PASS":"FAIL",failures+!pass);
  failures+=!pass;
#ifdef BFPILOT_NATIVE_TEST
  fclose(out);payload_exit(failures!=0);
#else
  unlink(status_path);unlink(log_path);
  const char *old_files[] = {"current.bin", "damaged.bin", ".owner", ""};
  for(size_t i = 0; i < 4; i++) {
    snprintf(old_journal, sizeof(old_journal), "%s/pkg-queue/%s", held, old_files[i]);
    remove(old_journal);
    snprintf(old_journal, sizeof(old_journal), "%s/pkg-queue/%s", held_again, old_files[i]);
    remove(old_journal);
  }
  rmdir(held);
  rmdir(held_again);
  if(g_pkg_directory >= 0) {
    unlinkat(g_pkg_directory, "current.bin", 0);
    unlinkat(g_pkg_directory, "damaged.bin", 0);
    unlinkat(g_pkg_directory, ".owner", 0);
    close(g_pkg_owner);
    close(g_pkg_directory);
    char directory[300];
    snprintf(directory, sizeof(directory), "%s/pkg-queue", test_root);
    rmdir(directory);
  }
  rmdir(test_root);
#endif
  return failures!=0;
}
