/* BFpilot - private archive jobs and output path handling. */
#pragma once

#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

namespace archive_job {

static std::string Trim(const std::string &text) {
  const char blanks[] = " \r\n\t\v\f";
  const size_t first = text.find_first_not_of(blanks);
  if(first == std::string::npos) return {};
  return text.substr(first, 1 + text.find_last_not_of(blanks) - first);
}

/* Only the key and option syntax use whitespace trimming. Paths, passwords
 * and IDs may contain spaces or '=' and are passed through unchanged. */
static bool NextField(const std::string &job, size_t &cursor,
                      std::string &key, std::string &value) {
  while(cursor < job.size()) {
    const size_t start = cursor;
    cursor = job.find('\n', start);
    if(cursor == std::string::npos) cursor = job.size();
    size_t end = cursor;
    if(cursor < job.size()) ++cursor;
    if(end > start && job[end - 1] == '\r') --end;
    const char *line = job.data() + start;
    const char *eq = static_cast<const char *>(memchr(line, '=', end - start));
    if(!eq) continue;
    key = Trim(std::string(line, eq - line));
    if(key.empty() || key[0] == '#' || key[0] == ';') continue;
    value.assign(eq + 1, job.data() + end);
    return true;
  }
  return false;
}

/* Read one bounded regular file. A short read or an oversized control file
 * must not turn an incomplete request into a valid extraction job. */
static bool ReadSmallFile(const std::string &path, std::string &text, size_t limit) {
  int fd = open(path.c_str(), O_RDONLY | O_NONBLOCK | O_NOFOLLOW);
  if(fd == -1) return false;
  struct stat st;
  int error = 0;
  if(fstat(fd, &st)) error = errno;
  else if(!S_ISREG(st.st_mode) || st.st_size < 0) error = EINVAL;
  else if(static_cast<unsigned long long>(st.st_size) > limit) error = EFBIG;
  if(!error) {
    text.resize(static_cast<size_t>(st.st_size));
    size_t offset = 0;
    while(offset < text.size()) {
      const ssize_t got = read(fd, &text[offset], text.size() - offset);
      if(got > 0) offset += static_cast<size_t>(got);
      else if(got == 0 || errno != EINTR) { error = got ? errno : EIO; break; }
    }
  }
  if(close(fd) && !error) error = errno;
  if(!error) return true;
  text.clear();
  errno = error;
  return false;
}

static std::string BaseName(const std::string &path) {
  const char *separator = strrchr(path.c_str(), '/');
  return separator ? separator + 1 : path.c_str();
}

static std::string DirName(std::string path) {
  const size_t last = path.rfind('/');
  if(last == std::string::npos) return ".";
  path.resize(last ? last : 1);
  return path;
}

static std::string JoinPath(std::string parent, const std::string &child) {
  if(parent.empty() || child.empty() || child.front() == '/') return child;
  if(parent.back() != '/') parent.push_back('/');
  return parent.append(child);
}

static bool PathExists(const std::string &path) {
  struct stat entry;
  return lstat(path.c_str(), &entry) == 0;
}

static bool IsDirPath(const std::string &path) {
  struct stat entry;
  if(lstat(path.c_str(), &entry)) return false;
  if(S_ISDIR(entry.st_mode)) return true;
  errno = ENOTDIR;
  return false;
}

/* Check each prefix before descending, including pre-existing directories.
 * Reuse one string for every prefix so deep paths stay cheap. */
static bool MkdirAll(std::string path) {
  for(size_t end = 1; end <= path.size(); ++end) {
    if(path[end - 1] == '/' || (end != path.size() && path[end] != '/')) continue;
    if(end < path.size()) path[end] = '\0';
    struct stat entry;
    if(lstat(path.c_str(), &entry) == 0) {
      if(!S_ISDIR(entry.st_mode)) { errno = ENOTDIR; return false; }
    } else {
      if(errno != ENOENT) return false;
      if(mkdir(path.c_str(), 0777) && (errno != EEXIST || !IsDirPath(path))) return false;
    }
    if(end < path.size()) path[end] = '/';
  }
  return true;
}
} // namespace archive_job
