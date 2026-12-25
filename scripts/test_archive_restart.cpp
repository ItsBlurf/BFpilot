/* See test_archive_restart.sh. Every state must leave file jobs possible again,
 * except while a helper from before may still be extracting. */
#include "../src/archive_worker.cpp"
#undef NDEBUG
#include <cassert>
extern "C" void bfpilot_log(const char *, ...) {}
extern "C" int bfpilot_launch_packed_payload(const unsigned char *, size_t, const char *) { return -ECONNREFUSED; }
static const char *const stage = "/data/BFpilot/staging/extract-7-1-1-0";
static void put(const std::string &path, const std::string &text) {
  FILE *f = fopen(path.c_str(), "wb");
  assert(f && fwrite(text.data(), 1, text.size(), f) == text.size() && !fclose(f));
}
static bool there(const std::string &path) { struct stat st; return !lstat(path.c_str(), &st); }
int main(int, char **argv) {
  const std::string state = argv[1], batch = BFPILOT_ARCHIVE_DIR "/batch";
  assert(MkdirAll(BFPILOT_ARCHIVE_DIR) && MkdirAll("/data/out") && MkdirAll("/data/BFpilot/staging"));
  put("/data/a.rar", "Rar!");
  assert(!mkdir(stage, 0700)); put(std::string(stage) + "/half", "half");
  put(BFPILOT_ARCHIVE_JOB, "source=/data/a.rar\ndestination=/data/out/a\npassword=\nthreads=0\nnice=4\n"
                           "cleanupPartial=1\nmerge=0\nrequestId=b1-0\n");
  put(BFPILOT_ARCHIVE_STATUS, "{\"ok\":true,\"state\":\"running\",\"requestId\":\"b1-0\"}");
  bfab_item_t item = {}; bfab_job_t job = {}; bfab_event_t begin = {};
  strcpy(item.source, "/data/a.rar"); strcpy(item.destination, "/data/out/a");
  strcpy(job.id, "b1"); strcpy(begin.id, "b1");
  job.items = &item; job.count = 1; job.state = BFAB_PREPARED; job.revision = 1;
  begin.sequence = 2; begin.kind = BFAB_BEGIN;
  int dir = bfab_store_open(batch.c_str());
  assert(dir >= 0 && !bfab_store_publish(dir, &job) && !bfab_store_append(dir, &job, &begin) && !close(dir));
  g_status.source = item.source; g_status.destination = item.destination; g_status.stage = stage;
  if(state != "manifest" && state != "events" && state != "both") assert(!SaveActiveFullArchive(4711));
  if(state == "published") assert(!rename(stage, "/data/out/a"));
  if(state == "other-device") { assert(!rename(stage, "/data/BFpilot/staging/x") && !mkdir(stage, 0700)); }
  if(state == "manifest") put(batch + "/manifest.bin", std::string(300, '\0'));
  if(state == "both") { put(batch + "/manifest.bin", std::string(300, '\0')); put(BFPILOT_ARCHIVE_STATUS, std::string(200, '\0')); }
  if(state == "events") assert(!unlink((batch + "/b1.events").c_str()));
  if(state == "helper") { /* alive, but not answering */
    int fd = open("/system_tmp/bfpilot-7zip.lock", O_RDWR | O_CREAT, 0600);
    assert(fd >= 0 && !flock(fd, LOCK_EX));
  }
  g_full_marker_pending = false; g_status = WorkerStatus();
  assert(!bfpilot_archive_start_daemon());
  sleep(2);
  const bool busy = g_archive_busy.load() || bfpilot_archive_batch_busy();
  std::string status; assert(ReadSmallFile(BFPILOT_ARCHIVE_STATUS, status, 32768));
  bool ok = status.find("\"state\":\"error\"") != std::string::npos && !there(state == "published" ? "/data/out/b" : "/data/out/a");
  if(state == "helper") ok = ok && busy && there(BFPILOT_FULL_ACTIVE) && there(std::string(stage) + "/half");
  else ok = ok && !busy && !there(BFPILOT_FULL_ACTIVE);
  if(state == "reboot") ok = ok && !there(stage);              /* the user asked for that cleanup */
  if(state == "published") ok = ok && there("/data/out/a/half"); /* never deleted */
  if(state == "other-device") ok = ok && there(stage) && there(BFPILOT_FULL_ACTIVE ".held");
  if(state == "manifest" || state == "events" || state == "both") ok = ok && there(batch + "/damaged.bin") && !there(batch + "/manifest.bin");
  if(state != "helper") { /* and the next queue starts */
    strcpy(job.id, "b2"); job.state = BFAB_PREPARED; job.revision = 1; job.next = 0; item.state = BFAB_PENDING;
    ok = ok && !bfpilot_archive_batch_start(&job);
  }
  printf("%s %s\n", ok ? "PASS" : "FAIL", state.c_str());
  (void)bfpilot_archive_stop_daemon();
  return !ok;
}
