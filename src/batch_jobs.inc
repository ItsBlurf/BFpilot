/* Copy, move or delete several items as one job. The list lives here, so the
 * work goes on when the page is closed. Each item runs through the same worker
 * as a single one, and the first failure ends the job. */

struct batch_item {
  char *path;
  int   replace, covered;
  char expected[ENTRY_STAMP], approved[ENTRY_STAMP];
};

struct batch_arg {
  char              verb[8];
  char              dst[1024];
  struct batch_item *items;
  size_t            count;
};

static void
batch_free(struct batch_arg *a) {
  if(!a) return;
  for(size_t i = 0; i < a->count; i++) free(a->items[i].path);
  free(a->items);
  free(a);
}

/* "path" adds an item and "replace=1" after it allows replacing its target. */
static int
batch_parse(const char *body, struct batch_arg *a) {
  size_t room = 0;
  for(const char *cursor = body; cursor && *cursor;) {
    const char *amp = strchr(cursor, '&');
    size_t size = amp ? (size_t)(amp - cursor) : strlen(cursor);
    if(size > 5 && !strncmp(cursor, "path=", 5)) {
      char path[1024];
      if(a->count >= BFPILOT_DOWNLOAD_MAX_PATHS) return -E2BIG;
      if(form_component_decode(cursor + 5, size - 5, path, sizeof(path)) != 0)
        return -EINVAL;
      (void)bfpilot_path_decode_byte_tokens(path);
      if(a->count == room) {
        size_t next = room ? room * 2 : 16;
        struct batch_item *items = realloc(a->items, next * sizeof(*items));
        if(!items) return -ENOMEM;
        a->items = items;
        room = next;
      }
      char *copy = strdup(path);
      if(!copy) return -ENOMEM;
      a->items[a->count++] = (struct batch_item){.path = copy};
    } else if(size > 9 && !strncmp(cursor, "expected=", 9)) {
      if(!a->count || form_component_decode(cursor + 9, size - 9,
          a->items[a->count - 1].expected, ENTRY_STAMP)) return -EINVAL;
    } else if(size > 9 && !strncmp(cursor, "approved=", 9)) {
      if(!a->count || form_component_decode(cursor + 9, size - 9,
          a->items[a->count - 1].approved, ENTRY_STAMP)) return -EINVAL;
    } else if(size == 9 && !strncmp(cursor, "replace=1", 9)) {
      if(!a->count) return -EINVAL;
      a->items[a->count - 1].replace = 1;
    }
    cursor = amp ? amp + 1 : NULL;
  }
  return a->count ? 0 : -EINVAL;
}

static int
batch_path_ok(const char *path) {
#ifdef BFPILOT_ENABLE_NTFS_IMAGE
  if(bfpilot_ntfs_path(path)) return 0;
#endif
  return path_is_safe(path) && !bfpilot_io_network_path(path);
}

static void *
batch_worker(void *context) {
  struct batch_arg *a = context;
  int is_delete = !strcmp(a->verb, "delete");
  size_t done = 0;
  long batch_start_ms = monotonic_ms();
  for(; done < a->count; done++) {
    if(done) job_reset(a->verb, 0);
    atomic_store(&g_job.batch_index, (int)done + 1);
    if(job_cancelled()) {
      errno = ECANCELED;
      job_end(-1, "cancelled");
      break;
    }
    if(is_delete) {
      struct delete_arg *item = calloc(1, sizeof(*item));
      if(!item) { errno = ENOMEM; job_end(-1, "alloc"); break; }
      memcpy(item->expected, a->items[done].expected, ENTRY_STAMP);
      snprintf(item->path, sizeof(item->path), "%s", a->items[done].path);
      delete_worker(item);
    } else {
      struct copy_arg *item = calloc(1, sizeof(*item));
      if(!item) { errno = ENOMEM; job_end(-1, "alloc"); break; }
      memcpy(item->expected, a->items[done].expected, ENTRY_STAMP);
      snprintf(item->src, sizeof(item->src), "%s", a->items[done].path);
      snprintf(item->dst, sizeof(item->dst), "%s", a->dst);
      item->is_move = !strcmp(a->verb, "move");
      memcpy(item->approved, a->items[done].approved, ENTRY_STAMP);
      item->overwrite = a->items[done].replace;
      copy_worker(item);
    }
    if(atomic_load(&g_job.last_rc)) break;
  }
  bfpilot_log("transfer batch end verb=%s done=%lu total=%lu", a->verb,
              (unsigned long)done, (unsigned long)a->count);
  int rc = done < a->count, cancelled = atomic_load(&g_job.cancel);
  char verb[sizeof(a->verb)], detail[256];
  snprintf(verb, sizeof(verb), "%s", a->verb);
  if(rc) snprintf(detail, sizeof(detail), "%s", g_job.error);
  else if(a->count == 1) snprintf(detail, sizeof(detail), "%s", path_basename(a->items[0].path));
  else snprintf(detail, sizeof(detail), "%lu items", (unsigned long)a->count);
  batch_free(a);
  atomic_store(&g_job.batch_running, 0);
  atomic_store(&g_job.busy, 0);
  if(!cancelled) job_notice(verb, rc, detail, monotonic_ms() - batch_start_ms);
  return NULL;
}

