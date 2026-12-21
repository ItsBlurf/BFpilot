/* Linker-wrapped I/O affects only this test executable, never the main ELF. */
#include <sys/statvfs.h>
static int test_statvfs(const char *path, struct statvfs *vfs);
#define statvfs(path, vfs) test_statvfs(path, vfs)
#include "../src/transfer.c"
__attribute__((weak)) void bfpilot_notify_job(const char *title, const char *detail, long elapsed_ms) { (void)title; (void)detail; (void)elapsed_ms; }
#undef statvfs
#ifdef BFPILOT_NATIVE_TEST
#include <ps5/payload.h>
#endif
static int fault, writes;
static int simulate_capacity;
static struct statvfs capacity;
static int test_statvfs(const char *path, struct statvfs *vfs) {
  if(!simulate_capacity) return statvfs(path, vfs);
  *vfs = capacity;
  return 0;
}
int __real_posix_fallocate(int, off_t, off_t);
int __real_fsync(int);
ssize_t __real_write(int, const void *, size_t);
int __wrap_posix_fallocate(int fd, off_t offset, off_t size) {
  if(fault==1)return ENOSPC;
  if(fault==3)return EOPNOTSUPP;
  return __real_posix_fallocate(fd,offset,size);
}
int __wrap_fsync(int fd) {
  if(fault==2){errno=EIO;return -1;}
  return __real_fsync(fd);
}
ssize_t __wrap_write(int fd, const void *buffer, size_t size) {
  writes++;
  if(fault==4)return 0;
  return __real_write(fd,buffer,size);
}
void bfpilot_log(const char *format, ...) {(void)format;}
int main(void) {
  char root[256];
#ifdef BFPILOT_NATIVE_TEST
  snprintf(root,sizeof(root),"/data/test/bfpilot-copy-controls-r1");
#else
  snprintf(root,sizeof(root),"/tmp/bfpilot-copy-controls-%ld",(long)getpid());
#endif
  if(mkdir(root,0700)!=0)return 2;
  char source[512],destination[512],result_path[512];
  snprintf(source,sizeof(source),"%s/input",root);
  snprintf(destination,sizeof(destination),"%s/output",root);
  snprintf(result_path,sizeof(result_path),"%s/results.txt",root);
#ifdef BFPILOT_NATIVE_TEST
  FILE *report=fopen(result_path,"wx");
#else
  FILE *report=stdout;
#endif
  if(!report)return 3;
  unsigned char pattern[4096];for(size_t i=0;i<sizeof(pattern);i++)pattern[i]=(unsigned char)i;
  FILE *file=fopen(source,"wb");if(!file)return 4;
  fwrite(pattern,1,sizeof(pattern),file);fclose(file);
  struct stat expected; if(lstat(source,&expected)!=0)return 5;
  const char *names[]={"normal final sync","preallocation ENOSPC aborts before write","final fsync EIO discards staging","unsupported preallocation falls back","zero write becomes space failure"};
  int failures=0;
  for(fault=0;fault<=4;fault++) {
    writes=0;g_job.error[0]=0;atomic_store(&g_job.cancel,0);errno=0;
    int rc=copy_file(source,destination,&expected),saved=errno;
    int success=(fault==0 || fault==3),pass=0;
    struct stat st;
    if(success) {
      unsigned char actual[4096];file=fopen(destination,"rb");
      pass=rc==0 && file && fread(actual,1,sizeof(actual),file)==sizeof(actual) && !memcmp(actual,pattern,sizeof(actual));
      if(file)fclose(file);
    } else {
      pass=rc!=0 && saved==(fault==2?EIO:ENOSPC) && lstat(destination,&st)!=0 && errno==ENOENT && (fault!=1 || writes==0);
    }
    fprintf(report,"%s %s rc=%d errno=%d writes=%d\n",pass?"PASS":"FAIL",names[fault],rc,saved,writes);
    if(!pass)failures++;
    unlink(destination);
  }
  fault = 0;
  simulate_capacity = 1;
  capacity.f_frsize = 65536;
  capacity.f_bavail = 2416;
  unsigned long long available;
  int small_space = check_free_space_for_bytes(root, 697072, &available);
  int fits = small_space == 0 && available == 158334976ULL &&
             check_free_space_for_bytes(root, available, NULL) == 0 &&
             check_free_space_for_bytes(root, available + 1, NULL) == 1;
  fprintf(report, "%s reported low space admits small/exact fits and rejects overflow\n",
          fits ? "PASS" : "FAIL");
  if(!fits) failures++;

  struct copy_walk_context copy = {.destination = destination, .selected = &expected};
  int rc = copy_entry(source, "", &expected, &copy);
  unsigned char actual[sizeof(pattern)];
  file = fopen(destination, "rb");
  int copied = rc == 0 && file &&
               fread(actual, 1, sizeof(actual), file) == sizeof(actual) &&
               !memcmp(actual, pattern, sizeof(actual));
  if(file) fclose(file);
  fprintf(report, "%s local copy completes on low-space destination\n",
          copied ? "PASS" : "FAIL");
  if(!copied) failures++;
  unlink(destination);

  capacity.f_bavail = 0;
  writes = 0;
  rc = copy_entry(source, "", &expected, &copy);
  struct stat absent;
  int rejected = rc == -ENOSPC && writes == 0 &&
                 lstat(destination, &absent) != 0 && errno == ENOENT;
  fprintf(report, "%s local copy rejects full destination before writing\n",
          rejected ? "PASS" : "FAIL");
  if(!rejected) failures++;
  unlink(source);
  fprintf(report,"SUMMARY failures=%d\n",failures);
#ifdef BFPILOT_NATIVE_TEST
  fclose(report);payload_exit(failures!=0);
#endif
  return failures!=0;
}
