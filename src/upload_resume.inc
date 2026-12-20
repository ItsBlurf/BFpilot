/* A browser supplies an old receipt ID, never a temporary filename. Only a
 * connection loss or cancellation explicitly saved by this uploader qualifies. */
#define UPLOAD_RESUME_MIN (64u << 20)
#define UPLOAD_INTERRUPTED "Upload interrupted. Select the same file to resume."
struct upload_resume {
  char previous[UPLOAD_ID_LENGTH + 1], hash[65];
  size_t offset;
  int keep, discard;
  struct upload_receipt receipt;
};

static int upload_resume_args(const http_request_t *req, struct upload_resume *r) {
  char flag[12] = {0};
  errno = 0;
  if(!websrv_get_query_arg(req, "partial", flag, sizeof(flag))) {
    if(errno || websrv_get_query_arg(req, "previous", r->previous, sizeof(r->previous)) || errno ||
       websrv_get_query_arg(req, "prefix", r->hash, sizeof(r->hash)) || errno) return -1;
    return 0;
  }
  r->discard = !strcmp(flag, "restart");
  /* Restart discards only the old prefix. Save any new interruption. */
  r->keep = r->discard || !strcmp(flag, "keep");
  if(!r->keep) return -1;
  errno = 0;
  if(!websrv_get_query_arg(req, "previous", r->previous, sizeof(r->previous)))
    return errno || r->discard ? -1 : 0;
  if(!upload_id_valid(r->previous)) return -1;
  if(r->discard) return 0;
  return websrv_get_query_arg(req, "prefix", r->hash, sizeof(r->hash)) &&
         strlen(r->hash) == 64 && strspn(r->hash, "0123456789abcdef") == 64 ? 0 : -1;
}

static int upload_resume_lookup(struct upload_resume *r, const char *dest, size_t length) {
  if(!*r->previous) return 0;
  pthread_mutex_lock(&upload_receipts_lock);
  struct upload_slot *slot = upload_receipts_load() ? NULL : upload_receipt_find(r->previous);
  if(slot) upload_slot_get(slot, &r->receipt);
  pthread_mutex_unlock(&upload_receipts_lock);
  const struct upload_receipt *prior = &r->receipt;
  if(prior->outcome != UPLOAD_FAILED || strcmp(prior->destination, dest) ||
     strcmp(prior->error, UPLOAD_INTERRUPTED) || !prior->path[0] ||
     prior->size < UPLOAD_RESUME_MIN || prior->size > LONG_MAX ||
     (r->discard ? length != prior->size : (!length || length >= prior->size))) return -1;
  if(!r->discard) r->offset = (size_t)prior->size - length;
  return 0;
}

static int upload_resume_file(struct upload_resume *r, const char *fresh) {
  const char *path = r->receipt.path;
  const char *base = strrchr(fresh, '/');
  /* Validate against a newly resolved private staging directory. */
  if(!base || strncmp(fresh, path, (size_t)(base - fresh + 1))) return -ESTALE;
  const char *name = path + (base - fresh + 1);
  if(strncmp(name, "upload-", 7) || !name[7] ||
     strspn(name + 7, "0123456789-") != strlen(name + 7)) return -ESTALE;
  struct stat st, named;
  if(lstat(path, &named) || !S_ISREG(named.st_mode) || named.st_nlink != 1 ||
     named.st_size <= 0 || (uint64_t)named.st_size >= r->receipt.size) return -ESTALE;
  if(r->discard) return unlink(path) ? -errno : 0;
  if((uint64_t)named.st_size != r->offset) return -ESTALE;
  int fd = open(path, O_RDWR | O_NOFOLLOW);
  if(fd < 0) return -errno;
  int rc = 0;
  if(fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_nlink != 1 ||
     st.st_dev != named.st_dev || st.st_ino != named.st_ino ||
     st.st_size != named.st_size) rc = -ESTALE;
  CSha256 ctx;
  Sha256_Init(&ctx);
  unsigned char *block = rc ? NULL : malloc(256u << 10);
  if(!rc && !block) rc = -ENOMEM;
  for(size_t left = r->offset; !rc && left;) {
    if(job_cancelled()) { rc = -ECANCELED; break; }
    ssize_t got = read(fd, block, left > (256u << 10) ? (256u << 10) : left);
    if(got < 0 && errno == EINTR) continue;
    if(got <= 0) { rc = got ? -errno : -EIO; break; }
    Sha256_Update(&ctx, block, (size_t)got);
    left -= (size_t)got;
  }
  free(block);
  if(!rc) {
    unsigned char hash[32];
    char text[65];
    Sha256_Final(&ctx, hash);
    for(int i = 0; i < 32; i++) snprintf(text + 2*i, 3, "%02x", hash[i]);
    if(strcmp(text, r->hash)) rc = -ESTALE;
  }
  if(!rc && (lstat(path, &named) || st.st_dev != named.st_dev || st.st_ino != named.st_ino ||
      named.st_nlink != 1 || st.st_size != named.st_size || st.st_mtime != named.st_mtime))
    rc = -ESTALE;
  /* Rotate the name so the previous receipt cannot append or delete it again. */
  if(!rc && (!lstat(fresh, &named) || errno != ENOENT)) rc = -EEXIST;
  if(!rc && rename(path, fresh)) rc = -errno;
  if(rc) { close(fd); return rc; }
  return fd;
}
