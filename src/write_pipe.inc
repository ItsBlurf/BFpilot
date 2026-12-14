/* Two buffers and one writer thread, so receiving goes on while the last part
 * is written. One thread fills, the writer empties in the same order. */
#define WRITE_PIPE_BLOCK (2U * 1024U * 1024U)

typedef int (*write_pipe_fn)(void *context, const unsigned char *data, size_t size);

struct write_pipe {
  pthread_mutex_t lock;
  pthread_cond_t  changed;
  pthread_t       thread;
  unsigned char  *block[2];
  size_t          used[2];
  int             full[2];
  int             fill, stop, error;
  write_pipe_fn   write;
  void           *context;
};

static void *write_pipe_thread(void *opaque) {
  struct write_pipe *pipe = opaque;
  pthread_mutex_lock(&pipe->lock);
  for(int next = 0;; next ^= 1) {
    while(!pipe->full[next] && !pipe->stop) pthread_cond_wait(&pipe->changed, &pipe->lock);
    if(!pipe->full[next]) break;
    if(!pipe->error) {
      pthread_mutex_unlock(&pipe->lock);
      int rc = pipe->write(pipe->context, pipe->block[next], pipe->used[next]);
      pthread_mutex_lock(&pipe->lock);
      if(rc && !pipe->error) pipe->error = rc;
    }
    pipe->used[next] = 0;
    pipe->full[next] = 0;
    pthread_cond_broadcast(&pipe->changed);
  }
  pthread_mutex_unlock(&pipe->lock);
  return NULL;
}

/* NULL when memory or a thread is missing. The caller then writes directly. */
static struct write_pipe *write_pipe_open(write_pipe_fn write, void *context) {
  struct write_pipe *pipe = calloc(1, sizeof(*pipe));
  if(!pipe) return NULL;
  pipe->write = write;
  pipe->context = context;
  pthread_mutex_init(&pipe->lock, NULL);
  pthread_cond_init(&pipe->changed, NULL);
  for(int i = 0; i < 2; i++) pipe->block[i] = alloc_aligned_io_buffer(WRITE_PIPE_BLOCK, NULL);
  if(pipe->block[0] && pipe->block[1] &&
     pthread_create(&pipe->thread, NULL, write_pipe_thread, pipe) == 0) return pipe;
  free(pipe->block[0]);
  free(pipe->block[1]);
  pthread_cond_destroy(&pipe->changed);
  pthread_mutex_destroy(&pipe->lock);
  free(pipe);
  return NULL;
}

static void write_pipe_hand_over(struct write_pipe *pipe) {
  pthread_mutex_lock(&pipe->lock);
  pipe->full[pipe->fill] = 1;
  pipe->fill ^= 1;
  pthread_cond_broadcast(&pipe->changed);
  pthread_mutex_unlock(&pipe->lock);
}

/* Waits for a free part of a buffer. NULL after a write error. */
static unsigned char *write_pipe_space(struct write_pipe *pipe, size_t *room) {
  pthread_mutex_lock(&pipe->lock);
  while(pipe->full[pipe->fill] && !pipe->error) pthread_cond_wait(&pipe->changed, &pipe->lock);
  int error = pipe->error;
  pthread_mutex_unlock(&pipe->lock);
  if(error) return NULL;
  *room = WRITE_PIPE_BLOCK - pipe->used[pipe->fill];
  return pipe->block[pipe->fill] + pipe->used[pipe->fill];
}

static void write_pipe_added(struct write_pipe *pipe, size_t size) {
  pipe->used[pipe->fill] += size;
  if(pipe->used[pipe->fill] == WRITE_PIPE_BLOCK) write_pipe_hand_over(pipe);
}

#ifdef BFPILOT_ENABLE_NET_READ /* only network copies add data piece by piece */
static int write_pipe_add(struct write_pipe *pipe, const void *data, size_t size) {
  const unsigned char *from = data;
  while(size) {
    size_t room;
    unsigned char *to = write_pipe_space(pipe, &room);
    if(!to) return -1;
    if(room > size) room = size;
    memcpy(to, from, room);
    write_pipe_added(pipe, room);
    from += room;
    size -= room;
  }
  return 0;
}
#endif

/* Writes the rest, or drops it when give_up is set. Returns the first write
 * error. All writes have ended when this returns. */
static int write_pipe_close(struct write_pipe *pipe, int give_up) {
  size_t room;
  if(!give_up && write_pipe_space(pipe, &room) && room != WRITE_PIPE_BLOCK)
    write_pipe_hand_over(pipe);
  pthread_mutex_lock(&pipe->lock);
  int error = pipe->error;
  if(give_up && !error) pipe->error = -ECANCELED;
  pipe->stop = 1;
  pthread_cond_broadcast(&pipe->changed);
  pthread_mutex_unlock(&pipe->lock);
  pthread_join(pipe->thread, NULL);
  if(!give_up) error = pipe->error;
  free(pipe->block[0]);
  free(pipe->block[1]);
  pthread_cond_destroy(&pipe->changed);
  pthread_mutex_destroy(&pipe->lock);
  free(pipe);
  return error;
}
