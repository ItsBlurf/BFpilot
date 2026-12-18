// Host test: a failed write must fail the RAR job and must not leak into the
// next one. Usage: test_unrar_write_fail ARCHIVE OUT_DIR EXPECTED_BYTES
#include "../src/archive_rar.hpp"
#include "../src/archive_job_io.hpp"
#include <dirent.h>
#include <signal.h>
#include <stdlib.h>
#include <sys/resource.h>

extern "C" { int g_archive_cancel = 0;
void Ps5ArchiveInputSample(unsigned long long, unsigned long long) {}
void Ps5ArchiveOutputSample(unsigned long long, unsigned long long) {}
void Ps5ArchiveRarMtSample(unsigned, unsigned, unsigned, unsigned long long) {}
void Ps5ArchiveProgress64(unsigned long long, unsigned long long) {} }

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
  g_archive_cancel = 1;
  int stopped = bfpilot_rar::RunUnrarExtract(argv[1], argv[2], "", 1);
  g_archive_cancel = 0;
  int retry = bfpilot_rar::RunUnrarExtract(argv[1], argv[2], "", 2);
  int bad = stopped != RARX_USERBREAK || retry || !complete_file(argv[2], expected);
  fprintf(stderr, "job controls passed, cancel rc=%d, retry rc=%d\n", stopped, retry);
  for(rlim_t limit : {(rlim_t)0, (rlim_t)4096, (rlim_t)(5 * 1024 * 1024)}) {
    struct rlimit small = {limit, RLIM_INFINITY}, none = {RLIM_INFINITY, RLIM_INFINITY};
    setrlimit(RLIMIT_FSIZE, &small);
    int failed = bfpilot_rar::RunUnrarExtract(argv[1], argv[2], "", 2);
    setrlimit(RLIMIT_FSIZE, &none);
    int healthy = bfpilot_rar::RunUnrarExtract(argv[1], argv[2], "", 2);
    int whole = complete_file(argv[2], expected);
    fprintf(stderr, "limit=%llu failed rc=%d, next rc=%d, next size right=%d\n",
            (unsigned long long)limit, failed, healthy, whole);
    if(!failed || healthy || !whole) bad = 1;
  }
  return bad;
}
