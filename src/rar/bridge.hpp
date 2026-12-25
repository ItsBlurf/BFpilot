// BFpilot's rars integration. Included after the helper's stream definitions.
// The service owns all filesystem operations other than reading a verified fd.
#pragma once

extern "C" int bf_rar_extract(uintptr_t, const char *, const char *, unsigned, uint64_t);
#ifdef WFM_PLATFORM_PS5
// Rust uses the FreeBSD 12 spelling. PS5 exports the earlier void variant.
extern "C" void pthread_set_name_np(pthread_t, const char *) __attribute__((weak));
#pragma weak sched_yield
#pragma weak pthread_key_delete
extern "C" int bf_sched_yield() {
  if (sched_yield) return sched_yield();
  usleep(1);
  return 0;
}
extern "C" int bf_pthread_key_delete(pthread_key_t key) {
  // std calls this only for a discarded duplicate during initial key
  // creation. On older systems without it the helper owns the spare key
  // until idle shutdown. No thread data was ever attached to that key.
  return pthread_key_delete ? pthread_key_delete(key) : 0;
}
extern "C" int pthread_setname_np(pthread_t thread, const char *name) {
  if (pthread_set_name_np) pthread_set_name_np(thread, name);
  return 0;
}
#endif

struct RarJob {
  int inputDir, root;
  dev_t device;
  bool overwrite;
  const WfmEngineCallbacks *cb;
  WfmOutStream *member = NULL;
  uint64_t done = 0, total = 0, reported = 0;
  CObjectVector<AString> directories;
  CRecordVector<CFiTime> times;

  ~RarJob() { delete member; }
  int Finish() {
    if (IsCanceled(cb)) return WFM_ENGINE_CANCELED;
    if (!member) return WFM_ENGINE_OK;
    if (!member->Commit())
      return member->NoSpace() ? WFM_ENGINE_NO_SPACE : WFM_ENGINE_IO_ERROR;
    delete member;
    member = NULL;
    return WFM_ENGINE_OK;
  }
};

extern "C" int bf_rar_cancelled(uintptr_t context) {
  return IsCanceled(reinterpret_cast<RarJob *>(context)->cb);
}

extern "C" int bf_rar_input(uintptr_t context, const char *leaf) {
  const RarJob &job = *reinterpret_cast<RarJob *>(context);
  if (!*leaf || !strcmp(leaf,".") || !strcmp(leaf,"..") || strchr(leaf,'/') ||
      strchr(leaf,'\\') || strlen(leaf)>255) return -WFM_ENGINE_UNSAFE_PATH;
  struct stat before, after;
  char matched[256] = {};
  if (fstatat(job.inputDir, leaf, &before, AT_SYMLINK_NOFOLLOW)) {
    if (errno != ENOENT) return -WFM_ENGINE_IO_ERROR;
    // A set copied from Windows may mix .RAR with .rar. Avoid scanning
    // on the normal path, and never guess when two names match.
    int scan=openat(job.inputDir,".",O_RDONLY|O_DIRECTORY|O_NOFOLLOW);
    if (scan<0) return -WFM_ENGINE_IO_ERROR;
    DIR *dir=fdopendir(scan);
    if (!dir) { close(scan); return -WFM_ENGINE_IO_ERROR; }
    int error=0;
    for (unsigned n=0;;++n) {
      errno=0;
      const dirent *entry=readdir(dir);
      if (!entry) { if (errno) error=WFM_ENGINE_IO_ERROR; break; }
      if (n>=8192 || IsCanceled(job.cb)) {
        error=n>=8192 ? WFM_ENGINE_MISSING_VOLUME : WFM_ENGINE_CANCELED;
        break;
      }
      if (strcasecmp(entry->d_name,leaf)) continue;
      if (*matched || strlen(entry->d_name)>=sizeof(matched)) {
        error=WFM_ENGINE_UNSAFE_PATH; break;
      }
      strcpy(matched,entry->d_name);
    }
    if (closedir(dir) || error) return -(error ? error : WFM_ENGINE_IO_ERROR);
    if (!*matched) return -WFM_ENGINE_MISSING_VOLUME;
    leaf=matched;
    if (fstatat(job.inputDir,leaf,&before,AT_SYMLINK_NOFOLLOW)) return -WFM_ENGINE_IO_ERROR;
  }
  if (!S_ISREG(before.st_mode) || before.st_dev != job.device)
    return -WFM_ENGINE_UNSAFE_PATH;
  int fd=openat(job.inputDir, leaf, O_RDONLY | O_NONBLOCK | O_NOFOLLOW);
  if (fd<0) return -WFM_ENGINE_IO_ERROR;
  if (fstat(fd,&after) || !S_ISREG(after.st_mode) || before.st_dev!=after.st_dev ||
      before.st_ino!=after.st_ino || before.st_size!=after.st_size) {
    close(fd);
    return -WFM_ENGINE_IO_ERROR;
  }
  return fd;
}

