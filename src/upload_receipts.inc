/* HTTP delivery can fail after filesystem publication. Retain bounded,
 * process-local receipts addressed by a browser-generated upload ID. */
#define UPLOAD_ID_LENGTH 32
#define UPLOAD_RECEIPT_LIMIT 128

enum upload_outcome {
  UPLOAD_UNKNOWN,
  UPLOAD_PENDING,
  UPLOAD_COMPLETE,
  UPLOAD_FAILED,
  UPLOAD_UNCONFIRMED,
};

struct upload_receipt {
  char id[UPLOAD_ID_LENGTH + 1];
  enum upload_outcome outcome;
  size_t size;
  char error[200];
  char path[1024];
};

static pthread_mutex_t upload_receipts_lock = PTHREAD_MUTEX_INITIALIZER;
static struct upload_receipt upload_receipts[UPLOAD_RECEIPT_LIMIT];
static size_t upload_receipts_next;

static int upload_id_valid(const char *id) {
  return strlen(id) == UPLOAD_ID_LENGTH &&
      strspn(id, "0123456789abcdef") == UPLOAD_ID_LENGTH;
}

/* upload_receipts_lock is held by the caller. */
static struct upload_receipt *upload_receipt_find(const char *id) {
  for(size_t i = 0; i < UPLOAD_RECEIPT_LIMIT; i++) {
    if(!strcmp(upload_receipts[i].id, id)) return &upload_receipts[i];
  }
  return NULL;
}

static int upload_receipt_begin(const char *id, size_t size) {
  if(!*id) return 0;
  pthread_mutex_lock(&upload_receipts_lock);
  int rc = -ENOBUFS;
  if(upload_receipt_find(id)) rc = -EEXIST;
  else for(size_t i = 0; i < UPLOAD_RECEIPT_LIMIT; i++) {
    size_t index = (upload_receipts_next + i) % UPLOAD_RECEIPT_LIMIT;
    struct upload_receipt *receipt = &upload_receipts[index];
    if(receipt->outcome == UPLOAD_PENDING) continue;
    *receipt = (struct upload_receipt){.outcome = UPLOAD_PENDING, .size = size};
    memcpy(receipt->id, id, sizeof(receipt->id));
    upload_receipts_next = (index + 1) % UPLOAD_RECEIPT_LIMIT;
    rc = 0;
    break;
  }
  pthread_mutex_unlock(&upload_receipts_lock);
  return rc;
}

static void upload_receipt_finish_path(const char *id, enum upload_outcome outcome,
                                       const char *error, const char *path) {
  if(!*id) return;
  pthread_mutex_lock(&upload_receipts_lock);
  struct upload_receipt *receipt = upload_receipt_find(id);
  if(receipt && receipt->outcome == UPLOAD_PENDING) {
    receipt->outcome = outcome;
    if(error) snprintf(receipt->error, sizeof(receipt->error), "%s", error);
    if(path) snprintf(receipt->path, sizeof(receipt->path), "%s", path);
  }
  pthread_mutex_unlock(&upload_receipts_lock);
}

static void upload_receipt_finish(const char *id, enum upload_outcome outcome,
                                  const char *error) {
  upload_receipt_finish_path(id, outcome, error, NULL);
}

static int upload_status_request(const http_request_t *req) {
  char id[UPLOAD_ID_LENGTH + 1];
  if(!websrv_get_query_arg(req, "uploadId", id, sizeof(id)) || !upload_id_valid(id))
    return serve_error(req, 400, "invalid upload ID");
  struct upload_receipt snapshot = {0};
  pthread_mutex_lock(&upload_receipts_lock);
  struct upload_receipt *receipt = upload_receipt_find(id);
  if(receipt) snapshot = *receipt;
  pthread_mutex_unlock(&upload_receipts_lock);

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
     json_append(&b, "}") != 0) {
    free(b.data);
    return -1;
  }
  return serve_owned(req, 200, b.data, b.len);
}