/* Lists the items whose target name is taken and not approved for replacing. */
static int
batch_conflicts(struct batch_arg *a, json_buf_t *b, int *found) {
  bfpilot_io_t *endpoint = NULL;
  int rc = bfpilot_io_endpoint(a->dst, &endpoint);
  if(!rc) rc = json_append(b, "{\"ok\":false,\"error\":\"destination already exists\","
                              "\"conflicts\":[");
  for(size_t i = 0; !rc && i < a->count; i++) {
    struct batch_item *item = &a->items[i];
    if(item->replace && !*item->approved) continue;
    char target[1024];
    struct stat st;
    const char *name = path_basename(a->items[i].path);
    if(join_path_checked(target, sizeof(target), a->dst, name) != 0) {
      rc = -ENAMETOOLONG;
      break;
    }
    int state = bfpilot_io_lstat(endpoint, target, &st);
    if(state && state != -ENOENT) { rc = state; break; }
    char actual[ENTRY_STAMP] = "";
    if(!state && !bfpilot_io_virtual_path(a->dst)) {
      rc = approval_stamp(target, &st, actual);
      if(rc) break;
    }
    if(item->replace) {
      if(state || strcmp(item->approved, actual)) rc = -EAGAIN;
    } else if(!state) {
      strcpy(item->approved, actual);
      rc = json_appendf(b, "%s%lu", (*found)++ ? "," : "", (unsigned long)i);
    }
  }
  bfpilot_io_end(endpoint);
  if(!rc) rc = json_append(b, "],\"stamps\":[");
  int first = 1;
  for(size_t i = 0; !rc && i < a->count; i++) {
    if(a->items[i].replace || !*a->items[i].approved) continue;
    rc = json_appendf(b, "%s\"%s\"", first ? "" : ",", a->items[i].approved);
    first = 0;
  }
  if(!rc) rc = json_append(b, "]}");
  return rc == -1 ? -ENOMEM : rc;
}

