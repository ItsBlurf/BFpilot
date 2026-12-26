/* Included by transfer.c after copy_arg. Reuses its serialized job owner and
 * telemetry, while keeping the existing local-only fast paths unchanged. */
#include "../third_party/unrar-ps5/lzma2601/C/Sha256.h"
#define REMOTE_MANIFEST_MAX (32U * 1024U * 1024U)
struct remote_record {
  char *relative;
  struct stat st;
  int staged;
  union {
    unsigned char digest[SHA256_DIGEST_SIZE];
    struct { dev_t device; ino_t inode; struct timespec modified, changed; } published;
  };
};
struct remote_manifest {
  struct remote_record *records;
  size_t count, capacity, names, longest_path;
};
struct remote_copy {
  bfpilot_io_t *source, *destination;
  const char *source_path, *stage, *final;
  int moving, stage_owned, move_dav_file, move_ftp_file, move_network_tree;
  int ftp_collection, local_guarded_move;
  struct remote_manifest manifest;
  size_t verified_count;
  int space_checked, space_known;
  unsigned long long space_available;
#ifdef BFPILOT_ENABLE_NET_READ
  char moved_etag[BFPILOT_NET_ETAG_MAX];
  int ftp_copy, ftp_overwrite, replacing_from_dav;
  struct stat local_output;
#endif
};
static int remote_cancelled(void *context) {
  (void)context;
  return job_cancelled();
}
static int remote_identity(const struct stat *a, const struct stat *b,
                           int contents) {
  return a->st_dev == b->st_dev && a->st_ino == b->st_ino &&
         (a->st_mode & S_IFMT) == (b->st_mode & S_IFMT) &&
         (!contents ||
          (a->st_size == b->st_size && a->st_mtim.tv_sec == b->st_mtim.tv_sec &&
           a->st_mtim.tv_nsec == b->st_mtim.tv_nsec &&
           (!S_ISREG(a->st_mode) || (a->st_ctim.tv_sec == b->st_ctim.tv_sec &&
                                      a->st_ctim.tv_nsec == b->st_ctim.tv_nsec))));
}
static int remote_record_add(struct remote_manifest *manifest, const char *relative,
                             const struct stat *st) {
  size_t bytes = strlen(relative) + 1, capacity = manifest->capacity;
  if (manifest->count == capacity)
    capacity = capacity ? capacity * 2 : 128;
  if (capacity > REMOTE_MANIFEST_MAX / sizeof(*manifest->records) ||
      bytes > REMOTE_MANIFEST_MAX - manifest->names ||
      capacity * sizeof(*manifest->records) >
          REMOTE_MANIFEST_MAX - manifest->names - bytes)
    return -E2BIG;
  if (capacity != manifest->capacity) {
    void *records = realloc(manifest->records, capacity * sizeof(*manifest->records));
    if (!records)
      return -ENOMEM;
    manifest->records = records;
    manifest->capacity = capacity;
  }
  char *name = strdup(relative);
  if (!name)
    return -ENOMEM;
  manifest->records[manifest->count++] = (struct remote_record){.relative = name, .st = *st};
  manifest->names += bytes;
  if (bytes - 1 > manifest->longest_path) manifest->longest_path = bytes - 1;
  return 0;
}
static int remote_record_compare(const void *a, const void *b) {
  return strcmp(((const struct remote_record *)a)->relative,
                ((const struct remote_record *)b)->relative);
}
static const struct remote_record *remote_record_lookup(const struct remote_manifest *manifest,
                                                         const char *relative) {
  size_t lo = 0, hi = manifest->count;
  while (lo < hi) {
    size_t mid = lo + (hi - lo) / 2;
    int order = strcmp(relative, manifest->records[mid].relative);
    if (!order)
      return &manifest->records[mid];
    if (order < 0)
      hi = mid;
    else
      lo = mid + 1;
  }
  return NULL;
}
static const struct stat *remote_record_find(const struct remote_manifest *manifest,
                                             const char *relative) {
  const struct remote_record *record = remote_record_lookup(manifest, relative);
  return record ? &record->st : NULL;
}

static void remote_manifest_free(struct remote_manifest *manifest) {
  for (size_t i = 0; i < manifest->count; i++)
    free(manifest->records[i].relative);
  free(manifest->records);
}
/* Files from this size are read and written at the same time. */
#define REMOTE_PIPE_MIN_SIZE (4 * 1024 * 1024)
static int remote_local_write(void *context, const unsigned char *data, size_t size) {
  while (size) {
    if (job_cancelled()) return -ECANCELED;
    size_t part = size < 1024U * 1024U ? size : 1024U * 1024U;
    ssize_t n = bfpilot_io_write(context, data, part);
    if (n <= 0) return n < 0 ? (int)n : -EIO;
    data += n;
    size -= (size_t)n;
    atomic_fetch_add(&g_job.written_bytes, (long)n);
    atomic_fetch_add(&g_job.copied_bytes, (long)n);
  }
  return 0;
}

#ifdef BFPILOT_ENABLE_NET_READ
struct remote_copy_input {
  bfpilot_io_file_t *file;
  const struct stat *expected;
  uint64_t identity;
  int guarded;
  CSha256 *digest;
};

static int remote_copy_verify_input(struct remote_copy_input *input) {
  struct stat observed;
  int rc;
  /* The read response itself matched the listing; another stat adds nothing. */
  if (!input->guarded && bfpilot_io_read_confirmed(input->file))
    return 0;
  if (input->guarded) {
    uint64_t identity;
    rc = bfpilot_io_source_fstat(input->file, &observed, &identity);
    if (!rc && identity != input->identity) rc = -ESTALE;
  } else {
    rc = bfpilot_io_fstat(input->file, &observed);
  }
  if (!rc && !remote_identity(input->expected, &observed, 1)) rc = -EAGAIN;
  return rc;
}

static ssize_t remote_copy_stream_read(void *buffer, size_t size, void *context) {
  if (job_cancelled()) return -ECANCELED;
  struct remote_copy_input *input = context;
  ssize_t count = bfpilot_io_read(input->file, buffer, size);
  if (count > 0) {
    atomic_fetch_add(&g_job.read_bytes, (long)count);
    atomic_fetch_add(&g_job.copied_bytes, (long)count);
    if (input->digest) Sha256_Update(input->digest, buffer, (size_t)count);
  }
  return count;
}

struct remote_stream_sink {
  bfpilot_io_file_t *out;
  CSha256 *digest;
  struct write_pipe *pipe;
};

static int remote_stream_write(void *context, const void *data, size_t size) {
  struct remote_stream_sink *sink = context;
  const unsigned char *bytes = data;
  atomic_fetch_add(&g_job.read_bytes, (long)size);
  if (sink->digest) Sha256_Update(sink->digest, bytes, size);
  if (sink->pipe) /* its own error follows when the pipe is closed */
    return write_pipe_add(sink->pipe, data, size) ? -EIO : 0;
  while (size) {
    ssize_t n = bfpilot_io_write(sink->out, bytes, size);
    if (n <= 0) return n < 0 ? (int)n : -EIO;
    bytes += n;
    size -= (size_t)n;
    atomic_fetch_add(&g_job.written_bytes, (long)n);
    atomic_fetch_add(&g_job.copied_bytes, (long)n);
  }
  return 0;
}

static int remote_copy_ftp_ready(void *context) {
  struct remote_copy_input *input = context;
  if (job_cancelled()) return -ECANCELED;
  unsigned char extra;
  ssize_t count = bfpilot_io_read(input->file, &extra, 1);
  if (count) return count < 0 ? (int)count : -EAGAIN;
  return remote_copy_verify_input(input);
}
#endif

