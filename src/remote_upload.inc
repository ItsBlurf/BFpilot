#ifdef BFPILOT_ENABLE_NET_READ
struct stream_upload_input {
  const http_request_t *request;
  const unsigned char *initial;
  size_t initial_size;
  size_t consumed;
  long recv_ms;
  const char *ftp_root;
  const char *upload_id;
};

static int stream_upload_cancelled(void *context) {
  (void)context;
  return job_cancelled();
}

static int remember_ftp_stage(void *context, const char *relative) {
  struct stream_upload_input *input = context;
  char path[1024];
  int n = snprintf(path, sizeof(path), "%s%s", input->ftp_root, relative);
  if (n < 0 || (size_t)n >= sizeof(path)) return -ENAMETOOLONG;
  return upload_receipt_update(input->upload_id, UPLOAD_PENDING, NULL, path);
}

static ssize_t stream_upload_source(void *out, size_t capacity, void *context) {
  struct stream_upload_input *input = context;
  if (job_cancelled()) return -ECANCELED;
  ssize_t got;
  if (input->initial_size) {
    size_t size = input->initial_size < capacity ? input->initial_size : capacity;
    memcpy(out, input->initial, size);
    input->initial += size;
    input->initial_size -= size;
    got = (ssize_t)size;
  } else {
    long began = monotonic_ms();
    do { got = recv(input->request->fd, out, capacity, 0); } while (got < 0 && errno == EINTR);
    input->recv_ms += monotonic_ms() - began;
    if (got <= 0) return !got ? -ECONNRESET :
      (errno == EAGAIN || errno == EWOULDBLOCK) ? -ETIMEDOUT : -errno;
  }
  input->consumed += (size_t)got;
  atomic_fetch_add(&g_job.read_bytes, (long)got);
  atomic_fetch_add(&g_job.copied_bytes, (long)got);
  return got;
}
#endif