int
transfer_batch_request(const http_request_t *req, const char *initial_data,
                       size_t initial_size, size_t content_size) {
  char *body = NULL;
  if(read_request_body(req, initial_data, initial_size, content_size,
                       BFPILOT_DOWNLOAD_FORM_MAX_SIZE, &body) != 0)
    return serve_error(req, errno == EFBIG ? 413 : 500,
                       errno == EFBIG ? "action request is too large" : strerror(errno));
  struct batch_arg *a = calloc(1, sizeof(*a));
  if(!a) {
    free(body);
    return serve_error(req, 500, "alloc");
  }
  int rc = form_get_arg(body, "verb", a->verb, sizeof(a->verb)) ? 0 : -EINVAL;
  int is_delete = !strcmp(a->verb, "delete");
  if(!rc && !is_delete &&
     ((strcmp(a->verb, "copy") && strcmp(a->verb, "move")) ||
      !form_get_arg(body, "dst", a->dst, sizeof(a->dst)))) rc = -EINVAL;
  if(!rc) rc = batch_parse(body, a);
  free(body);
  if(rc) {
    batch_free(a);
    return serve_error(req, rc == -E2BIG ? 413 : rc == -ENOMEM ? 500 : 400,
                       rc == -E2BIG ? "too many selected paths" : "invalid selection");
  }
  int ok = is_delete || batch_path_ok(a->dst);
  for(size_t i = 0; ok && i < a->count; i++) {
    const char *path = a->items[i].path;
    ok = batch_path_ok(path) && *path_basename(path) &&
         (is_delete ? !delete_path_protected(path) : strcmp(path, a->dst) != 0);
  }
  if(!ok) {
    batch_free(a);
    return serve_error(req, 400, "these items cannot be handled together");
  }
  /* A recursive parent already includes each selected child. Keep the
   * first of any duplicate paths and retain the order of independent roots. */
  for(size_t i = 0; i < a->count; i++) {
    struct batch_item *item = &a->items[i];
    for(size_t j = 0; j < a->count; j++) {
      if(j != i && path_is_same_or_child(a->items[j].path, item->path) &&
         (j < i || strcmp(item->path, a->items[j].path))) {
        item->covered = 1;
        break;
      }
    }
    /* Legacy requests omit both revisions. A selection-aware client
     * must also identify the local destination it approved. */
    if(!is_delete && item->replace && *item->expected && !*item->approved &&
       !bfpilot_io_virtual_path(a->dst)) {
      batch_free(a);
      return serve_error(req, 409, "The destination changed. Check the folder before retrying.");
    }
    if(!bfpilot_io_virtual_path(item->path)) {
      struct stat st;
      if(lstat(item->path, &st) || !stamp_matches(item->expected, &st)) {
        batch_free(a);
        return serve_error(req, 409, "Selection changed. Refresh and try again.");
      }
      if(is_delete && path_is_mount(item->path, &st)) {
        batch_free(a);
        return serve_error(req, 403, whole_drive);
      }
      entry_stamp(item->expected, &st);
    }
  }
  size_t kept = 0;
  for(size_t i = 0; i < a->count; i++) {
    if(a->items[i].covered) free(a->items[i].path);
    else a->items[kept++] = a->items[i];
  }
  a->count = kept;
  if(!is_delete) {
    /* An overwrite decision can never resolve two incoming names. */
    for(size_t i = 1; i < kept; ++i) {
      const char *name = path_basename(a->items[i].path);
      for(size_t j = 0; j < i; ++j) {
        if(!strcmp(name, path_basename(a->items[j].path))) {
          batch_free(a);
          return serve_error(req, 409, "Two selected items have the same name. Transfer them separately.");
        }
      }
    }
    json_buf_t b = {0};
    int found = 0;
    rc = batch_conflicts(a, &b, &found);
    if(rc || found) {
      batch_free(a);
      if(!rc) return serve_owned(req, 409, b.data, b.len);
      free(b.data);
      if(rc == -EAGAIN) return serve_error(req, 409, "The destination changed. Check the folder before retrying.");
      return serve_error(req, net_http_status(rc), net_error_text(rc));
    }
    free(b.data);
  }
  if(!job_begin(a->verb)) {
    batch_free(a);
    return serve_error(req, 409, "another file-manager job is already running");
  }
  unsigned long sequence = atomic_load(&job_sequence);
  size_t count = a->count;
  atomic_store(&g_job.batch_total, (int)count);
  atomic_store(&g_job.batch_running, 1);
  bfpilot_log("transfer batch begin verb=%s items=%lu dst=%s", a->verb,
              (unsigned long)count, a->dst);
  pthread_t thread;
  pthread_attr_t attr;
  pthread_attr_init(&attr);
  pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
  rc = pthread_attr_setstacksize(&attr, 512 * 1024);
  if(!rc) rc = pthread_create(&thread, &attr, batch_worker, a);
  pthread_attr_destroy(&attr);
  if(rc) {
    batch_free(a);
    atomic_store(&g_job.batch_running, 0);
    errno = rc;
    job_end(-1, "could not start job");
    return serve_error(req, 500, "could not start job");
  }
  char response[112];
  int length = snprintf(response, sizeof(response), "{\"ok\":true,\"jobId\":%lu,\"count\":%lu}", sequence,
                        (unsigned long)count);
  return websrv_send(req->fd, 200, "application/json", response, (size_t)length);
}
