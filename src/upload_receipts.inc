/* Record admission and its result in a bounded ring. Each slot is replaced
 * atomically so an interrupted save leaves the last complete record readable. */
#define UPLOAD_ID_LENGTH 32
#define UPLOAD_RECEIPT_LIMIT 128
#ifndef BFPILOT_UPLOAD_RECEIPT_DIR
#define BFPILOT_UPLOAD_RECEIPT_DIR BFPILOT_DATA_DIR "/upload-receipts"
#endif

enum upload_outcome {
  UPLOAD_UNKNOWN,
  UPLOAD_PENDING,
  UPLOAD_COMPLETE,
  UPLOAD_FAILED,
  UPLOAD_UNCONFIRMED,
};

struct upload_receipt {
  uint64_t serial;
  uint64_t size;
  uint32_t outcome;
  char id[UPLOAD_ID_LENGTH + 1];
  char path[1024];
  char destination[1024];
  char error[200];
  char format[7];
  uint32_t checksum;
};
_Static_assert(sizeof(struct upload_receipt) == 2312, "upload receipt layout");

static pthread_mutex_t upload_receipts_lock = PTHREAD_MUTEX_INITIALIZER;
/* What is kept in memory of each record. text holds path, destination and
 * error one after the other, so a record takes its own length instead of the
 * fixed size it has on disk. */
struct upload_slot {
  uint64_t serial;
  uint64_t size;
  uint32_t outcome;
  char id[UPLOAD_ID_LENGTH + 1];
  char *text;
};
static struct upload_slot upload_slots[UPLOAD_RECEIPT_LIMIT];
static size_t upload_receipts_next;
static uint64_t upload_receipts_serial;
static int upload_receipts_directory = -1;
static int write_all_fd(int fd, const void *data, size_t size);

static int upload_id_valid(const char *id) {
  return strlen(id) == UPLOAD_ID_LENGTH &&
      strspn(id, "0123456789abcdef") == UPLOAD_ID_LENGTH;
}

static uint32_t upload_receipt_checksum(const struct upload_receipt *receipt) {
  const unsigned char *bytes = (const unsigned char *)receipt;
  uint32_t hash = UINT32_C(2166136261);
  for(size_t i = 0; i < offsetof(struct upload_receipt, checksum); ++i)
    hash = (hash ^ bytes[i]) * UINT32_C(16777619);
  return hash;
}

static char *upload_slot_text(const struct upload_receipt *receipt) {
  size_t path = strlen(receipt->path) + 1;
  size_t destination = strlen(receipt->destination) + 1;
  size_t error = strlen(receipt->error) + 1;
  char *text = malloc(path + destination + error);
  if(!text) return NULL;
  memcpy(text, receipt->path, path);
  memcpy(text + path, receipt->destination, destination);
  memcpy(text + path + destination, receipt->error, error);
  return text;
}

/* Takes text, which upload_slot_text made from the same receipt. */
static void upload_slot_set(struct upload_slot *slot, const struct upload_receipt *receipt,
                            char *text) {
  free(slot->text);
  slot->serial = receipt->serial;
  slot->size = receipt->size;
  slot->outcome = receipt->outcome;
  memcpy(slot->id, receipt->id, sizeof(slot->id));
  slot->text = text;
}

static void upload_slot_get(const struct upload_slot *slot, struct upload_receipt *receipt) {
  memset(receipt, 0, sizeof(*receipt));
  memcpy(receipt->format, "BFUP001", sizeof(receipt->format));
  receipt->serial = slot->serial;
  receipt->size = slot->size;
  receipt->outcome = slot->outcome;
  memcpy(receipt->id, slot->id, sizeof(receipt->id));
  const char *text = slot->text ? slot->text : "\0\0";
  snprintf(receipt->path, sizeof(receipt->path), "%s", text);
  text += strlen(text) + 1;
  snprintf(receipt->destination, sizeof(receipt->destination), "%s", text);
  text += strlen(text) + 1;
  snprintf(receipt->error, sizeof(receipt->error), "%s", text);
}