/* Stage the incoming stream and publish it within the same remote endpoint. */
static int remote_upload_request(const http_request_t *req, const char *upload_id,
                                  const char *dir, const char *final, const char *initial,
                                  size_t initial_size, size_t content_size, int unique_ftp,
                                  int named_ftp, const char *revision, int overwrite) {
  websrv_conn_set_keep_alive(0);
  if (!job_begin("upload")) {
    upload_receipt_finish(upload_id, UPLOAD_FAILED, "another file-manager job is running");
    return serve_error(req, 409, "another file-manager job is running");
  }
  pthread_mutex_lock(&g_job.lock);
  snprintf(g_job.source, sizeof(g_job.source), "%s", path_basename(final));
  snprintf(g_job.destination, sizeof(g_job.destination), "%s", final);
  pthread_mutex_unlock(&g_job.lock);
  job_set_current(final);
  atomic_store(&g_job.total_files, 1);
  atomic_store(&g_job.total_bytes, (long)content_size);
  bfpilot_io_t *endpoint = NULL;
  bfpilot_io_file_t *file = NULL;
  struct stat old, current;
  int exists = 0, owned = 0, aligned = 0, publication_unconfirmed = 0;
  char stage[1024] = {0};
  char published[1024] = {0};
  char previous[1024] = {0};
  unsigned char *buffer = NULL;
  size_t remaining = content_size, bytes = 0;
  long started = monotonic_ms(), recv_ms = 0, write_ms = 0, sync_ms = 0;
  unsigned int sync_count = 0;
  unsigned long long since_sync = 0;
  int rc = bfpilot_io_endpoint(final, &endpoint);
  int streamed = bfpilot_io_network_path(final);
#ifdef BFPILOT_ENABLE_NET_READ
  char prior_etag[BFPILOT_NET_ETAG_MAX];
  if (!rc && streamed && !unique_ftp && !named_ftp && !bfpilot_io_can_create_file(endpoint)) rc = -ENOTSUP;
  if (!rc && named_ftp && bfpilot_io_can_create_file(endpoint)) rc = -ENOTSUP;
#else
  if (unique_ftp || named_ftp || *revision) rc = -ENOTSUP;
#endif
  if (!rc && !unique_ftp) rc = bfpilot_io_mkdirs(endpoint, dir, 0777);
  if (!rc && !unique_ftp) {
    bfpilot_io_space_t space;
    if(!bfpilot_io_space(endpoint,dir,&space) && content_size>space.available)
      rc=-ENOSPC;
  }
  if (!rc && !unique_ftp && !named_ftp) {
    int got = bfpilot_io_lstat(endpoint, final, &old);
    if (!got) { exists = 1; if ((streamed ? !*revision : !overwrite) || !S_ISREG(old.st_mode)) rc = -EEXIST; }
    else if (got != -ENOENT) rc = got;
  }
#ifdef BFPILOT_ENABLE_NET_READ
  if (!rc && *revision)
    rc = remote_dav_match_version(endpoint, final, revision, prior_etag);
#endif
  if (!rc && !unique_ftp && !named_ftp) {
    struct remote_copy staging = {0};
    staging.destination = endpoint;
    staging.source_path = final;
    rc = remote_stage(&staging, dir, stage, sizeof(stage));
  }
  struct timeval timeout = {UPLOAD_IDLE_TIMEOUT_S, 0};
  (void)setsockopt(req->fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
  if (initial_size > remaining) initial_size = remaining;
#ifdef BFPILOT_ENABLE_NET_READ
  if (!rc && streamed) {
    struct stream_upload_input input = {
      .request = req, .initial = (const unsigned char *)initial, .initial_size = initial_size,
    };
    long stream_start = monotonic_ms();
    if (unique_ftp) {
      char stored[BFPILOT_FTP_STORED_MAX];
      rc = strlen(dir) + sizeof(stored) >= sizeof(published) ? -ENAMETOOLONG :
           bfpilot_io_store_unique_ftp(endpoint, dir, (off_t)content_size,
                                      stream_upload_source, stream_upload_cancelled,
                                      &input, stored, sizeof(stored));
      if ((!rc || rc == -EINPROGRESS) && stored[0]) {
        if (join_path_checked(published, sizeof(published), dir, stored)) rc = -EINPROGRESS;
        pthread_mutex_lock(&g_job.lock);
        snprintf(g_job.destination, sizeof(g_job.destination), "%s", published);
        pthread_mutex_unlock(&g_job.lock);
        job_set_current(published);
      }
      publication_unconfirmed = rc == -EINPROGRESS;
    } else if (named_ftp) {
      input.ftp_root = bfpilot_io_root(endpoint);
      input.upload_id = upload_id;
      rc = bfpilot_io_store_named_ftp(endpoint, final, (off_t)content_size,
                                     stream_upload_source, stream_upload_cancelled,
                                     remember_ftp_stage, NULL, 1, &input, published, sizeof(published));
      publication_unconfirmed = rc == -EINPROGRESS;
    } else {
      rc = bfpilot_io_store_new(endpoint, stage, (off_t)content_size,
                                stream_upload_source, stream_upload_cancelled, &input);
    }
    recv_ms = input.recv_ms;
    bytes = input.consumed;
    write_ms = monotonic_ms() - stream_start - recv_ms;
    if (!rc && (unique_ftp || named_ftp)) {
      atomic_store(&g_job.written_bytes, (long)bytes);
    } else if (!rc) {
      owned = 1;
      atomic_store(&g_job.written_bytes, (long)bytes);
      struct stat staged;
      rc = bfpilot_io_lstat(endpoint, stage, &staged);
      if (!rc && (!S_ISREG(staged.st_mode) || staged.st_size != (off_t)content_size))
        rc = -EIO;
    } else if (!unique_ftp && !named_ftp && input.consumed) {
      bfpilot_log("remote upload failed rc=%d possible stage=%s", rc, stage);
    }
    remaining = 0;
  }
#endif
  if (!rc && !streamed) {
    rc = bfpilot_io_open(endpoint, stage, O_WRONLY | O_CREAT | O_EXCL, 0600, &file);
    if (!rc) owned = 1;
    if (!rc && content_size > 1024 * 1024) bfpilot_io_write_behind(file);
  }
  if (!rc && !streamed) {
    buffer = alloc_aligned_io_buffer(UPLOAD_BUF_SIZE, &aligned);
    if (!buffer) rc = -ENOMEM;
  }
  while (!rc && remaining) {
    if (job_cancelled()) { rc = -ECANCELED; break; }
    const unsigned char *data = buffer;
    size_t size;
    if (initial_size) {
      data = (const unsigned char *)initial;
      size = initial_size;
      initial_size = 0;
    } else {
      size_t want = remaining < UPLOAD_BUF_SIZE ? remaining : UPLOAD_BUF_SIZE;
      long start = monotonic_ms();
      ssize_t got = recv(req->fd, buffer, want, 0);
      recv_ms += monotonic_ms() - start;
      if (got < 0 && errno == EINTR) continue;
      if (got <= 0) {
        rc = job_cancelled() ? -ECANCELED :
             got < 0 && (errno == EAGAIN || errno == EWOULDBLOCK) ? -ETIMEDOUT :
             -(got < 0 ? errno : ECONNRESET);
        break;
      }
      size = (size_t)got;
    }
    remaining -= size;
    atomic_fetch_add(&g_job.read_bytes, (long)size);
    size_t offset = 0;
    long start = monotonic_ms();
    while (!rc && offset < size) {
      if (job_cancelled()) { rc = -ECANCELED; break; }
      ssize_t got = bfpilot_io_write(file, data + offset, size - offset);
      if (got <= 0) { rc = got < 0 ? (int)got : -EIO; break; }
      offset += (size_t)got;
      bytes += (size_t)got;
      since_sync += (unsigned long long)got;
      atomic_fetch_add(&g_job.written_bytes, (long)got);
      atomic_fetch_add(&g_job.copied_bytes, (long)got);
    }
    write_ms += monotonic_ms() - start;
    if (!rc && since_sync >= BFPILOT_WRITEBACK_SYNC_BYTES) {
      start = monotonic_ms();
      rc = bfpilot_io_sync(file);
      sync_ms += monotonic_ms() - start;
      if (!rc) { sync_count++; since_sync = 0; }
    }
  }
  if (!rc && !unique_ftp && !named_ftp && job_cancelled()) rc = -ECANCELED;
  if (!rc && !streamed) {
    long start = monotonic_ms();
    rc = bfpilot_io_sync(file);
    sync_ms += monotonic_ms() - start;
    if (!rc) sync_count++;
  }
  if (file) { int closed = bfpilot_io_close(file); if (!rc) rc = closed; }
#ifdef BFPILOT_ENABLE_NET_READ
  if (!rc && *revision) {
    rc = remote_dav_replace(endpoint, stage, final, prior_etag, previous,
                            sizeof(previous), upload_id);
    publication_unconfirmed = rc == -EINPROGRESS;
    if (publication_unconfirmed) snprintf(published, sizeof(published), "%s", previous);
    if (!rc || publication_unconfirmed) owned = 0;
  }
#endif
  if (!rc && !unique_ftp && !named_ftp && !*revision) {
    int got = bfpilot_io_lstat(endpoint, final, &current);
    if (!exists && !got) rc = -EEXIST;
    else if (exists && (got == -ENOENT || (!got && !remote_identity(&old, &current, 1))))
      rc = -EAGAIN;
    else if (got && got != -ENOENT) rc = got;
    if (!rc && job_cancelled()) rc = -ECANCELED;
    if (!rc) {
      rc = bfpilot_io_rename(endpoint, stage, final, exists);
      /* Losing the publication response can leave the rename status unknown. */
      publication_unconfirmed = streamed ? (rc == -EIO || rc == -ETIMEDOUT) : rc != 0;
    }
    if (!rc) owned = 0;
  }
  if (owned) {
    int cleaned = bfpilot_io_remove(endpoint, stage, 0);
    if (cleaned == -ENOENT) cleaned = 0;
    if (cleaned) bfpilot_log("remote upload cleanup rc=%d retained=%s", cleaned, stage);
    if (!rc && cleaned) rc = cleaned;
  }
  bfpilot_io_end(endpoint);
  free(buffer);
  long elapsed = monotonic_ms() - started;
  pthread_mutex_lock(&g_upload.lock);
  g_upload.elapsed_ms = elapsed;
  g_upload.bytes = bytes;
  g_upload.destination_dev = 0;
  g_upload.error_code = rc ? -rc : 0;
  g_upload.recv_ms = recv_ms;
  g_upload.write_ms = write_ms;
  g_upload.sync_ms = sync_ms;
  g_upload.sync_count = sync_count;
  g_upload.buffer_aligned = aligned;
  const char *destination = published[0] ? published : final;
  snprintf(g_upload.path, sizeof(g_upload.path), "%s", destination);
  pthread_mutex_unlock(&g_upload.lock);
  atomic_store(&g_job.writeback_syncs, sync_count);
  if (rc) {
    errno = -rc;
    const char *message = publication_unconfirmed ?
                          (named_ftp ? "FTP upload or staging cleanup could not be confirmed. Inspect the destination and the staging path." :
                           *revision ? "WebDAV replacement could not be confirmed. Inspect the target and the previous file." :
                                       "Remote upload publication could not be confirmed") :
                          rc == -ECANCELED ? "upload cancelled" :
                          rc == -ECONNRESET ? "short upload" :
                          named_ftp && rc == -EEXIST ? "The FTP server declined this destination. Choose another name or check its permissions." :
                          unique_ftp && rc == -ENOTSUP ? "Server-generated FTP upload is unavailable on this connection" :
                          *revision && rc == -ENOTSUP ? "This WebDAV connection did not confirm guarded replacement. Choose an unused filename." :
                          streamed && rc == -ENOTSUP ? "This connection cannot upload without risking replacement" :
                          rc == -EAGAIN || rc == -ESTALE ? "upload destination changed during transfer" :
                          rc == -EEXIST ? "destination already exists" : strerror(-rc);
    job_end(-1, message);
    upload_receipt_update(upload_id, publication_unconfirmed ? UPLOAD_UNCONFIRMED : UPLOAD_FAILED,
                          message, published);
    if (publication_unconfirmed && published[0]) {
      json_buf_t result = {0};
      if (json_append(&result, "{\"ok\":false,\"error\":") ||
          json_string(&result, message) || json_append(&result, ",\"path\":") ||
          json_string(&result, published) || json_append(&result, "}")) {
        free(result.data);
        return serve_error(req, 502, message);
      }
      return serve_owned(req, 502, result.data, result.len);
    }
    return serve_error(req, publication_unconfirmed ? 502 :
                       rc == -ENOSPC ? 507 :
                       streamed && rc == -ENOTSUP ? 409 :
                       rc == -EAGAIN || rc == -ESTALE || rc == -EEXIST ? 409 : 500, message);
  }
  atomic_store(&g_job.done_files, 1);
  bfpilot_search_mark_stale("network upload");
  int saved_receipt = upload_receipt_update(upload_id, UPLOAD_COMPLETE, NULL,
                                             previous[0] ? previous : published);
  job_end(0, NULL);
  if(saved_receipt)
    return serve_error(req, 502, "Upload was published. Its receipt could not be saved. Check the destination before retrying.");
  json_buf_t response = {0};
  if (json_append(&response, "{\"ok\":true,\"remote\":true,\"path\":") ||
      json_string(&response, destination) ||
      json_appendf(&response, ",\"uploadId\":\"%s\",\"size\":%lu,\"elapsedMs\":%ld,\"averageMBps\":%.2f,"
                   "\"recvMs\":%ld,\"writeMs\":%ld,\"syncMs\":%ld,\"syncCount\":%u,"
                   "\"destinationDev\":0,\"completion\":\"%s\"",
                   upload_id, (unsigned long)bytes, elapsed,
                   elapsed > 0 ? (double)bytes * 1000 / elapsed / (1024 * 1024) : 0,
                   recv_ms, write_ms, sync_ms, sync_count,
                   unique_ftp ? "server-stou" : named_ftp ? "server-stor-rename" :
                   streamed ? "server-put-move" : "server-flush-close-rename") ||
      (previous[0] && (json_append(&response, ",\"previousPath\":") ||
                       json_string(&response, previous))) ||
      json_append(&response, "}")) {
    free(response.data);
    return -1;
  }
  return serve_owned(req, 200, response.data, response.len);
}