static int remote_copy_file(struct remote_copy *copy, const char *source,
                            const char *destination,
                            const struct stat *expected, struct remote_record *record) {
  CSha256 digest;
  int verify_output = copy->moving || copy->move_ftp_file || copy->move_dav_file || copy->move_network_tree;
  if (verify_output) {
    if (!record) return -EINVAL;
    Sha256_Init(&digest);
  }
  bfpilot_io_file_t *in = NULL, *out = NULL;
  unsigned char *buffer = NULL;
  int rc = 0, created = 0, streamed = 0, server_copied = 0;
  if (expected->st_size < 0 ||
      expected->st_size > LONG_MAX - atomic_load(&g_job.total_bytes) ||
      atomic_load(&g_job.total_files) == INT_MAX)
    return -EOVERFLOW;
  atomic_fetch_add(&g_job.total_files, 1);
  atomic_fetch_add(&g_job.total_bytes, (long)expected->st_size);
  if (bfpilot_io_remote(copy->destination)) {
    /* Query once per owned job, then account for newly staged bytes. Avoid a
       network capacity round trip for every small file. Writes still enforce
       concurrent server changes and quotas when statvfs is unavailable. */
    if(!copy->space_checked) {
      bfpilot_io_space_t space;
      copy->space_checked=1;
      if(!bfpilot_io_space(copy->destination,bfpilot_io_root(copy->destination),&space)) {
        copy->space_known=1;copy->space_available=space.available;
      }
    }
    if(copy->space_known) {
      if((unsigned long long)expected->st_size>copy->space_available)return -ENOSPC;
      copy->space_available-=(unsigned long long)expected->st_size;
    }
  } else {
    char parent[1024];
    snprintf(parent, sizeof(parent), "%s", destination);
    char *slash = strrchr(parent, '/');
    if (slash == parent)
      slash[1] = 0;
    else if (slash)
      *slash = 0;
    int space = check_free_space_for_bytes(parent, expected->st_size, NULL);
    if (space)
      return space > 0 ? -ENOSPC : -errno;
  }
  struct stat opened;
#ifdef BFPILOT_ENABLE_NET_READ
  /* A plain network-to-local copy streams the file in one request
     (bfpilot_io_download), which must deliver exactly the listed size; it is
     then confirmed by the response (WebDAV Last-Modified) or by one stat
     (remote_copy_verify_input) instead of a stat before and after each 1 MiB
     ranged read. Keep version checks for moves, WebDAV replacements and server-side copies. */
  const int listed_read = bfpilot_io_is_network(copy->source) &&
      !bfpilot_io_remote(copy->destination) && !copy->moving && !copy->ftp_copy &&
      !copy->move_ftp_file && !copy->move_dav_file && !copy->move_network_tree &&
      !copy->local_guarded_move && !copy->replacing_from_dav && S_ISREG(expected->st_mode);
  int guarded_source = !listed_read && bfpilot_io_can_create_file(copy->source);
  uint64_t source_identity = 0;
  rc = listed_read ? bfpilot_io_open_listed(copy->source, source, expected, &in)
                   : bfpilot_io_open(copy->source, source, O_RDONLY, 0, &in);
  if (!rc && listed_read) {
    opened = *expected;
  } else
#else
  rc = bfpilot_io_open(copy->source, source, O_RDONLY, 0, &in);
#endif
  if (!rc) {
#ifdef BFPILOT_ENABLE_NET_READ
    if (guarded_source) {
      rc = bfpilot_io_source_fstat(in, &opened, &source_identity);
      if (rc == -ENOTSUP) {
        guarded_source = 0;
        rc = 0;
      }
    }
    if (!guarded_source)
#endif
      rc = bfpilot_io_fstat(in, &opened);
    if (!rc && !remote_identity(expected, &opened, 1))
      rc = -EAGAIN;
  }
#ifdef BFPILOT_ENABLE_NET_READ
  if (!rc && copy->move_dav_file) {
    rc = bfpilot_io_dav_source_etag(in, copy->moved_etag);
    if (rc)
      job_set_error("Moving between connections requires a strong WebDAV source revision. Copy the file instead.");
  }
  streamed = bfpilot_io_can_create_file(copy->destination);
  struct remote_copy_input input = {in, expected, source_identity, guarded_source,
                                    verify_output ? &digest : NULL};
  if (copy->ftp_copy)
    streamed = 1;
  if (!rc && copy->ftp_collection) {
    rc = bfpilot_io_store_ftp_member(copy->destination, copy->stage, destination,
                                     expected->st_size, remote_copy_stream_read,
                                     remote_cancelled, &input);
    if (!rc) {
      record->staged = 1;
      atomic_fetch_add(&g_job.written_bytes, (long)expected->st_size);
      rc = remote_copy_ftp_ready(&input);
    }
  } else if (!rc && copy->ftp_copy) {
    char retained[1024] = {0};
    job_set_current("Copying to an FTP staging folder");
    rc = bfpilot_io_store_named_ftp(copy->destination, destination, expected->st_size,
                                   remote_copy_stream_read, remote_cancelled, NULL,
                                   remote_copy_ftp_ready, copy->ftp_overwrite,
                                   &input, retained, sizeof(retained));
    if (!rc) {
      atomic_fetch_add(&g_job.written_bytes, (long)expected->st_size);
      job_set_current("Published FTP file");
    } else if (rc == -EINPROGRESS) {
      job_set_current(retained);
      job_set_error("FTP copy could not be confirmed. Check the destination and stage %s", retained);
    }
  }
  if (!rc && streamed && !copy->ftp_copy) {
    if (job_cancelled())
      rc = -ECANCELED;
    else {
      rc = guarded_source && !input.digest
               ? bfpilot_io_dav_copy_file(in, copy->destination, destination) : -ENOTSUP;
      server_copied = !rc;
      if (rc == -ENOTSUP)
        rc = bfpilot_io_store_new(copy->destination, destination, expected->st_size,
                                  remote_copy_stream_read, remote_cancelled, &input);
    }
    if (!rc) {
      created = 1;
      if (!strcmp(destination, copy->stage))
        copy->stage_owned = 1;
      if (server_copied)
        atomic_fetch_add(&g_job.copied_bytes, (long)expected->st_size);
      else
        atomic_fetch_add(&g_job.written_bytes, (long)expected->st_size);
      struct stat staged;
      rc = bfpilot_io_lstat(copy->destination, destination, &staged);
      if (!rc && (!S_ISREG(staged.st_mode) || staged.st_size != expected->st_size))
        rc = -EIO;
    } else if (rc == -EINPROGRESS) {
      bfpilot_log("network stage publication unconfirmed stage=%s", destination);
      job_set_error("WebDAV staged copy could not be confirmed. Check the retained stage: %s", destination);
      copy->stage_owned = 0;
    }
  }
#endif
  if (!rc && !streamed) {
    rc = bfpilot_io_open(copy->destination, destination,
                         O_WRONLY | O_CREAT | O_EXCL, 0600, &out);
    if (!rc) {
      created = 1;
      if (!strcmp(destination, copy->stage))
        copy->stage_owned = 1;
    }
  }
  if (!rc && !streamed && !server_copied) {
    bfpilot_io_read_ahead(in, expected->st_size);
    if (expected->st_size > 1024 * 1024) bfpilot_io_write_behind(out);
  }
  unsigned long long done = 0;
  struct write_pipe *pipe = NULL;
  const int local_fd = !rc && !streamed && !server_copied ? bfpilot_io_local_fd(out) : -1;
  int reserved = 0;
  if (local_fd >= 0 && expected->st_size >= REMOTE_PIPE_MIN_SIZE) {
    if ((unsigned long long)expected->st_size >= BFPILOT_COPY_PIPELINE_MIN_SIZE) {
      reserved = reserve_internal_output(local_fd, (unsigned long long)expected->st_size);
      if (reserved < 0) rc = -(errno ? errno : EIO);
    }
    if (!rc) pipe = write_pipe_open(remote_local_write, out);
  }
#ifdef BFPILOT_ENABLE_NET_READ
  if (!rc && !streamed && listed_read) {
    struct remote_stream_sink sink = {out, input.digest, pipe};
    rc = bfpilot_io_download(in, remote_stream_write, job_cancelled, &sink);
    if (!rc)
      done = (unsigned long long)expected->st_size;
  }
#endif
  while (!rc && pipe && done < (unsigned long long)expected->st_size) {
    size_t room;
    unsigned char *space = job_cancelled() ? NULL : write_pipe_space(pipe, &room);
    if (!space) {
      rc = job_cancelled() ? -ECANCELED : -EIO;
      break;
    }
    if (room > 1024U * 1024U) room = 1024U * 1024U;
    unsigned long long left = (unsigned long long)expected->st_size - done;
    ssize_t got = bfpilot_io_read(in, space, left < room ? (size_t)left : room);
    if (got <= 0) {
      rc = got < 0 ? (int)got : -EIO;
      break;
    }
    atomic_fetch_add(&g_job.read_bytes, (long)got);
    if (verify_output) Sha256_Update(&digest, space, (size_t)got);
    write_pipe_added(pipe, (size_t)got);
    done += (unsigned long long)got;
  }
  if (pipe) {
    /* A write error is the cause when reading only stopped because of it. */
    int write_rc = write_pipe_close(pipe, rc != 0);
    if (write_rc && (!rc || rc == -EIO)) rc = write_rc;
  }
  if (!rc && !streamed && done < (unsigned long long)expected->st_size) {
    buffer = malloc(1024U * 1024U);
    if (!buffer)
      rc = -ENOMEM;
  }
  while (!rc && !streamed && done < (unsigned long long)expected->st_size) {
    if (job_cancelled()) {
      rc = -ECANCELED;
      break;
    }
    size_t want = (unsigned long long)expected->st_size - done > 1024U * 1024U
                      ? 1024U * 1024U
                      : (size_t)((unsigned long long)expected->st_size - done);
    ssize_t got = bfpilot_io_read(in, buffer, want);
    if (got <= 0) {
      rc = got < 0 ? (int)got : -EIO;
      break;
    }
    atomic_fetch_add(&g_job.read_bytes, (long)got);
    if (verify_output) Sha256_Update(&digest, buffer, (size_t)got);
    size_t offset = 0;
    while (!rc && offset < (size_t)got) {
      if (job_cancelled()) {
        rc = -ECANCELED;
        break;
      }
      ssize_t n = bfpilot_io_write(out, buffer + offset, (size_t)got - offset);
      if (n <= 0) {
        rc = n < 0 ? (int)n : -EIO;
        break;
      }
      offset += (size_t)n;
      done += (unsigned long long)n;
      atomic_fetch_add(&g_job.written_bytes, (long)n);
      atomic_fetch_add(&g_job.copied_bytes, (long)n);
    }
  }
  int verify_after_copy = 1;
#ifdef BFPILOT_ENABLE_NET_READ
  verify_after_copy = !copy->ftp_copy;
#endif
  if (!rc && verify_after_copy && !server_copied) {
    unsigned char extra;
    ssize_t n = bfpilot_io_read(in, &extra, 1);
    if (n != 0)
      rc = n < 0 ? (int)n : -EAGAIN;
  }
  if (!rc && verify_after_copy) {
#ifdef BFPILOT_ENABLE_NET_READ
    rc = remote_copy_verify_input(&input);
#else
    rc = bfpilot_io_fstat(in, &opened);
    if (!rc && !remote_identity(expected, &opened, 1))
      rc = -EAGAIN;
#endif
  }
  /* A reserved file already has its length, so check the written bytes. */
  if (!rc && reserved > 0 && lseek(local_fd, 0, SEEK_CUR) != expected->st_size)
    rc = -EIO;
  if (!rc && !streamed)
    rc = bfpilot_io_chmod_file(out, 0777);
  if (!rc && !streamed) {
    rc = bfpilot_io_sync(out);
    if (!rc)
      atomic_fetch_add(&g_job.writeback_syncs, 1);
  }
  if (!rc && verify_output) {
    Sha256_Final(&digest, record->digest);
    record->staged = 1;
  }
#ifdef BFPILOT_ENABLE_NET_READ
  if (!rc && copy->local_guarded_move) {
    rc = bfpilot_io_fstat(out, &copy->local_output);
    if (!rc && copy->local_output.st_size != expected->st_size) rc = -EIO;
  }
#endif
  if (in) {
    int closed = bfpilot_io_close(in);
    if (!rc)
      rc = closed;
  }
  if (out) {
    int closed = bfpilot_io_close(out);
    if (!rc)
      rc = closed;
  }
  free(buffer);
  if (rc == -EAGAIN || rc == -ESTALE)
    job_set_error("source changed during transfer: %s", source);
  if (rc) {
    atomic_fetch_add(&g_job.failed_files, 1);
    if (created && !copy->move_network_tree && (!streamed || !copy->stage_owned))
      (void)bfpilot_io_remove(copy->destination, destination, 0);
  } else {
    atomic_fetch_add(&g_job.done_files, 1);
    atomic_fetch_add(&g_job.serial_files, 1);
  }
  return rc;
}
static int remote_copy_entry(const char *path, const char *relative,
                             const struct stat *st, void *context) {
  struct remote_copy *copy = context;
  char destination[1024];
  int rc;
  if (copy->ftp_collection && *relative &&
      !strcmp(path_basename(path), path_basename(copy->stage))) {
    job_set_error("The FTP staging directory appeared inside the source tree.");
    return -EINVAL;
  }
  if (*relative) {
    if (join_path_checked(destination, sizeof(destination), copy->stage,
                          relative) != 0)
      return -errno;
  } else
    snprintf(destination, sizeof(destination), "%s", copy->stage);
  struct remote_record *record = NULL;
  if (copy->moving || copy->ftp_collection || copy->move_ftp_file || copy->move_dav_file) {
    rc = remote_record_add(&copy->manifest, relative, st);
    if (rc) return rc;
    record = &copy->manifest.records[copy->manifest.count - 1];
  }
  job_set_current(path);
  if (S_ISDIR(st->st_mode)) {
    rc = *relative ? bfpilot_io_mkdir(copy->destination, destination, 0777) : 0;
    if (copy->ftp_collection) {
      if (!rc) record->staged = 1;
      if (rc == -ETIMEDOUT || rc == -EIO) return -EINPROGRESS;
    }
    return rc;
  }
  return remote_copy_file(copy, path, destination, st, record);
}
struct remote_remove {
  bfpilot_io_t *endpoint;
  struct remote_copy *copy;
  int progress, verify;
};
static int remote_remove_entry(const char *path, const char *relative,
                               const struct stat *st, void *context) {
  struct remote_remove *remove = context;
  struct stat current;
  int rc = bfpilot_io_lstat(remove->endpoint, path, &current);
  if (rc)
    return rc;
  if (!remote_identity(st, &current, S_ISREG(st->st_mode))) {
    job_set_error("source changed before removal: %s", path);
    return -EAGAIN;
  }
  if (remove->verify) {
    const struct stat *old = remote_record_find(&remove->copy->manifest, relative);
    if (!old || !remote_identity(old, &current, S_ISREG(old->st_mode))) {
      job_set_error("source changed before removal: %s", path);
      return -EAGAIN;
    }
  }
  if (remove->progress)
    job_set_current(path);
  rc = bfpilot_io_remove(remove->endpoint, path, S_ISDIR(current.st_mode));
  if (!rc && remove->progress)
    atomic_fetch_add(&g_job.done_files, 1);
  return rc;
}
static int remote_remove_tree(bfpilot_io_t *endpoint, const char *path,
                              int progress, struct remote_copy *verify) {
  struct remote_remove remove = {endpoint, verify, progress, verify != NULL};
  int rc =
      bfpilot_io_walk(endpoint, path, 1, remote_remove_entry,
                      progress || verify ? remote_cancelled : NULL, &remove);
  return rc == -ENOENT && !progress && !verify ? 0 : rc;
}
#ifdef BFPILOT_ENABLE_NET_READ
struct ftp_tree_delete {
  bfpilot_io_t *endpoint;
  struct remote_manifest manifest;
};
static int ftp_scan_delete_entry(const char *path, const char *relative,
                                 const struct stat *st, void *context) {
  struct ftp_tree_delete *job = context;
  job_set_current(path);
  return remote_record_add(&job->manifest, relative, st);
}