extern "C" void bf_rar_total(uintptr_t context, uint64_t total) {
  reinterpret_cast<RarJob *>(context)->total=total;
}

extern "C" int bf_rar_begin(uintptr_t context, const char *name, int directory,
                            int64_t seconds, uint32_t nanos, int large) {
  RarJob &job=*reinterpret_cast<RarJob *>(context);
  try {
    int rc=job.Finish();
    if (rc) return rc;
    UString unicode;
    AString path;
    if (strlen(name)>=4096 || !Utf8ToUnicode(name,unicode) ||
        !NormalizeMemberPath(unicode,path)) return WFM_ENGINE_UNSAFE_PATH;
    unsigned depth=0;
    for (unsigned i=0; i<path.Len(); ++i)
      if (path[i]=='/' && ++depth>=128) return WFM_ENGINE_UNSAFE_PATH;
    if (job.cb && job.cb->setCurrentFile)
      job.cb->setCurrentFile(job.cb->context,path.Ptr());
    bool unsafe=false, conflict=false;
    if (directory) {
      WfmScopedFd folder(OpenDirectoryTreeAt(job.root,path.Ptr(),true,true,&unsafe));
      if (folder.Get()<0) return unsafe ? WFM_ENGINE_UNSAFE_PATH : WFM_ENGINE_IO_ERROR;
      if (nanos<1000000000) {
        CFiTime time;
        time.tv_sec=seconds;
        time.tv_nsec=nanos;
        job.directories.Add(path);
        job.times.Add(time);
      }
    } else {
      job.member=CreateOutputStreamAt(job.root,path,job.overwrite,large!=0,
                                      job.cb,&conflict,&unsafe);
      if (!job.member) return unsafe ? WFM_ENGINE_UNSAFE_PATH :
          conflict ? WFM_ENGINE_OVERWRITE_REQUIRED :
          errno==ENOSPC ? WFM_ENGINE_NO_SPACE : WFM_ENGINE_IO_ERROR;
      if (nanos<1000000000) job.member->SetRarTime(seconds,nanos);
    }
    return WFM_ENGINE_OK;
  } catch (...) { return WFM_ENGINE_IO_ERROR; }
}

extern "C" int bf_rar_write(uintptr_t context, const void *data, size_t size) {
  RarJob &job=*reinterpret_cast<RarJob *>(context);
  if (!job.member) return WFM_ENGINE_DATA_ERROR;
  const Byte *p=static_cast<const Byte *>(data);
  while (size) {
    UInt32 written=0;
    const UInt32 chunk=size>(1u<<22) ? 1u<<22 : (UInt32)size;
    if (IsCanceled(job.cb)) return WFM_ENGINE_CANCELED;
    ISequentialOutStream *stream=job.member;
    if (stream->Write(p,chunk,&written)!=S_OK || !written || written>chunk)
      return IsCanceled(job.cb) ? WFM_ENGINE_CANCELED :
          job.member->NoSpace() ? WFM_ENGINE_NO_SPACE : WFM_ENGINE_IO_ERROR;
    p+=written;
    size-=written;
    job.done+=written;
    if (job.cb && job.cb->setProgress && job.done-job.reported >= (1u<<20)) {
      job.reported=job.done;
      job.cb->setProgress(job.cb->context,job.done,job.total);
    }
  }
  return WFM_ENGINE_OK;
}

