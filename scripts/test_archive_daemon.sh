#!/usr/bin/env bash
# Host test: the archive thread's start and stop while another process holds its
# lock. Uses the real code from src/archive_worker.cpp with the rest stubbed.
set -euo pipefail
cd "$(dirname "$0")/.."
t=$(mktemp -d); trap 'rm -rf "$t"' EXIT
sed -n '/^static std::atomic<int> g_archive_daemon_running/,$p' src/archive_worker.cpp > "$t/daemon.inc"
cat > "$t/test.cpp" <<'C'
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>
#include <fcntl.h>
#include <pthread.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
static std::string dir;
#define BFPILOT_ARCHIVE_DIR dir.c_str()
#define BFPILOT_ARCHIVE_DAEMON_LOCK (dir + "/lock").c_str()
#define BFPILOT_ARCHIVE_STATUS "status"
#define BFPILOT_ARCHIVE_JOB "job"
#define BFPILOT_FULL_ACTIVE (dir + "/active").c_str()
static std::atomic<int> started(0), g_archive_busy(0), g_batch_safe_to_release(0), g_archive_daemon_exit(0);
static struct { bool helper_quiescent = true; } g_status;
static bool g_full_marker_pending;
static bool MkdirAll(const char *) { return true; }
template<class... A> static void LogLine(const char *, A...) {}
static void BatchInitialize() { started++; }
static bool BatchTick() { return false; }
static bool BatchOwnsJob(const std::string &) { return false; }
static bool bfpilot_archive_batch_busy() { return false; }
static bool RecoverActiveFullArchive() { return false; }
static bool ReadSmallFile(const char *, std::string &, size_t) { return false; }
static bool StatusLooksInterrupted(const std::string &) { return false; }
static void MarkInterruptedArchiveStatus(const std::string &) {}
static void BatchReplaceDamaged() {}
static int bfpilot_archive_run_prepared_job() { return 0; }
static std::atomic<int> idle_calls(0);
static void bfpilot_full_archive_stop_idle() { idle_calls++; }
#include "daemon.inc"
static int failures;
#define CHECK(x) do { if(!(x)) { printf("FAIL line %d: %s\n", __LINE__, #x); failures++; } } while(0)
static double now() { timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }
static int holder() {
  int fd = open(BFPILOT_ARCHIVE_DAEMON_LOCK, O_RDWR | O_CREAT, 0600);
  CHECK(fd >= 0 && !flock(fd, LOCK_EX | LOCK_NB));
  return fd;
}
int main(int, char **argv) {
  dir = argv[1];
  for(int delay = 0; delay < 300; delay += 20) {     /* stop at many moments of the wait */
    int fd = holder(), before = started;
    CHECK(!bfpilot_archive_start_daemon());
    usleep(delay * 1000);
    double t = now();
    CHECK(!bfpilot_archive_stop_daemon());
    CHECK(now() - t < 0.5 && started == before);     /* quick, and never began work */
    CHECK(flock(open(BFPILOT_ARCHIVE_DAEMON_LOCK, O_RDWR), LOCK_EX | LOCK_NB));  /* still the other's */
    close(fd);
  }
  for(int i = 0; i < 200; i++) {                     /* stop right after a free start */
    CHECK(!bfpilot_archive_start_daemon());
    if(i % 2) usleep(i * 10);
    CHECK(!bfpilot_archive_stop_daemon());
    int fd = holder(); close(fd);                    /* the lock was given back */
  }
  int fd = holder(), before = started;               /* the old owner leaves: work begins */
  CHECK(!bfpilot_archive_start_daemon());
  CHECK(bfpilot_archive_start_daemon() == -EALREADY);
  usleep(400 * 1000); CHECK(started == before);
  close(fd);
  usleep(600 * 1000); CHECK(started == before + 1);
  CHECK(!bfpilot_archive_stop_daemon());
  for(int hold = 0; hold < 4; hold++) {              /* the helper stays while an extraction is unfinished */
    g_status.helper_quiescent = hold != 1; g_full_marker_pending = hold == 2; g_archive_busy = hold == 3;
    idle_calls = 0;
    CHECK(!bfpilot_archive_start_daemon());
    usleep(600 * 1000);
    CHECK(!bfpilot_archive_stop_daemon());
    CHECK(hold ? idle_calls == 0 : idle_calls >= 2);
  }
  printf("archive daemon failures=%d\n", failures);
  return failures != 0;
}
C
for s in address,undefined thread; do
  g++ -std=c++11 -O1 -g -w -fsanitize=$s -I"$t" "$t/test.cpp" -pthread -o "$t/test"
  mkdir -p "$t/$s"; setarch "$(uname -m)" -R "$t/test" "$t/$s"
done