static int ftp_delete_entry(const char *path, const char *relative,
                            const struct stat *st, void *context) {
  struct ftp_tree_delete *job = context;
  if (job_cancelled()) return -ECANCELED;
  job_set_current(path);
  const struct stat *recorded = remote_record_find(&job->manifest, relative);
  if (!recorded || !remote_identity(recorded, st, S_ISREG(st->st_mode)))
    return -ESTALE;
  int rc = bfpilot_io_remove(job->endpoint, path, S_ISDIR(st->st_mode));
  if (!rc) atomic_fetch_add(&g_job.done_files, 1);
  return rc;
}

static int remote_ftp_delete_tree(bfpilot_io_t *endpoint, const char *path) {
  atomic_store(&g_job.total_known, 0);
  job_set_current(path);
  int rc = bfpilot_io_ftp_check_tree_path(endpoint, path, job_cancelled);
  if (rc) return rc;
  struct ftp_tree_delete job = {.endpoint = endpoint};
  rc = bfpilot_io_walk(endpoint, path, 0, ftp_scan_delete_entry, remote_cancelled, &job);
  if (!rc) {
    qsort(job.manifest.records, job.manifest.count, sizeof(*job.manifest.records), remote_record_compare);
    for (size_t i = 1; i < job.manifest.count; ++i) {
      if (!remote_record_compare(&job.manifest.records[i - 1], &job.manifest.records[i])) {
        rc = -EPROTO;
        break;
      }
    }
  }
  if (!rc) {
    atomic_store(&g_job.total_files, (int)job.manifest.count);
    atomic_store(&g_job.total_known, 1);
    rc = bfpilot_io_ftp_check_tree_path(endpoint, path, job_cancelled);
    if (!rc) rc = bfpilot_io_walk(endpoint, path, 1, ftp_delete_entry, remote_cancelled, &job);
  }
  remote_manifest_free(&job.manifest);
  if (!rc) atomic_store(&g_job.total_files, atomic_load(&g_job.done_files));
  return rc;
}
#endif

static int remote_verify_source(const char *path, const char *relative,
                                const struct stat *st, void *context) {
  struct remote_copy *copy = context;
  const struct stat *old = remote_record_find(&copy->manifest, relative);
  if (!old || !remote_identity(old, st, 1)) {
    job_set_error("source changed before transfer completion: %s", path);
    return -EAGAIN;
  }
  ++copy->verified_count;
  return 0;
}
static int remote_finish_move(struct remote_copy *copy) {
  qsort(copy->manifest.records, copy->manifest.count, sizeof(*copy->manifest.records),
        remote_record_compare);
  copy->verified_count = 0;
  job_set_current("Verifying moved source before cleanup");
  int rc = bfpilot_io_walk(copy->source, copy->source_path, 0, remote_verify_source,
                            remote_cancelled, copy);
  if (!rc && copy->verified_count != copy->manifest.count) {
    job_set_error("Source entries disappeared before move cleanup.");
    rc = -EAGAIN;
  }
  if (!rc)
    rc = remote_remove_tree(copy->source, copy->source_path, 0, copy);
  return rc;
}

static int remote_merge_entry(const char *path, const char *relative,
                              const struct stat *st, void *context) {
  struct remote_copy *copy = context;
  char target[1024];
  if (*relative) {
    if (join_path_checked(target, sizeof(target), copy->final, relative) != 0)
      return -errno;
  } else
    snprintf(target, sizeof(target), "%s", copy->final);
  struct stat existing;
  int rc = bfpilot_io_lstat(copy->destination, target, &existing);
  if (rc && rc != -ENOENT)
    return rc;
  if (!rc && ((existing.st_mode & S_IFMT) != (st->st_mode & S_IFMT)))
    return -EEXIST;
  if (S_ISDIR(st->st_mode))
    return rc == -ENOENT ? bfpilot_io_mkdir(copy->destination, target, 0777)
                         : 0;
  job_set_current(target);
  return bfpilot_io_rename(copy->destination, path, target, 1);
}
static int remote_validate_merge(const char *path, const char *relative,
                                 const struct stat *st, void *context) {
  (void)path;
  struct remote_copy *copy = context;
  char target[1024];
  if (*relative) {
    if (join_path_checked(target, sizeof(target), copy->final, relative) != 0)
      return -errno;
  } else
    snprintf(target, sizeof(target), "%s", copy->final);
  struct stat current;
  int rc = bfpilot_io_lstat(copy->destination, target, &current);
  if (rc == -ENOENT)
    return 0;
  if (rc)
    return rc;
  return (current.st_mode & S_IFMT) == (st->st_mode & S_IFMT) ? 0 : -EEXIST;
}
static int remote_stage(struct remote_copy *copy, const char *parent,
                        char *path, size_t capacity) {
  if (!bfpilot_io_remote(copy->destination))
    return bfpilot_stage_path_avoiding(
               parent, "network-copy",
               bfpilot_io_remote(copy->source) ? NULL : copy->source_path,
               path, capacity) == 0
               ? 0
               : -errno;
  char base[1024];
  if (join_path_checked(base, sizeof(base), bfpilot_io_root(copy->destination),
                        ".bfpilot-staging") != 0)
    return -errno;
  int rc = bfpilot_io_mkdirs(copy->destination, base, 0700);
  if (rc)
    return rc;
  static atomic_ulong sequence;
  char name[96];
  snprintf(name, sizeof(name), "copy-%ld-%ld-%lu", (long)getpid(),
           monotonic_ms(), atomic_fetch_add(&sequence, 1));
  return join_path_checked(path, capacity, base, name) == 0 ? 0 : -errno;
}

#ifdef BFPILOT_ENABLE_NET_READ
static int remote_connection_move(bfpilot_io_t *endpoint, const struct copy_arg *arg) {
  const int ftp = bfpilot_io_is_ftp(endpoint);
  if (ftp && !arg->ftp_publish) {
    job_set_error("Confirm publication by FTP server rename before moving.");
    return -ENOTSUP;
  }
  if (!ftp && (arg->ftp_publish || arg->overwrite ||
               !bfpilot_io_can_create_file(endpoint)))
    return -ENOTSUP;
  int rc = 0;
  char target[1024];
  struct stat source, destination;
  if (!rc && !strcmp(arg->src, bfpilot_io_root(endpoint)))
    rc = -EPERM;
  if (!rc && join_path_checked(target, sizeof(target), arg->dst,
                               path_basename(arg->src)) != 0)
    rc = -errno;
  if (!rc && path_is_same_or_child(arg->src, target))
    rc = -EINVAL;
  if (!rc)
    rc = bfpilot_io_lstat(endpoint, arg->src, &source);
  if (!rc && !S_ISREG(source.st_mode) && !S_ISDIR(source.st_mode))
    rc = -ENOTSUP;
  if (!rc)
    rc = bfpilot_io_lstat(endpoint, arg->dst, &destination);
  if (!rc && !S_ISDIR(destination.st_mode))
    rc = -ENOTDIR;
  if (!rc && job_cancelled())
    rc = -ECANCELED;
  if (!rc) {
    pthread_mutex_lock(&g_job.lock);
    snprintf(g_job.source, sizeof(g_job.source), "%s", arg->src);
    snprintf(g_job.destination, sizeof(g_job.destination), "%s", target);
    pthread_mutex_unlock(&g_job.lock);
    job_set_current(ftp ? "Moving within the FTP connection" :
                          "Moving within the WebDAV connection");
    if (ftp)
      rc = bfpilot_io_ftp_rename_approved(endpoint, arg->src, target, arg->overwrite, job_cancelled);
    else
      rc = bfpilot_io_rename(endpoint, arg->src, target, 0);
    if (rc == -EINPROGRESS || rc == -ETIMEDOUT || rc == -EIO)
      job_set_error("%s move could not be confirmed. Check both locations before retrying.",
                    ftp ? "FTP" : "WebDAV");
    if (!rc) {
      atomic_store(&g_job.total_files, 1);
      atomic_store(&g_job.done_files, 1);
      if (S_ISREG(source.st_mode)) {
        atomic_store(&g_job.total_bytes, (long)source.st_size);
        atomic_store(&g_job.copied_bytes, (long)source.st_size);
      }
    }
  }
  return rc;
}

static int remote_collection_stage(const char *parent, char *path, size_t capacity) {
  unsigned char nonce[BFPILOT_COLLECTION_STAGE_NONCE_BYTES];
  int rc = bfpilot_random_bytes(nonce, sizeof(nonce));
  if (rc)
    return rc;
  char name[sizeof(BFPILOT_COLLECTION_STAGE_PREFIX) + 2 * sizeof(nonce)] = BFPILOT_COLLECTION_STAGE_PREFIX;
  for (size_t i = 0; i < sizeof(nonce); ++i)
    snprintf(name + sizeof(BFPILOT_COLLECTION_STAGE_PREFIX) - 1 + i * 2, 3, "%02x", nonce[i]);
  return join_path_checked(path, capacity, parent, name) == 0 ? 0 : -errno;
}

static int remote_ftp_check_staged_entry(const struct remote_copy *copy,
                                         const char *relative, const struct stat *st) {
  if (!*relative && copy->ftp_collection)
    return S_ISDIR(st->st_mode) ? 0 : -ESTALE;
  const struct remote_record *item = remote_record_lookup(&copy->manifest, relative);
  if (!item || !item->staged || (st->st_mode & S_IFMT) != (item->st.st_mode & S_IFMT) ||
      (S_ISREG(item->st.st_mode) && st->st_size != item->st.st_size))
    return -ESTALE;
  return 0;
}