/* Reports a record as unconfirmed even if its message no longer fits in memory. */
static void upload_slot_unconfirmed(struct upload_slot *slot, const char *error) {
  struct upload_receipt receipt;
  upload_slot_get(slot, &receipt);
  receipt.outcome = slot->outcome = UPLOAD_UNCONFIRMED;
  snprintf(receipt.error, sizeof(receipt.error), "%s", error);
  char *text = upload_slot_text(&receipt);
  if(text) upload_slot_set(slot, &receipt, text);
}

static int upload_receipt_read(int directory, const char *name, struct upload_receipt *receipt) {
  int fd = bfpilot_fs_openat(directory, name, O_RDONLY | O_NONBLOCK | O_NOFOLLOW, 0);
  if(fd < 0) return -errno;
  struct stat st;
  int rc = fstat(fd, &st) ? -errno : 0;
  if(!rc && (!S_ISREG(st.st_mode) || (st.st_mode & 077) || st.st_size != (off_t)sizeof(*receipt) ||
             (st.st_uid != geteuid() && st.st_uid != 0)))
    rc = -EPROTO;
  size_t used = 0;
  while(!rc && used < sizeof(*receipt)) {
    ssize_t n = read(fd, (unsigned char *)receipt + used, sizeof(*receipt) - used);
    if(n < 0 && errno == EINTR) continue;
    if(n <= 0) rc = n < 0 ? -errno : -EIO;
    else used += (size_t)n;
  }
  close(fd);
  if(rc) return rc;
  if(memcmp(receipt->format, "BFUP001", sizeof(receipt->format)) ||
     !receipt->serial || receipt->size > LONG_MAX ||
     receipt->outcome < UPLOAD_PENDING || receipt->outcome > UPLOAD_UNCONFIRMED ||
     receipt->id[UPLOAD_ID_LENGTH] || !upload_id_valid(receipt->id) ||
     !memchr(receipt->path, 0, sizeof(receipt->path)) ||
     !memchr(receipt->destination, 0, sizeof(receipt->destination)) ||
     !memchr(receipt->error, 0, sizeof(receipt->error)) ||
     receipt->checksum != upload_receipt_checksum(receipt))
    return -EPROTO;
  return 0;
}

/* Called with the mutex held. A disk pending record is only ever reported as
 * unconfirmed after restart. File size or path existence cannot prove success. */
