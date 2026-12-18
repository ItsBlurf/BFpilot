// Host test: a failed write must fail the RAR job and must not leak into the
// next one. Usage: test_rars_write_fail ARCHIVE OUT_DIR EXPECTED_BYTES
#include "../third_party/wfm-7zip-helper/CPP/7zip/Bundles/WfmHelper/WfmEngine.h"
#include <atomic>
#include "../src/archive_job_io.hpp"
#include <dirent.h>
#include <signal.h>
#include <stdlib.h>
#include <sys/resource.h>

static std::atomic<bool> cancelled(false);
static uint64_t stop_at;
static int is_cancelled(void *) { return cancelled.load(); }
static void progress(void *, uint64_t done, uint64_t) {
  if (stop_at && done >= stop_at) cancelled.store(true);
}
static int extract(const char *input, const char *output, unsigned workers) {
  char message[256] = {};
  WfmEngineCallbacks cb = {nullptr, is_cancelled, progress, nullptr, workers};
  return WfmEngineExtract(input, output, "", true, &cb, message, sizeof(message));
}

static bool complete_file(const std::string &folder, off_t expected) {
  DIR *dir = opendir(folder.c_str());
  if(!dir) return false;
  bool whole = false;
  while(dirent *entry = readdir(dir)) {
    struct stat st;
    if(!lstat(archive_job::JoinPath(folder, entry->d_name).c_str(), &st) &&
       S_ISREG(st.st_mode) && st.st_size == expected) whole = true;
  }
  closedir(dir);
  return whole;
}

static bool job_controls(const std::string &output) {
  using namespace archive_job;
  std::string root = JoinPath(output, "control tests");
  std::string nested = JoinPath(root, "directory");
  std::string job = JoinPath(nested, "job.ini");
  std::string link = JoinPath(root, "link");
  if(DirName(job) != nested || BaseName(job) != "job.ini" || !MkdirAll(nested) ||
     !MkdirAll(nested + "/") || !IsDirPath(nested)) return false;
  const std::string data = ";skip=1\n #ignore=1\r\nsource=/my file.rar \r\n password = =abc= \nnice= 4";
  int fd = open(job.c_str(), O_CREAT | O_WRONLY | O_EXCL | O_NOFOLLOW, 0600);
  if(fd < 0 || write(fd, data.data(), data.size()) != (ssize_t)data.size() || close(fd)) return false;
  std::string key, value, text;
  size_t cursor = 0;
  bool ok = !ReadSmallFile(job, text, data.size() - 1) && errno == EFBIG &&
      ReadSmallFile(job, text, data.size()) && text == data &&
      NextField(text, cursor, key, value) && key == "source" && value == "/my file.rar " &&
      NextField(text, cursor, key, value) && key == "password" && value == " =abc= " &&
      NextField(text, cursor, key, value) && key == "nice" && Trim(value) == "4" &&
      !NextField(text, cursor, key, value);
  if(symlink("directory", link.c_str())) return false;
  ok = ok && !MkdirAll(link + "/escape") && !PathExists(nested + "/escape");
  if(unlink(link.c_str()) || symlink("directory/job.ini", link.c_str())) return false;
  ok = ok && !ReadSmallFile(link, text, data.size());
  return !unlink(link.c_str()) && !unlink(job.c_str()) && !rmdir(nested.c_str()) &&
         !rmdir(root.c_str()) && ok;
}

int main(int argc, char **argv) {
  if(argc != 4) return 2;
  const off_t expected = strtoll(argv[3], nullptr, 10);
  if(expected <= 0 || !job_controls(argv[2])) return 3;
  signal(SIGXFSZ, SIG_IGN);
  cancelled.store(true);
  int stopped = extract(argv[1], argv[2], 1);
  cancelled.store(false);
  stop_at = 1048576;
  int mid = extract(argv[1], argv[2], 4);
  stop_at = 0;
  cancelled.store(false);
  if(mid != WFM_ENGINE_CANCELED || complete_file(argv[2], expected)) return 4;
  int retry = extract(argv[1], argv[2], 2);
  int bad = stopped != WFM_ENGINE_CANCELED || retry || !complete_file(argv[2], expected);
  fprintf(stderr, "job controls passed, cancel rc=%d, retry rc=%d\n", stopped, retry);
  for(rlim_t limit : {(rlim_t)0, (rlim_t)4096, (rlim_t)(5 * 1024 * 1024)}) {
    struct rlimit small = {limit, RLIM_INFINITY}, none = {RLIM_INFINITY, RLIM_INFINITY};
    if (setrlimit(RLIMIT_FSIZE, &small)) return 5;
    int failed = extract(argv[1], argv[2], 2);
    if (setrlimit(RLIMIT_FSIZE, &none) || !complete_file(argv[2], expected)) return 6;
    int healthy = extract(argv[1], argv[2], 2);
    int whole = complete_file(argv[2], expected);
    fprintf(stderr, "limit=%llu failed rc=%d, next rc=%d, next size right=%d\n",
            (unsigned long long)limit, failed, healthy, whole);
    if(!failed || healthy || !whole) bad = 1;
  }
  return bad;
}