static int remote_ftp_verify_stage(const char *path, const char *relative,
                                   const struct stat *st, void *context) {
  (void)path;
  struct remote_copy *copy = context;
  int rc = remote_ftp_check_staged_entry(copy, relative, st);
  if (!rc) ++copy->verified_count;
  return rc;
}

static void remote_ftp_hash_bytes(void *context, const void *data, size_t size) {
  Sha256_Update(context, data, size);
}

static int remote_ftp_verify_moved_entry(const char *path, const char *relative,
                                         const struct stat *st, void *context) {
  struct remote_copy *copy = context;
  int rc = remote_ftp_check_staged_entry(copy, relative, st);
  if (!rc && S_ISREG(st->st_mode)) {
    const struct remote_record *record = remote_record_lookup(&copy->manifest, relative);
    CSha256 hash;
    Sha256_Init(&hash);
    rc = bfpilot_io_ftp_readback(copy->destination, path, st->st_size,
                                 remote_ftp_hash_bytes, job_cancelled, &hash);
    if (!rc) {
      unsigned char digest[SHA256_DIGEST_SIZE];
      Sha256_Final(&hash, digest);
      if (memcmp(digest, record->digest, sizeof(digest))) rc = -ESTALE;
    }
    if (!rc) {
      struct stat current;
      rc = bfpilot_io_lstat(copy->destination, path, &current);
      if (!rc && !remote_identity(st, &current, 1)) rc = -ESTALE;
    }
  }
  if (!rc) ++copy->verified_count;
  return rc;
}

static int remote_ftp_remove_staged_entry(const char *path, const char *relative,
                                         const struct stat *st, void *context) {
  struct remote_copy *copy = context;
  int rc = remote_ftp_check_staged_entry(copy, relative, st);
  if (rc) return rc;
  struct remote_remove remove = {.endpoint = copy->destination};
  return remote_remove_entry(path, relative, st, &remove);
}

static int remote_ftp_cleanup_stage(struct remote_copy *copy) {
  /* Inspect the whole stage before performing any mutation. A colliding
   * filename can be in the source manifest without a confirmed STOR/MKD. */
  int rc = bfpilot_io_walk(copy->destination, copy->stage, 0, remote_ftp_verify_stage,
                           NULL, copy);
  if (rc) return rc;
  return bfpilot_io_walk(copy->destination, copy->stage, 1, remote_ftp_remove_staged_entry,
                         NULL, copy);
}

static int remote_ftp_copy_collection(struct remote_copy *copy, const char *parent,
                                       char *stage, size_t capacity) {
  int rc = bfpilot_io_ftp_check_tree_path(copy->destination, parent, job_cancelled);
  if (!rc && bfpilot_io_is_ftp(copy->source))
    rc = bfpilot_io_ftp_check_tree_path(copy->source, copy->source_path, job_cancelled);
  if (!rc) rc = remote_collection_stage(parent, stage, capacity);
  if (!rc && job_cancelled()) rc = -ECANCELED;
  if (!rc) {
    rc = bfpilot_io_mkdir(copy->destination, stage, 0700);
    if (rc == -ETIMEDOUT || rc == -EIO) rc = -EINPROGRESS;
    copy->stage_owned = !rc;
  }
  if (!rc)
    rc = bfpilot_io_walk(copy->source, copy->source_path, 0, remote_copy_entry,
                         remote_cancelled, copy);
  if (copy->manifest.count) {
    qsort(copy->manifest.records, copy->manifest.count, sizeof(*copy->manifest.records),
          remote_record_compare);
    for (size_t i = 1; i < copy->manifest.count; ++i) {
      if (!remote_record_compare(&copy->manifest.records[i - 1], &copy->manifest.records[i])) {
        rc = -EPROTO;
        copy->stage_owned = 0;
        job_set_current(stage);
        job_set_error("FTP source contains duplicate names. Inspect the retained stage %s", stage);
        break;
      }
    }
  }
  if (!rc) {
    atomic_store(&g_job.total_known, 1);
    job_set_current("Checking the FTP copy source and staged folder");
    rc = bfpilot_io_walk(copy->source, copy->source_path, 0, remote_verify_source,
                         remote_cancelled, copy);
    if (!rc && copy->verified_count != copy->manifest.count) {
      job_set_error("Source entries disappeared before FTP folder publication.");
      rc = -EAGAIN;
    }
  }
  if (!rc) {
    copy->verified_count = 0;
    rc = bfpilot_io_walk(copy->destination, stage, 0, remote_ftp_verify_stage,
                         remote_cancelled, copy);
    if (!rc && copy->verified_count != copy->manifest.count) rc = -ESTALE;
    if (rc && rc != -ECANCELED) {
      job_set_current(stage);
      job_set_error("Could not verify the staged FTP tree. Inspect %s", stage);
      copy->stage_owned = 0;
    }
  }
  if (!rc) {
    job_set_current("Publishing the complete FTP folder");
    rc = bfpilot_io_ftp_rename_approved(copy->destination, stage, copy->final, 0, job_cancelled);
    if (!rc) copy->stage_owned = 0;
  }
  if (rc == -EINPROGRESS) {
    copy->stage_owned = 0;
    job_set_current(stage);
    job_set_error("FTP folder copy could not be confirmed. Check the destination and stage %s", stage);
  } else if (rc == -ENOTSUP) {
    job_set_error("FTP folder copy requires a typed Unix-style listing and a tree without links or special files.");
  }
  if (copy->stage_owned) {
    int clean = remote_ftp_cleanup_stage(copy);
    if (clean) {
      pthread_mutex_lock(&g_job.lock);
      char cause[sizeof(g_job.error)];
      snprintf(cause, sizeof(cause), "%s", g_job.error[0] ? g_job.error : strerror(-rc));
      snprintf(g_job.current, sizeof(g_job.current), "%s", stage);
      snprintf(g_job.error, sizeof(g_job.error),
               "FTP folder copy failed. Inspect the retained stage in Results. %.170s", cause);
      pthread_mutex_unlock(&g_job.lock);
    }
  }
  return rc;
}

#endif

static int remote_verify_file_bytes(bfpilot_io_t *endpoint, const char *path,
                                    const struct remote_record *record,
                                    struct stat *verified) {
  struct stat before, after;
  int rc = bfpilot_io_lstat(endpoint, path, &before);
  if (rc) return rc;
  if (!S_ISREG(before.st_mode) || before.st_size != record->st.st_size) return -ESTALE;
  CSha256 hash;
  Sha256_Init(&hash);
#ifdef BFPILOT_ENABLE_NET_READ
  if (bfpilot_io_is_ftp(endpoint)) {
    rc = bfpilot_io_ftp_readback(endpoint, path, before.st_size, remote_ftp_hash_bytes,
                                 job_cancelled, &hash);
  } else
#endif
  {
    const size_t capacity = 1024U * 1024U;
    unsigned char *buffer = malloc(capacity);
    if (!buffer) return -ENOMEM;
    bfpilot_io_file_t *file = NULL;
    rc = bfpilot_io_open(endpoint, path, O_RDONLY, 0, &file);
    if (!rc) rc = bfpilot_io_fstat(file, &after);
    if (!rc && !remote_identity(&before, &after, 1)) rc = -ESTALE;
    off_t remaining = before.st_size;
    while (!rc && remaining > 0) {
      if (job_cancelled()) {
        rc = -ECANCELED;
        break;
      }
      size_t want = remaining > (off_t)capacity ? capacity : (size_t)remaining;
      ssize_t count = bfpilot_io_read(file, buffer, want);
      if (count <= 0 || (size_t)count > want) {
        rc = count < 0 ? (int)count : -ESTALE;
        break;
      }
      Sha256_Update(&hash, buffer, (size_t)count);
      remaining -= count;
    }
    if (!rc) {
      ssize_t extra = bfpilot_io_read(file, buffer, 1);
      if (extra) rc = extra < 0 ? (int)extra : -ESTALE;
    }
    if (file) {
      int closed = bfpilot_io_close(file);
      if (!rc) rc = closed;
    }
    free(buffer);
  }
  if (!rc) {
    unsigned char digest[SHA256_DIGEST_SIZE];
    Sha256_Final(&hash, digest);
    if (memcmp(digest, record->digest, sizeof(digest))) rc = -ESTALE;
  }
  if (!rc) rc = bfpilot_io_lstat(endpoint, path, &after);
  if (!rc && !remote_identity(&before, &after, 1)) rc = -ESTALE;
  if (!rc && verified) *verified = after;
  return rc;
}

/* Ordinary moves from local storage or SMB do not pass through the FTP
 * and WebDAV source-retirement checks. Verify only what we copied, so a
 * merge can leave unrelated destination files alone. Check every file
 * before removing even the first source entry. */
static int remote_verify_moved_output(struct remote_copy *copy) {
  if (!copy->manifest.count) return -ESTALE;
  for (size_t i = 0; i < copy->manifest.count; ++i) {
    if (job_cancelled()) return -ECANCELED;
    const struct remote_record *record = &copy->manifest.records[i];
    const char *path = copy->final;
    char child[1024];
    if (*record->relative) {
      if (join_path_checked(child, sizeof(child), path, record->relative)) return -errno;
      path = child;
    }
    job_set_current(path);
    if (S_ISDIR(record->st.st_mode)) {
      struct stat st;
      int rc = bfpilot_io_lstat(copy->destination, path, &st);
      if (rc) return rc;
      if (!S_ISDIR(st.st_mode)) return -ESTALE;
    } else {
      if (!S_ISREG(record->st.st_mode) || !record->staged) return -ESTALE;
      int rc = remote_verify_file_bytes(copy->destination, path, record, NULL);
      if (rc) return rc;
    }
  }
  return 0;
}

#ifdef BFPILOT_ENABLE_NET_READ
static int remote_finish_dav_move(struct remote_copy *copy) {
  if (!copy->ftp_copy) {
    job_set_current("Verifying the published destination");
    const struct remote_record *record = remote_record_lookup(&copy->manifest, "");
    int rc = record && record->staged ? remote_verify_file_bytes(copy->destination, copy->final, record, NULL) : -EIO;
    if (rc) {
      bfpilot_log("WebDAV file move destination verification failed rc=%d source=%s destination=%s",
                  rc, copy->source_path, copy->final);
      job_set_error("Could not verify the destination. The WebDAV source was left in place.");
      return rc;
    }
  }
  job_set_current("Removing the copied WebDAV source revision");
  if (job_cancelled()) {
    job_set_error("Cancelled after publishing %s. The source was left alone.", copy->final);
    return -ECANCELED;
  }
  int rc = bfpilot_io_dav_remove_version(copy->source, copy->source_path, copy->moved_etag);
  if (rc == -ESTALE)
    job_set_error("Copied to %s. The source changed and was left alone.", copy->final);
  else if (rc)
    job_set_error("Copied to %s. Source removal could not be confirmed. Check both locations.", copy->final);
  return rc;
}