static int upload_receipts_load(void) {
  if(upload_receipts_directory >= 0) return 0;
  if(mkdir(BFPILOT_UPLOAD_RECEIPT_DIR, 0700) && errno != EEXIST) return -errno;
  int directory = open(BFPILOT_UPLOAD_RECEIPT_DIR, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
  if(directory < 0) return -errno;
  struct stat st;
  int rc = fstat(directory, &st) ? -errno : 0;
  if(!rc && st.st_uid != geteuid() && st.st_uid != 0) rc = -EACCES;
  if(!rc && (st.st_mode & 077)) {
    /* Old receipts can no longer prove success. Keep them intact and
       report unknown for earlier IDs. Never resubmit an upload here. */
    if(close(directory)) return -errno;
    char parent[1024], saved[96];
    int n = snprintf(parent, sizeof(parent), "%s", BFPILOT_UPLOAD_RECEIPT_DIR);
    if(n < 0 || (size_t)n >= sizeof(parent)) return -ENAMETOOLONG;
    char *leaf = strrchr(parent, '/');
    if(!leaf || leaf == parent) return -EINVAL;
    *leaf++ = 0;
    directory = bfpilot_fs_isolate_store(parent, leaf, saved, sizeof(saved));
    if(directory < 0) return directory;
    bfpilot_log("exposed upload receipts retained under %s", saved);
  }
  /* A previous failed read may have populated only part of the ring. */
  for(size_t i = 0; i < UPLOAD_RECEIPT_LIMIT; ++i) free(upload_slots[i].text);
  memset(upload_slots, 0, sizeof(upload_slots));
  uint64_t latest = 0;
  size_t next = 0;
  for(size_t i = 0; !rc && i < UPLOAD_RECEIPT_LIMIT; ++i) {
    char name[24];
    snprintf(name, sizeof(name), "slot-%03zu.receipt", i);
    struct upload_receipt entry;
    rc = upload_receipt_read(directory, name, &entry);
    if(rc == -ENOENT) { rc = 0; continue; }
    /* One damaged record, for example after a power cut, must not refuse every
     * later upload. Its upload is reported as unknown and the slot is reused. */
    if(rc == -EPROTO) {
      bfpilot_log("upload receipt %s is damaged and ignored", name);
      rc = 0;
      continue;
    }
    if(rc) break;
    if(entry.serial > latest) {
      latest = entry.serial;
      next = (i + 1) % UPLOAD_RECEIPT_LIMIT;
    }
    if(entry.outcome == UPLOAD_PENDING) {
      entry.outcome = UPLOAD_UNCONFIRMED;
      snprintf(entry.error, sizeof(entry.error),
               "BFpilot restarted during the upload. Check the destination and any retained file before retrying.");
    }
    char *text = upload_slot_text(&entry);
    if(!text) { rc = -ENOMEM; break; }
    upload_slot_set(&upload_slots[i], &entry, text);
  }
  if(rc) {
    close(directory);
    bfpilot_log("upload receipt store unavailable rc=%d", rc);
    return rc;
  }
  upload_receipts_directory = directory;
  upload_receipts_serial = latest;
  upload_receipts_next = next;
  return 0;
}

static int upload_receipt_save(size_t slot, struct upload_receipt *receipt) {
  char name[24], temporary[24];
  snprintf(name, sizeof(name), "slot-%03zu.receipt", slot);
  snprintf(temporary, sizeof(temporary), "slot-%03zu.tmp", slot);
  int dir = upload_receipts_directory;
  /* A previous process can leave the reserved slot's temporary file behind. */
  if(bfpilot_fs_unlinkat(dir, temporary, 0) && errno != ENOENT) return -errno;
  int fd = bfpilot_fs_openat(dir, temporary, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
  if(fd < 0) return -errno;
  receipt->checksum = upload_receipt_checksum(receipt);
  char *text = upload_slot_text(receipt);
  int rc = !text ? -ENOMEM : write_all_fd(fd, receipt, sizeof(*receipt)) || fsync(fd) ? -errno : 0;
  if(close(fd) && !rc) rc = -errno;
  if(!rc && bfpilot_fs_renameat(dir, temporary, dir, name)) rc = -errno;
  if(rc) {
    (void)bfpilot_fs_unlinkat(dir, temporary, 0);
    free(text);
    return rc;
  }
  /* Once renamed, this is the record a restarted process will see. */
  upload_slot_set(&upload_slots[slot], receipt, text);
  return fsync(dir) ? -errno : 0;
}

/* upload_receipts_lock is held by the caller. */
static struct upload_slot *upload_receipt_find(const char *id) {
  for(size_t i = 0; i < UPLOAD_RECEIPT_LIMIT; i++) {
    if(!strcmp(upload_slots[i].id, id)) return &upload_slots[i];
  }
  return NULL;
}

static int upload_receipt_begin(const char *id, size_t size, const char *destination) {
  if(!*id) return 0;
  pthread_mutex_lock(&upload_receipts_lock);
  int rc = upload_receipts_load();
  if(rc) goto done;
  rc = -ENOBUFS;
  if(upload_receipt_find(id)) rc = -EEXIST;
  else if(upload_receipts_serial == UINT64_MAX) rc = -EOVERFLOW;
  else for(size_t i = 0; i < UPLOAD_RECEIPT_LIMIT; i++) {
    size_t index = (upload_receipts_next + i) % UPLOAD_RECEIPT_LIMIT;
    struct upload_slot *receipt = &upload_slots[index];
    if(receipt->outcome == UPLOAD_PENDING) continue;
    struct upload_receipt next = {.outcome = UPLOAD_PENDING, .size = size,
                                  .serial = upload_receipts_serial + 1};
    memcpy(next.format, "BFUP001", sizeof(next.format));
    memcpy(next.id, id, sizeof(next.id));
    snprintf(next.destination, sizeof(next.destination), "%s", destination);
    rc = upload_receipt_save(index, &next);
    if(receipt->serial == next.serial) {
      upload_receipts_serial = next.serial;
      upload_receipts_next = (index + 1) % UPLOAD_RECEIPT_LIMIT;
      if(rc) upload_slot_unconfirmed(receipt, "Upload receipt could not be saved.");
    }
    break;
  }
done:
  pthread_mutex_unlock(&upload_receipts_lock);
  return rc;
}

static int upload_receipt_update(const char *id, enum upload_outcome outcome,
                                  const char *error, const char *path) {
  if(!id || !*id) return 0;
  pthread_mutex_lock(&upload_receipts_lock);
  struct upload_slot *receipt = upload_receipt_find(id);
  int rc = -ENOENT;
  if(receipt && receipt->outcome == UPLOAD_PENDING) {
    struct upload_receipt next;
    upload_slot_get(receipt, &next);
    next.outcome = outcome;
    if(error) snprintf(next.error, sizeof(next.error), "%s", error);
    if(path) snprintf(next.path, sizeof(next.path), "%s", path);
    rc = upload_receipt_save((size_t)(receipt - upload_slots), &next);
    if(rc && outcome != UPLOAD_PENDING)
      upload_slot_unconfirmed(receipt, "Upload receipt could not be saved. Check the destination before retrying.");
  }
  pthread_mutex_unlock(&upload_receipts_lock);
  if(rc) bfpilot_log("upload receipt save failed rc=%d", rc);
  return rc;
}

static int upload_receipt_finish(const char *id, enum upload_outcome outcome,
                                  const char *error) {
  return upload_receipt_update(id, outcome, error, NULL);
}

static int upload_status_request(const http_request_t *req) {
  char id[UPLOAD_ID_LENGTH + 1];
  if(!websrv_get_query_arg(req, "uploadId", id, sizeof(id)) || !upload_id_valid(id))
    return serve_error(req, 400, "invalid upload ID");
  struct upload_receipt snapshot = {0};
  pthread_mutex_lock(&upload_receipts_lock);
  int rc = upload_receipts_load();
  if(!rc) {
    struct upload_slot *receipt = upload_receipt_find(id);
    if(receipt) upload_slot_get(receipt, &snapshot);
  }
  pthread_mutex_unlock(&upload_receipts_lock);
  if(rc) return serve_error(req, 503, "Upload receipt storage is unavailable");

  static const char *const states[] = {
    [UPLOAD_UNKNOWN] = "unknown",
    [UPLOAD_PENDING] = "pending",
    [UPLOAD_COMPLETE] = "complete",
    [UPLOAD_FAILED] = "failed",
    [UPLOAD_UNCONFIRMED] = "unconfirmed",
  };
  json_buf_t b = {0};
  if(json_appendf(&b, "{\"ok\":true,\"uploadId\":\"%s\",\"state\":\"%s\","
                     "\"size\":%llu,\"error\":", id, states[snapshot.outcome],
                     (unsigned long long)snapshot.size) != 0 ||
     json_string(&b, snapshot.error) != 0 ||
     (snapshot.path[0] && (json_append(&b, ",\"path\":") != 0 ||
                          json_string(&b, snapshot.path) != 0)) ||
     (snapshot.destination[0] && (json_append(&b, ",\"destination\":") != 0 ||
                                 json_string(&b, snapshot.destination) != 0)) ||
     json_append(&b, "}") != 0) {
    free(b.data);
    return -1;
  }
  return serve_owned(req, 200, b.data, b.len);
}
