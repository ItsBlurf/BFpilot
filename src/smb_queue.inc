/* Included by remote_io.c. Keeps several SMB reads or writes of one file on
 * the way at once, so a copy does not wait for every reply. One thread uses an
 * endpoint at a time, as with the synchronous calls. */
#define SMB_QUEUE_SLOTS 4
#define SMB_QUEUE_CHUNK (1024U * 1024U)
#define SMB_CREDIT_BYTES 65536U

struct smb_queue;
struct smb_slot {
  struct smb_queue *queue;
  unsigned char *buffer;
  uint64_t offset;
  uint32_t wanted;
  int status, done;
  struct timespec started;
};
struct smb_queue {
  struct smb2_context *smb;
  struct smb2fh *file;
  int writing, abandoned, error;
  unsigned head, count, depth, outstanding;
  uint32_t chunk, used;
  uint64_t position, submitted, limit;
  struct smb_slot slots[SMB_QUEUE_SLOTS];
};

static void smb_queue_free(struct smb_queue *queue) {
  for (int i = 0; i < SMB_QUEUE_SLOTS; i++) free(queue->slots[i].buffer);
  free(queue);
}

static void smb_queue_done(struct smb2_context *smb, int status, void *data, void *context) {
  (void)smb;
  (void)data;
  struct smb_slot *slot = context;
  struct smb_queue *queue = slot->queue;
  slot->status = status;
  slot->done = 1;
  if (!--queue->outstanding && queue->abandoned) smb_queue_free(queue);
}

static long smb_slot_ms(const struct smb_slot *slot) {
  struct timespec now;
  clock_gettime(CLOCK_MONOTONIC, &now);
  return (long)(now.tv_sec - slot->started.tv_sec) * 1000 +
         (now.tv_nsec - slot->started.tv_nsec) / 1000000;
}

/* The caller can spend longer than the library's timeout between two calls, for
 * example on a slow drive. A reply may already be waiting then, so requests do
 * not end by age here. smb_queue_wait_head ends them when the server is silent. */
static int smb_queue_service(struct smb_queue *queue, int events) {
  smb2_set_timeout(queue->smb, 0);
  int rc = smb2_service(queue->smb, events);
  smb2_set_timeout(queue->smb, 10);
  return rc;
}

static int smb_queue_wait_head(struct smb_queue *queue) {
  struct smb_slot *slot = &queue->slots[queue->head];
  struct timespec heard, now;
  clock_gettime(CLOCK_MONOTONIC, &heard);
  while (!slot->done) {
    struct pollfd fd = {.fd = smb2_get_fd(queue->smb),
                        .events = (short)smb2_which_events(queue->smb)};
    int ready = poll(&fd, 1, 1000);
    if (ready < 0 && errno == EINTR) continue;
    clock_gettime(CLOCK_MONOTONIC, &now);
    if (ready == 0) {
      if (now.tv_sec - heard.tv_sec > 10) {
        /* Nothing sent later may reach buffers of this connection. */
        shutdown(smb2_get_fd(queue->smb), SHUT_RDWR);
        return queue->error = -ETIMEDOUT;
      }
      continue;
    }
    heard = now;
    if (ready < 0 || smb_queue_service(queue, fd.revents) < 0)
      return queue->error = -EIO;
  }
  /* A request times out after 10 s. Only queue more when the link is quick
     enough that waiting in line cannot use that time up. */
  long elapsed = smb_slot_ms(slot);
  if (elapsed > 2000) queue->depth = 1;
  else if (elapsed < 500 && queue->depth < SMB_QUEUE_SLOTS) queue->depth++;
  if (slot->status < 0) return queue->error = slot->status;
  return 0;
}

static void smb_queue_pop(struct smb_queue *queue) {
  queue->head = (queue->head + 1) % SMB_QUEUE_SLOTS;
  queue->count--;
  queue->used = 0;
}

static int smb_queue_may_submit(const struct smb_queue *queue) {
  if (!queue->count) return 1;
  uint32_t credits = (queue->chunk - 1) / SMB_CREDIT_BYTES + 1;
  return queue->count < queue->depth &&
         smb2_get_available_credits(queue->smb) >= (int)(credits * (queue->count + 1));
}

static int smb_queue_submit(struct smb_queue *queue, const void *data, uint32_t size) {
  struct smb_slot *slot = &queue->slots[(queue->head + queue->count) % SMB_QUEUE_SLOTS];
  if (!slot->buffer && !(slot->buffer = malloc(queue->chunk))) {
    if (queue->count) {
      queue->depth = queue->count;
      return -EAGAIN;
    }
    return queue->error = -ENOMEM;
  }
  slot->queue = queue;
  slot->offset = queue->submitted;
  slot->wanted = size;
  slot->status = slot->done = 0;
  clock_gettime(CLOCK_MONOTONIC, &slot->started);
  if (data) memcpy(slot->buffer, data, size);
  int rc = queue->writing
      ? smb2_pwrite_async(queue->smb, queue->file, slot->buffer, size, slot->offset, smb_queue_done, slot)
      : smb2_pread_async(queue->smb, queue->file, slot->buffer, size, slot->offset, smb_queue_done, slot);
  if (rc < 0) return queue->error = rc;
  queue->outstanding++;
  queue->count++;
  queue->submitted += size;
  /* Hand it to the socket now. A full socket is served while waiting. */
  if (smb_queue_service(queue, POLLOUT) < 0) return queue->error = -EIO;
  return 0;
}