static int remote_move_source_parent(const char *source, char parent[1024]) {
  const char *slash = strrchr(source, '/');
  if (!slash || slash == source || !slash[1] || strlen(source) >= 1024) return -EINVAL;
  size_t length = (size_t)(slash - source);
  memcpy(parent, source, length);
  parent[length] = '\0';
  return 0;
}

static int remote_move_source_stage_paths(const char *source, char stage[1024], char staged[1024]) {
  char parent[1024];
  int rc = remote_move_source_parent(source, parent);
  if (!rc) rc = remote_collection_stage(parent, stage, 1024);
  if (!rc && join_path_checked(staged, 1024, stage, path_basename(source))) rc = -errno;
  return rc;
}

static int remote_finish_ftp_source_move(struct remote_copy *copy) {
  const struct remote_record *record = remote_record_lookup(&copy->manifest, "");
  if (!record || !record->staged) return -EIO;
  struct stat current, verified, verified_stage;
  job_set_current("Verifying the published destination");
  int rc = remote_verify_file_bytes(copy->destination, copy->final, record, &verified);
  if (!rc) rc = bfpilot_io_lstat(copy->source, copy->source_path, &current);
  if (!rc && !remote_identity(&record->st, &current, 1)) rc = -ESTALE;
  if (!rc && job_cancelled()) rc = -ECANCELED;
  if (rc) {
    job_set_error("Could not verify the destination or the FTP source. The source was left in place.");
    return rc;
  }

  char stage[1024], staged[1024];
  rc = remote_move_source_stage_paths(copy->source_path, stage, staged);
  if (rc) return rc;
  bfpilot_log("FTP move source stage planned source=%s destination=%s stage=%s",
              copy->source_path, copy->final, staged);
  job_set_current(stage);
  rc = bfpilot_io_mkdir(copy->source, stage, 0700);
  if (rc) {
    job_set_error("Could not create an FTP source staging folder. Check Results and the original file.");
    return rc;
  }
  rc = bfpilot_io_lstat(copy->source, copy->source_path, &current);
  if (!rc && !remote_identity(&record->st, &current, 1)) rc = -ESTALE;
  if (!rc && job_cancelled()) rc = -ECANCELED;
  if (rc) {
    (void)bfpilot_io_remove(copy->source, stage, 1);
    job_set_error("The source was left in place. Check both locations before retrying.");
    return rc;
  }

  job_set_current(staged);
  rc = bfpilot_io_ftp_rename_approved(copy->source, copy->source_path, staged, 0, job_cancelled);
  if (!rc) rc = remote_verify_file_bytes(copy->source, staged, record, &verified_stage);
  if (!rc) {
    /* FTP listings can miss same-size changes between the two verifications. */
    rc = bfpilot_io_is_ftp(copy->destination)
           ? remote_verify_file_bytes(copy->destination, copy->final, record, &current)
           : bfpilot_io_lstat(copy->destination, copy->final, &current);
  }
  if (!rc && !remote_identity(&verified, &current, 1)) rc = -ESTALE;
  if (!rc) rc = bfpilot_io_lstat(copy->source, staged, &current);
  if (!rc && !remote_identity(&verified_stage, &current, 1)) rc = -ESTALE;
  if (!rc && job_cancelled()) rc = -ECANCELED;
  if (!rc) rc = bfpilot_io_remove(copy->source, staged, 0);
  if (rc) {
    /* An uncertain rename or failed verification can leave source data in the
     * private directory. Restoring by FTP rename could replace a new original. */
    bfpilot_log("FTP move source not retired rc=%d source=%s stage=%s", rc, copy->source_path, staged);
    job_set_error("The FTP source move did not finish. Check the original, destination, and FTP path in Results.");
    return rc;
  }
  int cleaned = bfpilot_io_remove(copy->source, stage, 1);
  bfpilot_log("FTP move verified source=%s destination=%s bytes=%lld stage=%s cleanup_rc=%d",
              copy->source_path, copy->final, (long long)record->st.st_size, stage, cleaned);
  job_set_current(cleaned && cleaned != -ENOENT ? stage : "Moved and verified file");
  return 0;
}

static int remote_finish_guarded_move(struct remote_copy *copy) {
  return copy->move_ftp_file ? remote_finish_ftp_source_move(copy) : remote_finish_dav_move(copy);
}