// A file named .001 can be a byte-split stream (only .001 has a
// signature), or an actual RAR set (each volume has a signature).
static bool HasRarSignature(const char *path) {
  WfmScopedFd fd(open(path,O_RDONLY|O_NOFOLLOW|O_NONBLOCK));
  unsigned char head[8];
  struct stat st;
  return fd.Get()>=0 && !fstat(fd.Get(),&st) && S_ISREG(st.st_mode) &&
      read(fd.Get(),head,sizeof head)==sizeof head &&
      ((!memcmp(head,"Rar!\x1a\x07",6) && head[6]<=1) || !memcmp(head,"RE~^",4));
}

// A .rar or .cbr that is really a 7z or ZIP file goes to 7-Zip.
static bool HasOtherArchiveSignature(const char *path) {
  WfmScopedFd fd(open(path,O_RDONLY|O_NOFOLLOW|O_NONBLOCK));
  unsigned char head[6];
  return fd.Get()>=0 && read(fd.Get(),head,sizeof head)==sizeof head &&
      (!memcmp(head,"7z\xbc\xaf\x27\x1c",6) || !memcmp(head,"PK\x03\x04",4) ||
       !memcmp(head,"PK\x05\x06",4));
}

// A self-extracting .exe can hold RAR or 7z data after its program part.
// Look for the RAR mark within the same 8 MiB that rars searches.
static bool HasRarSfxData(const char *path) {
  WfmScopedFd fd(open(path,O_RDONLY|O_NOFOLLOW|O_NONBLOCK));
  if (fd.Get()<0) return false;
  static const unsigned char mark[6]={'R','a','r','!',0x1a,0x07};
  unsigned char buffer[65536+sizeof mark];
  size_t kept=0, seen=0;
  while (seen<(8u<<20)) {
    const ssize_t got=read(fd.Get(),buffer+kept,sizeof buffer-kept);
    if (got<=0) return false;
    const size_t size=kept+(size_t)got;
    for (size_t i=0;i+sizeof mark<=size;++i)
      if (buffer[i]=='R' && !memcmp(buffer+i,mark,sizeof mark)) return true;
    kept=size<sizeof mark-1 ? size : sizeof mark-1;
    memmove(buffer,buffer+size-kept,kept);
    seen+=(size_t)got;
  }
  return false;
}

static bool IsRarSource(const char *path) {
  const char *dot=strrchr(path,'.');
  if (EndsWithNoCase(path,".exe") || EndsWithNoCase(path,".sfx"))
    return HasRarSfxData(path);
  if (EndsWithNoCase(path,".rar") || EndsWithNoCase(path,".cbr") ||
      (dot && strlen(dot)==4 && (dot[1]=='r' || dot[1]=='R') &&
      strspn(dot+2,"0123456789")==2)) return !HasOtherArchiveSignature(path);
  if (!HasRarSignature(path)) return false;
  if (!EndsWithNoCase(path,".001")) return true;
  AString second(path);
  second.ReplaceOneCharAtPos(second.Len()-1,'2');
  return HasRarSignature(second.Ptr());
}