/* Waits for everything on the way. Read results are dropped. */
static int smb_queue_drain(struct smb_queue *queue) {
  while (queue->count && !queue->error) {
    struct smb_slot *slot = &queue->slots[queue->head];
    if (smb_queue_wait_head(queue)) break;
    uint32_t written = (uint32_t)slot->status;
    while (queue->writing && written < slot->wanted) {
      int rc = written ? smb2_pwrite(queue->smb, queue->file, slot->buffer + written,
                                     slot->wanted - written, slot->offset + written) : -EIO;
      if (rc <= 0) return queue->error = rc < 0 ? rc : -EIO;
      written += (uint32_t)rc;
    }
    smb_queue_pop(queue);
  }
  return queue->error;
}

static ssize_t smb_queue_read(struct smb_queue *queue, void *data, size_t size) {
  if (queue->error) return queue->error;
  if (!size) return 0;
  if (queue->position >= queue->limit) {
    /* Callers probe past the expected end to notice a file that grew. */
    uint32_t want = size > queue->chunk ? queue->chunk : (uint32_t)size;
    int got = smb2_pread(queue->smb, queue->file, data, want, queue->position);
    if (got > 0) queue->position += (uint64_t)got;
    return got;
  }
  while (queue->submitted < queue->limit && smb_queue_may_submit(queue)) {
    uint64_t left = queue->limit - queue->submitted;
    int rc = smb_queue_submit(queue, NULL, left < queue->chunk ? (uint32_t)left : queue->chunk);
    if (rc == -EAGAIN) break;
    if (rc) return rc;
  }
  if (smb_queue_wait_head(queue)) return queue->error;
  struct smb_slot *slot = &queue->slots[queue->head];
  if ((uint32_t)slot->status > slot->wanted) return queue->error = -EIO;
  size_t count = (uint32_t)slot->status - queue->used;
  if (count > size) count = size;
  memcpy(data, slot->buffer + queue->used, count);
  queue->used += (uint32_t)count;
  queue->position += count;
  if (queue->used == (uint32_t)slot->status) {
    int partial = (uint32_t)slot->status < slot->wanted;
    smb_queue_pop(queue);
    if (partial) {
      /* Later requests assumed a full answer. Ask again from here. */
      int rc = smb_queue_drain(queue);
      if (rc) return rc;
      queue->submitted = queue->position;
    }
  }
  return (ssize_t)count;
}

static ssize_t smb_queue_write(struct smb_queue *queue, const void *data, size_t size) {
  if (queue->error) return queue->error;
  if (!size) return 0;
  uint32_t count = size > queue->chunk ? queue->chunk : (uint32_t)size;
  for (;;) {
    if (smb_queue_may_submit(queue)) {
      int rc = smb_queue_submit(queue, data, count);
      if (!rc) break;
      if (rc != -EAGAIN) return rc;
    }
    /* Finish the oldest one. */
    struct smb_slot *slot = &queue->slots[queue->head];
    if (smb_queue_wait_head(queue)) return queue->error;
    if ((uint32_t)slot->status != slot->wanted) {
      int rc = smb_queue_drain(queue);
      if (rc) return rc;
    } else smb_queue_pop(queue);
  }
  queue->position += count;
  return (ssize_t)count;
}

/* Lets the server answer the rest after a failed request. A late answer must
 * not find its file closed. */
static void smb_queue_settle(struct smb_queue *queue) {
  for (int silent = 0; queue->outstanding && smb2_get_fd(queue->smb) >= 0;) {
    struct pollfd fd = {.fd = smb2_get_fd(queue->smb),
                        .events = (short)smb2_which_events(queue->smb)};
    int ready = poll(&fd, 1, 1000);
    if (ready < 0 && errno == EINTR) continue;
    if (ready == 0 && ++silent <= 10) continue;
    if (ready <= 0 || smb_queue_service(queue, fd.revents) < 0) {
      shutdown(smb2_get_fd(queue->smb), SHUT_RDWR);
      return;
    }
    silent = 0;
  }
}

static int smb_queue_close(struct smb_queue *queue) {
  int rc = smb_queue_drain(queue);
  if (rc != -ETIMEDOUT) smb_queue_settle(queue);
  /* The library still owns unanswered requests after a lost connection. Their
     memory goes when it ends them. */
  if (queue->outstanding) queue->abandoned = 1;
  else smb_queue_free(queue);
  return rc;
}

static void smb_queue_start(bfpilot_io_file_t *file, int writing, uint64_t limit) {
  if (!file || !file->remote || file->queue || (!writing && limit <= SMB_QUEUE_CHUNK)) return;
  struct smb2_context *smb = file->endpoint->smb;
  uint32_t maximum = writing ? smb2_get_max_write_size(smb) : smb2_get_max_read_size(smb);
  int64_t offset = smb2_lseek(smb, file->remote, 0, SEEK_CUR, NULL);
  if (!maximum || offset < 0) return;
  struct smb_queue *queue = calloc(1, sizeof(*queue));
  if (!queue) return; /* one request at a time still works */
  queue->smb = smb;
  queue->file = file->remote;
  queue->writing = writing;
  queue->depth = 1;
  queue->chunk = maximum < SMB_QUEUE_CHUNK ? maximum : SMB_QUEUE_CHUNK;
  queue->position = queue->submitted = (uint64_t)offset;
  queue->limit = limit;
  file->queue = queue;
}

void bfpilot_io_read_ahead(bfpilot_io_file_t *file, off_t end) {
  if (end > 0) smb_queue_start(file, 0, (uint64_t)end);
}

void bfpilot_io_write_behind(bfpilot_io_file_t *file) {
  smb_queue_start(file, 1, 0);
}