static int remote_sync_move_directory(const char *path, const struct stat *expected) {
  int dir = open(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
  if (dir < 0) return -errno;
  struct stat current;
  int rc = fstat(dir, &current) ? -errno : 0;
  if (!rc && !remote_identity(expected, &current, 0)) rc = -ESTALE;
  if (!rc) {
    if (fsync(dir)) rc = -errno;
    else atomic_fetch_add(&g_job.writeback_syncs, 1);
  }
  if (close(dir) && !rc) rc = -errno;
  return rc;
}

static int remote_collect_move_entry(const char *path, const char *relative,
                                         const struct stat *st, void *context) {
  (void)path;
  struct remote_copy *copy = context;
  return remote_record_add(&copy->manifest, relative, st);
}

struct remote_move_tree_check {
  const struct remote_manifest *manifest;
  bfpilot_io_t *endpoint;
  unsigned char *seen;
  size_t count;
  int check_bytes;
};

static int remote_check_move_entry(const char *path, const char *relative,
                                       const struct stat *st, void *context) {
  struct remote_move_tree_check *check = context;
  const struct remote_record *record = remote_record_lookup(check->manifest, relative);
  if (!record || !record->staged || (record->st.st_mode & S_IFMT) != (st->st_mode & S_IFMT) ||
      (S_ISREG(st->st_mode) && st->st_size != record->st.st_size))
    return -ESTALE;
  size_t index = (size_t)(record - check->manifest->records);
  if (check->seen[index]) return -EPROTO;
  check->seen[index] = 1;
  ++check->count;
  if (!check->check_bytes) return 0;
  job_set_current(path);
  if (S_ISREG(st->st_mode))
    return remote_verify_file_bytes(check->endpoint, path, record, NULL);
  return bfpilot_io_remote(check->endpoint) ? 0 : remote_sync_move_directory(path, st);
}

static int remote_check_move_tree(const struct remote_manifest *manifest,
                                      bfpilot_io_t *endpoint, const char *root, int check_bytes) {
  unsigned char *seen = calloc(manifest->count, 1);
  if (!seen) return -ENOMEM;
  struct remote_move_tree_check check = {manifest, endpoint, seen, 0, check_bytes};
  int rc = bfpilot_io_walk(endpoint, root, 0, remote_check_move_entry, remote_cancelled, &check);
  if (!rc && check.count != manifest->count) rc = -ESTALE;
  free(seen);
  return rc;
}

struct remote_move_retirement {
  struct remote_copy *copy;
  bfpilot_dav_lock_t *lock;
};

static int remote_require_empty_directory(bfpilot_io_t *endpoint, const char *path) {
  bfpilot_io_dir_t *directory;
  int rc = bfpilot_io_opendir(endpoint, path, &directory);
  if (rc) return rc;
  char name[256];
  struct stat member;
  int found = bfpilot_io_dir_partial(directory) ? -EPROTO :
              bfpilot_io_readdir(directory, name, sizeof(name), &member);
  rc = bfpilot_io_closedir(directory);
  return found < 0 ? found : found ? -ENOTEMPTY : rc;
}

static int remote_retire_move_entry(const char *path, const char *relative,
                                    const struct stat *st, void *context) {
  struct remote_move_retirement *retirement = context;
  struct remote_copy *copy = retirement->copy;
  const struct remote_record *record = remote_record_lookup(&copy->manifest, relative);
  if (!record || (record->st.st_mode & S_IFMT) != (st->st_mode & S_IFMT)) return -ESTALE;
  if (S_ISREG(st->st_mode)) {
    char destination[1024];
    if (join_path_checked(destination, sizeof(destination), copy->final, relative)) return -errno;
    int rc = remote_verify_file_bytes(copy->source, path, record, NULL);
    if (!rc) rc = remote_verify_file_bytes(copy->destination, destination, record, NULL);
    if (rc) return rc;
  }
  if (job_cancelled()) return -ECANCELED;
  if (retirement->lock) {
    int directory = S_ISDIR(st->st_mode);
    int rc = directory ? remote_require_empty_directory(copy->source, path) : 0;
    if (!rc && job_cancelled()) rc = -ECANCELED;
    return rc ? rc : bfpilot_io_dav_remove_locked(copy->source, path, directory, retirement->lock);
  }
  struct remote_remove remove = {.endpoint = copy->source};
  return remote_remove_entry(path, relative, st, &remove);
}

static int remote_move_tree_path_fits(const struct remote_manifest *manifest, const char *root) {
  size_t extra = manifest->longest_path ? 1 + manifest->longest_path : 0;
  return strlen(root) + extra < 1024;
}

static int remote_finish_network_tree_move(struct remote_copy *copy, const char *stage,
                                           const char *staged) {
  const int dav = bfpilot_io_can_create_file(copy->source);
  const char *protocol = dav ? "WebDAV" : "FTP";
  job_set_current("Verifying the published folder");
  int rc = remote_check_move_tree(&copy->manifest, copy->destination, copy->final, 1);
  if (!rc) {
    copy->verified_count = 0;
    rc = bfpilot_io_walk(copy->source, copy->source_path, 0, remote_verify_source,
                         remote_cancelled, copy);
    if (!rc && copy->verified_count != copy->manifest.count) rc = -ESTALE;
  }
  if (rc || job_cancelled()) {
    bfpilot_log("%s folder move stopped before source rename rc=%d source=%s destination=%s",
                protocol, rc ? rc : -ECANCELED, copy->source_path, copy->final);
    job_set_error("Could not finish verifying the folders. The %s source was left in place.", protocol);
    return rc ? rc : -ECANCELED;
  }
  bfpilot_log("%s folder move source stage planned source=%s destination=%s stage=%s entries=%zu",
              protocol, copy->source_path, copy->final, staged, copy->manifest.count);
  job_set_current(stage);
  rc = bfpilot_io_mkdir(copy->source, stage, 0700);
  if (rc) {
    job_set_error("Could not create the %s source staging folder. The original folder was left in place.", protocol);
    return rc;
  }
  bfpilot_dav_lock_t lock = {0};
  if (dav) {
    rc = bfpilot_io_dav_lock_holder(copy->source, stage, &lock);
    if (rc) {
      int unlocked = lock.token[0] ? bfpilot_io_dav_unlock_holder(copy->source, &lock) : 0;
      bfpilot_log("WebDAV folder move lock failed rc=%d unlock_rc=%d stage=%s", rc, unlocked, stage);
      job_set_error("Could not obtain an exclusive WebDAV folder lock. The original folder was left in place. Check Results for the staging path.");
      return rc;
    }
  }
  if (job_cancelled()) rc = -ECANCELED;
  if (!rc) {
    job_set_current(staged);
    rc = dav ? bfpilot_io_dav_stage_locked(copy->source, copy->source_path, staged, &lock) :
               bfpilot_io_ftp_rename_approved(copy->source, copy->source_path, staged, 0, job_cancelled);
  } else if (!dav) {
    (void)bfpilot_io_remove(copy->source, stage, 1);
  }
  if (!rc) rc = remote_check_move_tree(&copy->manifest, copy->source, staged, 0);
  struct remote_move_retirement retirement = {copy, dav ? &lock : NULL};
  if (!rc) rc = bfpilot_io_walk(copy->source, staged, 1, remote_retire_move_entry,
                                remote_cancelled, &retirement);
  if (!rc && dav) {
    rc = remote_require_empty_directory(copy->source, stage);
    if (!rc) rc = bfpilot_io_dav_remove_locked(copy->source, stage, 1, &lock);
  }
  if (rc) {
    int unlocked = lock.token[0] ? bfpilot_io_dav_unlock_holder(copy->source, &lock) : 0;
    bfpilot_log("%s folder move source retirement incomplete rc=%d unlock_rc=%d source=%s destination=%s stage=%s",
                protocol, rc, unlocked, copy->source_path, copy->final, staged);
    job_set_error("%s folder cleanup did not finish. Check the destination, original, and staged folder in Results.", protocol);
    return rc;
  }
  int cleaned = dav ? 0 : bfpilot_io_remove(copy->source, stage, 1);
  bfpilot_log("%s folder move verified source=%s destination=%s entries=%zu stage=%s cleanup_rc=%d",
              protocol, copy->source_path, copy->final, copy->manifest.count, stage, cleaned);
  job_set_current(cleaned && cleaned != -ENOENT ? stage : "Moved and verified folder");
  return 0;
}

static int remote_transfer_network_tree_move(struct remote_copy *copy, const char *parent,
                                             const struct stat *expected_parent) {
  char stage[1024], source_stage[1024], source_staged[1024];
  const int local = !bfpilot_io_remote(copy->destination);
  const char *protocol = bfpilot_io_is_ftp(copy->source) ? "FTP" : "WebDAV";
  if (copy->ftp_collection) {
    int rc = bfpilot_io_ftp_check_tree_path(copy->destination, parent, job_cancelled);
    if (rc) return rc;
    bfpilot_io_enable_ftp_relay(copy->destination, copy->source);
  }
  int rc = bfpilot_io_walk(copy->source, copy->source_path, 0, remote_collect_move_entry,
                           remote_cancelled, copy);
  if (rc) return rc;
  size_t count = copy->manifest.count;
  struct remote_record *records = copy->manifest.records;
  if (!count || !S_ISDIR(records[0].st.st_mode)) return -ESTALE;
  qsort(records, count, sizeof(*records), remote_record_compare);
  for (size_t i = 1; i < count; ++i)
    if (!remote_record_compare(records + i - 1, records + i)) return -EPROTO;

  /* A local rename can replace an empty directory. Reserve the final local
   * directory exclusively, and report any partial contents at that path. */
  rc = remote_move_source_stage_paths(copy->source_path, source_stage, source_staged);
  if (!rc && !local) rc = remote_collection_stage(parent, stage, sizeof(stage));
  if (rc || job_cancelled()) return rc ? rc : -ECANCELED;
  copy->stage = local ? copy->final : stage;
  if (!remote_move_tree_path_fits(&copy->manifest, copy->stage) ||
      !remote_move_tree_path_fits(&copy->manifest, copy->final) ||
      !remote_move_tree_path_fits(&copy->manifest, source_staged))
    return -ENAMETOOLONG;
  job_set_current(copy->stage);
  bfpilot_log("%s folder move output planned source=%s stage=%s destination=%s entries=%zu",
              protocol, copy->source_path, copy->stage, copy->final, count);
  rc = bfpilot_io_mkdir(copy->destination, copy->stage, local ? 0777 : 0700);
  if (rc) {
    if (rc == -EIO || rc == -ETIMEDOUT || rc == -EINPROGRESS)
      job_set_error("Folder creation could not be confirmed. Check the path in Results before retrying.");
    return rc;
  }
  records[0].staged = 1;

  for (size_t i = 1; !rc && i < count; ++i) {
    if (job_cancelled()) {
      rc = -ECANCELED;
      break;
    }
    struct remote_record *record = records + i;
    char source[1024], destination[1024];
    if (join_path_checked(source, sizeof(source), copy->source_path, record->relative) ||
        join_path_checked(destination, sizeof(destination), copy->stage, record->relative)) {
      rc = -errno;
      break;
    }
    job_set_current(source);
    if (S_ISDIR(record->st.st_mode)) {
      rc = bfpilot_io_mkdir(copy->destination, destination, 0777);
      if (!rc) record->staged = 1;
    } else {
      rc = remote_copy_file(copy, source, destination, &record->st, record);
    }
  }
  if (!rc && job_cancelled()) rc = -ECANCELED;
  if (!rc && !local) {
    job_set_current("Publishing the complete folder");
    rc = copy->ftp_collection
           ? bfpilot_io_ftp_rename_approved(copy->destination, copy->stage, copy->final, 0, job_cancelled)
           : bfpilot_io_rename(copy->destination, copy->stage, copy->final, 0);
  }
  if (!rc && local) rc = remote_sync_move_directory(parent, expected_parent);
  if (rc) {
    bfpilot_log("%s folder move output retained rc=%d stage=%s destination=%s", protocol, rc, copy->stage, copy->final);
    job_set_current(copy->stage);
    job_set_error("The %s source was left in place. Check the destination and staging path in Results.", protocol);
    return rc;
  }
  atomic_store(&g_job.total_known, 1);
  return remote_finish_network_tree_move(copy, source_stage, source_staged);
}

static int remote_local_publish_file(struct remote_copy *copy, int dir, const char *name) {
  if (job_cancelled()) return -ECANCELED;
  if (bfpilot_fs_linkat(AT_FDCWD, copy->stage, dir, name, 0) == 0) return 0;
  int error = errno;
  if (error != ENOTSUP && error != ENOSYS && error != EPERM && error != EMLINK)
    return -error;

  /* PS5 storage may reject hard links. Reserve the unused name, then
   * replace only that reservation with the fully synced staging file. */
  int reservation = bfpilot_fs_openat(dir, name, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
  if (reservation < 0) return -errno;
  struct stat reserved, current;
  int rc = fstat(reservation, &reserved) ? -errno : 0;
  int owned = !rc && !bfpilot_fs_fstatat(dir, name, &current, AT_SYMLINK_NOFOLLOW) &&
              remote_identity(&reserved, &current, 1);
  if (!rc && !owned) rc = -ESTALE;
  if (!rc && job_cancelled()) rc = -ECANCELED;
  if (!rc && bfpilot_fs_renameat(AT_FDCWD, copy->stage, dir, name)) rc = -errno;
  if (!rc) copy->stage_owned = 0;
  if (rc && owned && !bfpilot_fs_fstatat(dir, name, &current, AT_SYMLINK_NOFOLLOW) &&
      remote_identity(&reserved, &current, 1))
    (void)bfpilot_fs_unlinkat(dir, name, 0);
  if (close(reservation) && !rc) rc = -errno;
  return rc;
}

static int remote_guarded_move_to_local(struct remote_copy *copy, const char *parent,
                                         const struct stat *expected_parent, const struct stat *source) {
  if (job_cancelled()) return -ECANCELED;
  int dir = open(parent, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
  if (dir < 0) return -errno;
  struct stat directory, named;
  int rc = fstat(dir, &directory) ? -errno : 0;
  if (!rc && !remote_identity(expected_parent, &directory, 0)) rc = -ESTALE;
  char stage[1024];
  if (!rc) rc = remote_stage(copy, parent, stage, sizeof(stage));
  if (!rc) {
    copy->stage = stage;
    job_set_current(stage);
    rc = remote_record_add(&copy->manifest, "", source);
    if (!rc) rc = remote_copy_file(copy, copy->source_path, stage, source, copy->manifest.records);
  }
  if (!rc && lstat(stage, &named)) rc = -errno;
  if (!rc && !remote_identity(&copy->local_output, &named, 1)) rc = -ESTALE;
  if (!rc) {
    const char *name = path_basename(copy->final);
    rc = remote_local_publish_file(copy, dir, name);
    if (!rc) {
      struct stat published, named_parent;
      job_set_current("Checking the completed local file");
      if (fsync(dir) || bfpilot_fs_fstatat(dir, name, &published, AT_SYMLINK_NOFOLLOW) ||
          lstat(parent, &named_parent))
        rc = -errno;
      else if (!remote_identity(&copy->local_output, &published, 0) ||
               published.st_size != copy->local_output.st_size ||
               published.st_mtim.tv_sec != copy->local_output.st_mtim.tv_sec ||
               published.st_mtim.tv_nsec != copy->local_output.st_mtim.tv_nsec ||
               !remote_identity(&directory, &named_parent, 0))
        rc = -ESTALE;
      if (rc)
        job_set_error("Could not confirm the local destination. The source was left in place.");
    }
  }
  if (copy->stage_owned) {
    int removed = lstat(stage, &named) ? -errno : 0;
    if (!removed)
      removed = remote_identity(&copy->local_output, &named, 0)
                ? (unlink(stage) ? -errno : 0) : -ESTALE;
    if (removed && removed != -ENOENT) {
      if (!rc) rc = removed;
      job_set_current(stage);
      job_set_error("Check the retained staging file in Results. The source was left in place.");
    }
  }
  if (close(dir) && !rc) {
    rc = -errno;
    job_set_error("Could not close the local destination folder. The source was left in place.");
  }
  return rc ? rc : remote_finish_guarded_move(copy);
}

static int remote_dav_match_version(bfpilot_io_t *endpoint, const char *path,
                                    const char *expected, char etag[BFPILOT_NET_ETAG_MAX]) {
  char current[17];
  int rc = bfpilot_io_dav_file_version(endpoint, path, current, etag);
  if (rc == -ENOENT || (!rc && strcmp(expected, current)))
    return -ESTALE;
  return rc;
}

/* Keep a recognizable sibling of the destination if the connection drops
 * between the two moves. Both moves prohibit replacing another client's file. */
static int remote_dav_replace(bfpilot_io_t *endpoint, const char *stage,
                              const char *final, const char *etag,
                              char *previous, size_t capacity, const char *upload_id) {
  char parent[1024];
  const char *basename = strrchr(final, '/');
  if (!basename)
    return -EINVAL;
  size_t parent_length = (size_t)(basename - final);
  if (parent_length >= sizeof(parent))
    return -ENAMETOOLONG;
  memcpy(parent, final, parent_length);
  parent[parent_length] = 0;

  unsigned char nonce[BFPILOT_COLLECTION_STAGE_NONCE_BYTES];
  int rc = bfpilot_random_bytes(nonce, sizeof(nonce));
  if (rc) return rc;
  char name[256] = ".bfpilot-previous-";
  size_t offset = strlen(name);
  for (size_t i = 0; i < sizeof(nonce); ++i)
    snprintf(name + offset + i * 2, 3, "%02x", nonce[i]);
  offset += sizeof(nonce) * 2;
  name[offset++] = '-';
  ++basename;
  size_t length = strlen(basename);
  size_t available = sizeof(name) - offset - 1;
  size_t path_available = capacity > parent_length + offset + 2 ?
                          capacity - parent_length - offset - 2 : 0;
  if (available > path_available) available = path_available;
  if (!available) return -ENAMETOOLONG;
  if (length > available) {
    length = available;
    while (length && ((unsigned char)basename[length] & 0xc0) == 0x80) --length;
  }
  memcpy(name + offset, basename, length);
  name[offset + length] = 0;
  if (join_path_checked(previous, capacity, parent, name) != 0)
    return -errno;
  if (job_cancelled()) {
    previous[0] = 0;
    return -ECANCELED;
  }
  bfpilot_log("WebDAV replacement target=%s previous=%s stage=%s", final, previous, stage);
  /* A strong ETag alone does not show that the server checks it on MOVE.
   * Try a known mismatched revision on the job's staged file first. */
  rc = bfpilot_io_dav_move_version(endpoint, stage, previous,
                                   "\"bfpilot-replacement-precondition-probe\"");
  if (!rc) {
    int cleaned = bfpilot_io_remove(endpoint, previous, 0);
    if (cleaned && cleaned != -ENOENT)
      return -EINPROGRESS;
    previous[0] = 0;
    return -ENOTSUP;
  }
  if (rc == -EIO || rc == -ETIMEDOUT || rc == -ENOMEM)
    return -EINPROGRESS;
  if (rc != -EEXIST || job_cancelled()) {
    previous[0] = 0;
    return rc == -EEXIST ? -ECANCELED : rc;
  }
  rc = upload_receipt_update(upload_id, UPLOAD_PENDING, NULL, previous);
  if (rc || job_cancelled()) {
    previous[0] = 0;
    return rc ? rc : -ECANCELED;
  }

  rc = bfpilot_io_dav_move_version(endpoint, final, previous, etag);
  if (rc == -EIO || rc == -ETIMEDOUT || rc == -ENOMEM)
    return -EINPROGRESS;
  if (rc) {
    previous[0] = 0;
    return rc == -EEXIST || rc == -ENOENT ? -ESTALE : rc;
  }

  char backup_version[17], backup_etag[BFPILOT_NET_ETAG_MAX];
  rc = bfpilot_io_dav_file_version(endpoint, previous, backup_version, backup_etag);
  if (rc)
    return -EINPROGRESS;
  rc = job_cancelled() ? -ECANCELED : bfpilot_io_rename(endpoint, stage, final, 0);
  if (rc == -EIO || rc == -ETIMEDOUT || rc == -ENOMEM)
    return -EINPROGRESS;
  if (rc) {
    if (bfpilot_io_dav_move_version(endpoint, previous, final, backup_etag))
      return -EINPROGRESS;
    previous[0] = 0;
    return rc;
  }

  int cleaned = bfpilot_io_dav_remove_version(endpoint, previous, backup_etag);
  if (!cleaned || cleaned == -ENOENT)
    previous[0] = 0;
  else
    bfpilot_log("WebDAV replacement published; previous file retained rc=%d path=%s", cleaned, previous);
  return 0;
}

static int remote_dav_delete_collection(bfpilot_io_t *endpoint, const char *path) {
  char source[1024], parent[1024], stage[1024];
  snprintf(source, sizeof(source), "%s", path);
  size_t length = strlen(source);
  if (length && source[length - 1] == '/') source[--length] = '\0';
  const char *name = strrchr(source, '/');
  const char *root = bfpilot_io_root(endpoint);
  if (!name || !strcmp(source, root) || !strncmp(name + 1, BFPILOT_COLLECTION_STAGE_PREFIX,
                                                 sizeof(BFPILOT_COLLECTION_STAGE_PREFIX) - 1))
    return -EPERM;
  size_t parent_size = (size_t)(name - source);
  memcpy(parent, source, parent_size);
  parent[parent_size] = '\0';
  int rc = remote_collection_stage(parent, stage, sizeof(stage));
  if (rc) return rc;
  if (job_cancelled()) return -ECANCELED;

  job_set_current("Moving the selected WebDAV folder before deleting it");
  rc = bfpilot_io_rename(endpoint, source, stage, 0);
  if (rc) {
    if (rc == -EIO || rc == -ETIMEDOUT)
      job_set_error("WebDAV folder move could not be confirmed. Check the original path and %s", stage);
    return rc;
  }
  pthread_mutex_lock(&g_job.lock);
  snprintf(g_job.destination, sizeof(g_job.destination), "%s", stage);
  pthread_mutex_unlock(&g_job.lock);
  if (job_cancelled()) {
    rc = bfpilot_io_rename(endpoint, stage, source, 0);
    if (rc)
      job_set_error("Cancelled. Restoring the folder could not be confirmed. Check %s", stage);
    return -ECANCELED;
  }

  job_set_current("Deleting the staged WebDAV folder");
  rc = bfpilot_io_remove_staged_collection(endpoint, stage);
  if (rc)
    job_set_error("WebDAV folder cleanup could not be confirmed. Check %s", stage);
  return rc;
}
#endif

static int sync_folder(const char *, dev_t);
/* The files were flushed as they were written. Their new names must survive a
 * power loss too before the only other copy is removed. */
static int remote_sync_moved_folders(const struct remote_copy *copy, const char *parent) {
  struct stat drive;
  if (lstat(parent, &drive)) return -errno;
  for (size_t i = 0; i < copy->manifest.count; ++i) {
    const struct remote_record *record = &copy->manifest.records[i];
    if (job_cancelled()) return -ECANCELED;
    if (!S_ISDIR(record->st.st_mode)) continue;
    char child[1024];
    if (*record->relative && join_path_checked(child, sizeof(child), copy->final, record->relative)) return -errno;
    int error = sync_folder(*record->relative ? child : copy->final, drive.st_dev);
    if (error > 0) return -error;
    if (error < 0) break; /* this format cannot flush folders */
  }
  int error = sync_folder(parent, drive.st_dev);
  return error > 0 ? -error : 0;
}

static int remote_copy_run(struct copy_arg *arg) {
  struct remote_copy copy = {0};
  copy.source_path = arg->src;
  copy.moving = arg->is_move;
  char final[1024], stage[1024] = {0};
  struct stat source, target, existing;
  int rc = bfpilot_io_endpoint(arg->src, &copy.source);
  if (!rc)
    rc = bfpilot_io_endpoint(arg->dst, &copy.destination);
#ifdef BFPILOT_ENABLE_NET_READ
  const int dav_replace = arg->revision[0] != 0;
  const int ftp_destination = !rc && bfpilot_io_is_ftp(copy.destination);
  char prior_etag[BFPILOT_NET_ETAG_MAX];
  if (!rc && arg->is_move && bfpilot_io_network_path(arg->src)) {
    if (!dav_replace && !strcmp(bfpilot_io_root(copy.source), bfpilot_io_root(copy.destination))) {
      rc = remote_connection_move(copy.source, arg);
      bfpilot_io_end(copy.source);
      bfpilot_io_end(copy.destination);
      return rc;
    }
    if (bfpilot_io_is_ftp(copy.source)) {
      if (arg->overwrite || dav_replace) {
        job_set_error("Choose an unused destination name for this FTP move.");
        rc = -ENOTSUP;
      } else {
        char parent[1024];
        rc = remote_move_source_parent(arg->src, parent);
        if (!rc) rc = bfpilot_io_ftp_check_tree_path(copy.source, parent, job_cancelled);
        if (rc) {
          job_set_error("This FTP move requires a verifiable source folder. Use Copy if the server cannot list it.");
        } else {
          copy.move_ftp_file = 1;
          copy.local_guarded_move = !bfpilot_io_remote(copy.destination);
          copy.moving = 0;
        }
      }
    } else if (!bfpilot_io_can_create_file(copy.source) ||
               (arg->overwrite && !dav_replace && !ftp_destination)) {
      job_set_error("Choose an unused destination name for this WebDAV move.");
      rc = -ENOTSUP;
    } else {
      copy.move_dav_file = 1;
      copy.local_guarded_move = !bfpilot_io_remote(copy.destination);
      copy.moving = 0;
    }
  }
#endif
  if (!rc)
    rc = bfpilot_io_lstat(copy.source, arg->src, &source);
  if (!rc && (copy.move_ftp_file || copy.move_dav_file) && S_ISDIR(source.st_mode)) {
    if (arg->overwrite) {
      job_set_error("Choose an unused destination name for this folder move.");
      rc = -ENOTSUP;
    } else {
      copy.move_network_tree = 1;
      copy.move_ftp_file = 0;
      copy.move_dav_file = 0;
      copy.local_guarded_move = 0;
    }
  }
  if (!rc && (copy.move_dav_file || copy.move_ftp_file) && !S_ISREG(source.st_mode)) {
    job_set_error("Choose a file to move between connections. Use Copy for folders.");
    rc = -ENOTSUP;
  }
  int dav_collection = 0, ftp_copy = 0;
#ifdef BFPILOT_ENABLE_NET_READ
  if (!rc && ftp_destination) {
    if (!arg->ftp_publish) {
      job_set_error("Confirm publication by FTP server rename before transferring.");
      rc = -ENOTSUP;
    } else {
      ftp_copy = copy.ftp_copy = 1;
      copy.ftp_collection = S_ISDIR(source.st_mode);
      copy.ftp_overwrite = arg->overwrite;
    }
  } else if (!rc && arg->ftp_publish) {
    rc = -EINVAL;
  } else if (!rc && bfpilot_io_network_path(arg->dst) &&
             (!bfpilot_io_can_create_file(copy.destination) || (arg->overwrite && !dav_replace))) {
    job_set_error("This connection requires a WebDAV destination with an unused name");
    rc = -ENOTSUP;
  }
  dav_collection = !rc && S_ISDIR(source.st_mode) && bfpilot_io_can_create_file(copy.destination);
  if (!rc && dav_replace && !S_ISREG(source.st_mode)) {
    job_set_error("WebDAV replacement is available for regular files");
    rc = -ENOTSUP;
  }
#endif
  if (!rc && arg->is_move && !strcmp(arg->src, bfpilot_io_root(copy.source)))
    rc = -EPERM;
  if (!rc && !S_ISREG(source.st_mode) && !S_ISDIR(source.st_mode))
    rc = -ENOTSUP;
  if (!rc && !bfpilot_io_remote(copy.destination) && bfpilot_drive_missing(arg->dst)) {
    job_set_error("The drive is not connected.");
    rc = -ENODEV;
  }
  if (!rc && !ftp_copy && !copy.local_guarded_move && !copy.move_network_tree)
    rc = bfpilot_io_mkdirs(copy.destination, arg->dst, 0777);
  if (!rc)
    rc = bfpilot_io_lstat(copy.destination, arg->dst, &target);
  if (!rc && !S_ISDIR(target.st_mode))
    rc = -ENOTDIR;
  if (!rc && join_path_checked(final, sizeof(final), arg->dst,
                               path_basename(arg->src)) != 0)
    rc = -errno;
  copy.final = final;
  copy.stage = stage;
  if (!rc &&
      (!strcmp(arg->src, final) ||
       (S_ISDIR(source.st_mode) && path_is_same_or_child(arg->src, final))))
    rc = -EINVAL;
  int exists = 0, merge = 0;
  if (!rc) {
    int got = bfpilot_io_lstat(copy.destination, final, &existing);
    if (!got) {
      exists = 1;
      if (remote_identity(&source, &existing, 0))
        rc = -EINVAL;
      else if (!arg->overwrite || copy.ftp_collection)
        rc = -EEXIST;
      else if ((source.st_mode & S_IFMT) != (existing.st_mode & S_IFMT))
        rc = -EEXIST;
      else
        merge = S_ISDIR(source.st_mode);
    } else if (got != -ENOENT)
      rc = got;
  }
#ifdef BFPILOT_ENABLE_NET_READ
  if (!rc && *arg->approved && !bfpilot_io_remote(copy.destination)) {
    char actual[ENTRY_STAMP];
    if (!exists || approval_stamp(final, &existing, actual) || strcmp(actual, arg->approved)) {
      job_set_error("The destination changed. Check the folder before retrying.");
      rc = -EAGAIN;
    }
  }
  if (!rc && exists && !bfpilot_io_remote(copy.destination))
    copy.replacing_from_dav = bfpilot_io_can_create_file(copy.source);
  if (!rc && dav_replace) {
    rc = remote_dav_match_version(copy.destination, final, arg->revision, prior_etag);
    if (rc == -ESTALE)
      job_set_error("The WebDAV destination changed. Review it before replacing the file.");
  }
#endif
  if (!rc && S_ISDIR(source.st_mode)) {
    char ancestor[1024];
    snprintf(ancestor, sizeof(ancestor), "%s", arg->dst);
    for (;;) {
      struct stat current;
      int got = bfpilot_io_lstat(copy.destination, ancestor, &current);
      if (got) {
        rc = got;
        break;
      }
      if (remote_identity(&source, &current, 0)) {
        rc = -EINVAL;
        break;
      }
      if (!strcmp(ancestor, bfpilot_io_root(copy.destination)) ||
          !strcmp(ancestor, "/"))
        break;
      char *slash = strrchr(ancestor, '/');
      if (!slash) {
        rc = -EINVAL;
        break;
      }
      if (slash == ancestor)
        slash[1] = 0;
      else
        *slash = 0;
    }
  }
  if (!rc) {
    pthread_mutex_lock(&g_job.lock);
    snprintf(g_job.source, sizeof(g_job.source), "%s", arg->src);
    snprintf(g_job.destination, sizeof(g_job.destination), "%s", final);
    g_job.source_dev = bfpilot_io_remote(copy.source)?0:source.st_dev;
    g_job.destination_dev = bfpilot_io_remote(copy.destination)?0:target.st_dev;
    pthread_mutex_unlock(&g_job.lock);
    atomic_store(&g_job.total_known, 0);
  }
#ifdef BFPILOT_ENABLE_NET_READ
  if (!rc && copy.move_network_tree) {
    rc = remote_transfer_network_tree_move(&copy, arg->dst, &target);
    remote_manifest_free(&copy.manifest);
    bfpilot_io_end(copy.source);
    bfpilot_io_end(copy.destination);
    return rc;
  }
  if (!rc && copy.local_guarded_move) {
    rc = remote_guarded_move_to_local(&copy, arg->dst, &target, &source);
    atomic_store(&g_job.total_known, 1);
    remote_manifest_free(&copy.manifest);
    bfpilot_io_end(copy.source);
    bfpilot_io_end(copy.destination);
    return rc;
  }
  if (!rc && ftp_copy) {
    bfpilot_io_enable_ftp_relay(copy.destination, copy.source);
    if (copy.ftp_collection)
      rc = remote_ftp_copy_collection(&copy, arg->dst, stage, sizeof(stage));
    else {
      if (arg->is_move)
        rc = remote_record_add(&copy.manifest, "", &source);
      if (!rc)
        rc = remote_copy_file(&copy, arg->src, final, &source, copy.manifest.records);
    }
    if (!rc && copy.move_ftp_file) {
      rc = remote_finish_ftp_source_move(&copy);
    } else if (!rc && arg->is_move) {
      job_set_current("Verifying the published FTP destination");
      copy.verified_count = 0;
      rc = bfpilot_io_walk(copy.destination, final, 0, remote_ftp_verify_moved_entry,
                           remote_cancelled, &copy);
      if (!rc && copy.verified_count != copy.manifest.count) rc = -ESTALE;
      if (rc)
        job_set_error("Could not verify the published FTP destination. The source was left alone.");
      else if (copy.move_dav_file)
        rc = remote_finish_dav_move(&copy);
      else
        rc = remote_finish_move(&copy);
      if (rc)
        job_set_error("FTP destination was published. Source removal did not finish. Check both locations.");
    }
    atomic_store(&g_job.total_known, 1);
    remote_manifest_free(&copy.manifest);
    bfpilot_io_end(copy.source);
    bfpilot_io_end(copy.destination);
    return rc;
  }
#endif
  int renamed = 0;
  if (!rc && arg->is_move && !merge && bfpilot_io_remote(copy.source) &&
      bfpilot_io_remote(copy.destination) && !copy.move_dav_file &&
      !strcmp(bfpilot_io_root(copy.source),
              bfpilot_io_root(copy.destination))) {
    if (job_cancelled())
      rc = -ECANCELED;
    else {
      rc = bfpilot_io_rename(copy.source, arg->src, final, arg->overwrite);
      if (!rc) {
        renamed = 1;
        job_set_current("Moved by server rename");
      } else if (rc == -EXDEV || rc == -ENOTSUP)
        rc = 0;
    }
  }
  if (!rc && !renamed) {
#ifdef BFPILOT_ENABLE_NET_READ
    if (dav_collection || copy.move_dav_file || copy.move_ftp_file)
      rc = remote_collection_stage(arg->dst, stage, sizeof(stage));
    else
#endif
    rc = remote_stage(&copy, arg->dst, stage, sizeof(stage));
  }
  if (!rc && !renamed && S_ISDIR(source.st_mode)) {
    rc = bfpilot_io_mkdir(copy.destination, stage, 0777);
    if (!rc)
      copy.stage_owned = 1;
    else if (dav_collection && (rc == -ETIMEDOUT || rc == -EIO))
      bfpilot_log("WebDAV stage creation unconfirmed stage=%s", stage);
  }
  if (!rc && !renamed) {
    struct copy_plan plan;
    copy_plan_start(&plan, arg->src, &source, arg->dst);
    rc = bfpilot_io_walk(copy.source, arg->src, 0, remote_copy_entry,
                         remote_cancelled, &copy);
    copy_plan_finish(&plan);
  }
  if (!rc && !renamed && job_cancelled())
    rc = -ECANCELED;
  if (!rc && !renamed) {
    job_set_current("Publishing complete output");
    if (merge) {
      rc = bfpilot_io_walk(copy.destination, stage, 0, remote_validate_merge,
                           remote_cancelled, &copy);
      if (!rc)
        rc = bfpilot_io_walk(copy.destination, stage, 0, remote_merge_entry,
                             remote_cancelled, &copy);
    }
#ifdef BFPILOT_ENABLE_NET_READ
    else if (dav_replace) {
      char previous[1024] = {0};
      rc = remote_dav_replace(copy.destination, stage, final, prior_etag,
                              previous, sizeof(previous), NULL);
      if (rc == -ESTALE)
        job_set_error("The WebDAV destination changed. Review it before replacing the file.");
      if (rc == -EINPROGRESS) {
        job_set_current(previous);
        job_set_error("WebDAV replacement could not be confirmed. Inspect the destination and %s", previous);
      }
      if (rc == -ENOTSUP)
        job_set_error("This WebDAV connection did not confirm guarded replacement. Choose an unused filename.");
      if (!rc || rc == -EINPROGRESS)
        copy.stage_owned = 0;
      if (!rc && previous[0])
        job_set_current(previous);
    }
#endif
    else {
      struct stat now;
      int got = bfpilot_io_lstat(copy.destination, final, &now);
      if (!exists && got == 0)
        rc = -EEXIST;
      else if (got && got != -ENOENT)
        rc = got;
      else if (exists && (got || !remote_identity(&existing, &now, 1)))
        rc = -EAGAIN;
      else {
        rc = bfpilot_io_rename(copy.destination, stage, final, arg->overwrite);
        if ((copy.move_dav_file || copy.move_ftp_file) && (rc == -EIO || rc == -ETIMEDOUT ||
                                   rc == -ECONNRESET || rc == -EPIPE || rc == -EINPROGRESS)) {
          job_set_error("Destination publication could not be confirmed. Source left alone. Check %s and stage %s",
                        final, stage);
          copy.stage_owned = 0;
        }
      }
      if (dav_collection && (rc == -ETIMEDOUT || rc == -EIO))
        job_set_error("WebDAV folder publication could not be confirmed: %s", final);
      if (!rc)
        copy.stage_owned = 0;
    }
  }
  if (copy.stage_owned) {
    int cleaned;
#ifdef BFPILOT_ENABLE_NET_READ
    if (dav_collection)
      cleaned = bfpilot_io_remove_staged_collection(copy.destination, stage);
    else
#endif
      cleaned = remote_remove_tree(copy.destination, stage, 0, NULL);
    if (cleaned == -ENOENT)
      cleaned = 0;
    if (!rc && cleaned)
      rc = cleaned;
    if (cleaned)
      bfpilot_log("network stage retained cleanup_rc=%d stage=%s", cleaned,
                  stage);
  }
#ifdef BFPILOT_ENABLE_NET_READ
  if (!rc && (copy.move_dav_file || copy.move_ftp_file))
    rc = remote_finish_guarded_move(&copy);
#endif
  if (!rc && !renamed && copy.moving) {
    job_set_current("Verifying the published destination");
    rc = remote_verify_moved_output(&copy);
    if (rc)
      job_set_error("Could not verify the destination. The source was left in place.");
    if (!rc && !bfpilot_io_remote(copy.destination)) {
      rc = remote_sync_moved_folders(&copy, arg->dst);
      if (rc && rc != -ECANCELED)
        job_set_error("Original kept. The destination drive reported an error: %s", strerror(-rc));
    }
    if (!rc)
      rc = remote_finish_move(&copy);
  }
  remote_manifest_free(&copy.manifest);
  bfpilot_io_end(copy.source);
  bfpilot_io_end(copy.destination);
  return rc;
}
static const char *net_job_error_text(int rc) {
  return rc == -EPROTO ? "The server sent an incomplete or unreadable folder list. Try the items one at a time." :
                         strerror(-rc);
}
static void *remote_copy_worker(void *context) {
  struct copy_arg *arg = context;
  int rc = remote_copy_run(arg);
  if (rc)
    errno = -rc;
  else
    bfpilot_search_mark_stale(arg->is_move ? "network move" : "network copy");
  job_end(rc, rc ? net_job_error_text(rc) : NULL);
  free(arg);
  return NULL;
}