// Raw split files have no volume headers. Only join a contiguous set in
// the same directory, and require the chosen part to belong to it.
static int SplitStart(AString &path,const WfmEngineCallbacks *callbacks) {
  const char *dot=strrchr(path.Ptr(),'.');
  if (!dot || strlen(dot)!=4 || strspn(dot+1,"0123456789")!=3) return WFM_ENGINE_OK;
  const int part=atoi(dot+1);
  if (part<=1) return WFM_ENGINE_OK;
  struct stat chosen;
  if (lstat(path.Ptr(),&chosen)!=0 || !S_ISREG(chosen.st_mode)) return WFM_ENGINE_UNSAFE_PATH;
  const unsigned offset=path.Len()-3;
  for (int i=part-1;i>=1;--i) {
    if (IsCanceled(callbacks)) return WFM_ENGINE_CANCELED;
    path.ReplaceOneCharAtPos(offset,'0'+i/100);
    path.ReplaceOneCharAtPos(offset+1,'0'+i/10%10);
    path.ReplaceOneCharAtPos(offset+2,'0'+i%10);
    struct stat st;
    if (lstat(path.Ptr(),&st)!=0)
      return errno==ENOENT ? WFM_ENGINE_MISSING_VOLUME : WFM_ENGINE_IO_ERROR;
    if (!S_ISREG(st.st_mode) || chosen.st_dev!=st.st_dev) return WFM_ENGINE_UNSAFE_PATH;
  }
  return WFM_ENGINE_OK;
}

static int ExtractRar(const char *source,const char *destination,const char *password,
    bool overwrite,const WfmEngineCallbacks *cb,char *message,unsigned capacity) {
  const char *slash=strrchr(source,'/');
  const char *leaf=slash ? slash+1 : source;
  AString parent;
  if (slash) parent.SetFrom(source, (unsigned)(leaf-source));
  WfmScopedFd base(open(source[0]=='/' ? "/" : ".", O_RDONLY|O_DIRECTORY|O_NOFOLLOW));
  bool unsafe=false;
  WfmScopedFd dir(OpenDirectoryTreeAt(base.Get(),parent.Ptr(),false,false,&unsafe));
  if (dir.Get()<0) return unsafe ? WFM_ENGINE_UNSAFE_PATH : WFM_ENGINE_IO_ERROR;
  WfmScopedFd root(OpenRootDirectory(destination,&unsafe));
  if (root.Get()<0) return unsafe ? WFM_ENGINE_UNSAFE_PATH : WFM_ENGINE_IO_ERROR;
  struct stat st;
  if (fstat(dir.Get(),&st)) return WFM_ENGINE_IO_ERROR;
  RarJob job;
  job.inputDir=dir.Get(); job.root=root.Get(); job.device=st.st_dev;
  job.cb=cb; job.overwrite=overwrite;
  struct statvfs space;
  uint64_t freeBytes=UINT64_MAX;
  if (!fstatvfs(root.Get(),&space) && space.f_frsize &&
      space.f_bavail<=UINT64_MAX/space.f_frsize)
    freeBytes=(uint64_t)space.f_bavail*space.f_frsize;
  int rc=bf_rar_extract(reinterpret_cast<uintptr_t>(&job),leaf,password,
                        cb && cb->decodeThreads ? cb->decodeThreads : 4,freeBytes);
  if (!rc) rc=job.Finish();
  if (!rc) {
    for (unsigned i=job.directories.Size();i>0;--i)
      SetMemberDirectoryTimeAt(job.root,job.directories[i-1],job.times[i-1]);
    if (cb && cb->setProgress) cb->setProgress(cb->context,job.done,job.done);
  }
  static const char *const errors[]={
    "", "Archive extraction cancelled", "Archive password is required",
    "Archive password is incorrect or data is damaged", "Archive format is not available",
    "Missing RAR volume", "Archive contains an unsafe path",
    "Files or directories with the same name already exist",
    "Not enough free space for extraction", "Cannot read or write archive files",
    "Archive data is damaged or exceeds decoder limits"
  };
  SetMessage(message,capacity,errors[(unsigned)rc<=WFM_ENGINE_DATA_ERROR ? rc : WFM_ENGINE_DATA_ERROR]);
  return rc;
}
