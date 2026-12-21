/* Explicit local single-file resume only. Stage names identify the two paths,
 * never trusted contents. Refuse hard links, mismatches and changed sources. */
#define COPY_RESUME_MIN (64LL << 20)

static int copy_partial_path(const char *source, const char *target,
                             char *stage, size_t size) {
  unsigned char hash[SHA256_DIGEST_SIZE];
  CSha256 key;
  Sha256_Init(&key);
  Sha256_Update(&key, (const Byte *)source, strlen(source) + 1);
  Sha256_Update(&key, (const Byte *)target, strlen(target));
  Sha256_Final(&key, hash);
  char *leaf = strrchr(stage, '/');
  if(!leaf) return EINVAL;
  *leaf++ = 0;
  if(path_starts_with_root(source, stage) || path_starts_with_root(target, stage))
    return EINVAL;
  leaf[-1] = '/';
  if(size - (size_t)(leaf - stage) < sizeof("resume-.part") + sizeof(hash)*2)
    return ENAMETOOLONG;
  memcpy(leaf, "resume-", 7);
  for(size_t i = 0; i < sizeof(hash); i++)
    snprintf(leaf + 7 + 2*i, 3, "%02x", hash[i]);
  strcpy(leaf + 7 + 2*sizeof(hash), ".part");
  return 0;
}

static int copy_partial_read(int fd, unsigned char *buf, size_t count) {
  while(count) {
    ssize_t n = read(fd, buf, count);
    if(n < 0 && errno == EINTR) continue;
    if(n <= 0) return n < 0 ? errno : EIO;
    count -= (size_t)n;
    buf += n;
  }
  return 0;
}

/* Both descriptors finish exactly at the first byte still to write. */
static int copy_partial_compare(int in, int out, off_t count) {
  enum { BLOCK = 256 * 1024 };
  if(!count) return 0;
  if(lseek(in, 0, SEEK_SET) < 0 || lseek(out, 0, SEEK_SET) < 0) return errno;
  unsigned char *pair = malloc(2 * BLOCK);
  if(!pair) return ENOMEM;
  int error = 0;
  while(count > 0) {
    if(job_cancelled()) { error = ECANCELED; break; }
    size_t n = count < BLOCK ? (size_t)count : BLOCK;
    error = copy_partial_read(in, pair, n);
    if(!error) error = copy_partial_read(out, pair + BLOCK, n);
    if(error) break;
    if(memcmp(pair, pair + BLOCK, n)) { error = EINVAL; break; }
    count -= (off_t)n;
  }
  free(pair);
  return error;
}

static int copy_partial_stat(const char *path, dev_t device, struct stat *st) {
  if(lstat(path, st)) return errno;
  if(!S_ISREG(st->st_mode) || st->st_nlink != 1 || st->st_dev != device ||
     st->st_size < 0) return EINVAL;
  return 0;
}

/* A new stage is never preallocated: its length is the number of bytes
 * actually written, including when the previous process stopped abruptly. */
static int copy_partial_file(const struct copy_arg *a, const char *stage,
                             const struct stat *source, dev_t device,
                             struct stat *verified) {
  struct stat partial, now;
  int error = copy_partial_stat(stage, device, &partial);
  int existing = error == 0;
  if(error && error != ENOENT) return error;
  if(existing && (partial.st_size > source->st_size ||
                  remote_identity(&partial, source, 0))) return EINVAL;
  off_t prefix = existing ? partial.st_size : 0;
  unsigned long long left = (unsigned long long)(source->st_size - prefix);
  unsigned long long available;
  int space = check_free_space_for_bytes(a->dst, left, &available);
  if(space) return space < 0 ? errno : ENOSPC;
  int in = open(a->src, O_RDONLY | O_NOFOLLOW | O_NONBLOCK);
  if(in < 0) return errno;
  int out = -1;
  error = 0;
  if(fstat(in, &now)) error = errno;
  else if(!remote_identity(source, &now, 1)) error = EAGAIN;
  if(error) goto done;
  out = open(stage, O_RDWR | O_NOFOLLOW | O_NONBLOCK |
                    (existing ? 0 : O_CREAT | O_EXCL), 0600);
  if(out < 0) { error = errno; goto done; }
  if(fstat(out, &now)) error = errno;
  else if(!S_ISREG(now.st_mode) || now.st_dev != device || now.st_nlink != 1 ||
          now.st_size != prefix || (existing && !remote_identity(&partial, &now, 1)))
    error = EAGAIN;
  if(error) goto done;
  atomic_store(&g_job.total_files, 1);
  atomic_store(&g_job.total_bytes, (long)source->st_size);
  if(prefix) {
    job_set_current("Checking saved data");
    error = copy_partial_compare(in, out, prefix);
    if(error) goto done;
    if(fstat(out, &now)) { error = errno; goto done; }
    if(!remote_identity(&partial, &now, 1)) { error = EAGAIN; goto done; }
    atomic_store(&g_job.copied_bytes, (long)prefix);
  }
  job_set_current(a->src);
  int rc = 1;
  if(left >= BFPILOT_COPY_PIPELINE_MIN_SIZE)
    rc = copy_file_pipelined(in, &out, a->src, stage, left);
  if(rc == 1) rc = copy_file_serial(in, &out, a->src, stage, left);
  if(rc || fsync(out)) { error = errno ? errno : EIO; goto done; }
  atomic_fetch_add(&g_job.writeback_syncs, 1);
  error = copy_metadata(out, source);
  if(error) goto done;
  if(fstat(out, verified)) { error = errno; goto done; }
  if(verified->st_size != source->st_size || verified->st_nlink != 1 ||
     verified->st_dev != device) { error = EAGAIN; goto done; }
  /* A renewed exFAT writer can be write-only. Check the named file through
   * a fresh reader after any delayed close errors have been reported. */
  int closed = close(out);
  out = -1;
  if(closed) { error = errno; goto done; }
  out = open(stage, O_RDONLY | O_NOFOLLOW | O_NONBLOCK);
  if(out < 0) { error = errno; goto done; }
  if(fstat(out, &now)) { error = errno; goto done; }
  if(!remote_identity(verified, &now, 0) || now.st_size != verified->st_size ||
     now.st_nlink != 1) { error = EAGAIN; goto done; }
  *verified = now;
  job_set_current("Checking completed copy");
  error = copy_partial_compare(in, out, source->st_size);
  if(!error && fstat(in, &now)) error = errno;
  if(!error && !remote_identity(source, &now, 1)) error = EAGAIN;
done:
  if(close(in) && !error) error = errno;
  if(out >= 0 && close(out) && !error) error = errno;
  if(!error) error = copy_partial_stat(stage, device, &now);
  if(!error && !remote_identity(verified, &now, 1)) error = EAGAIN;
  if(!error) atomic_store(&g_job.done_files, 1);
  else atomic_store(&g_job.failed_files, 1);
  return error;
}
