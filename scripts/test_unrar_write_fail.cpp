// Host test: a failed write must fail the RAR job and must not leak into the
// next one. Usage: test_unrar_write_fail ARCHIVE OUT_DIR EXPECTED_BYTES
#include "rar.hpp"
#include <signal.h>
#include <stdlib.h>
#include <sys/resource.h>

extern "C" { int g_archive_cancel = 0; void Ps5UnrarReleaseOutput();
void Ps5ArchiveInputSample(unsigned long long, unsigned long long) {}
void Ps5ArchiveOutputSample(unsigned long long, unsigned long long) {}
void Ps5ArchiveRarMtSample(unsigned, unsigned, unsigned, unsigned long long) {}
void Ps5UnrarProgress(int) {}
void Ps5ArchiveProgress64(unsigned long long, unsigned long long) {} }

static int Extract(const char *archive, const char *out) {
  ErrHandler.Clean();
  ErrHandler.SetSignalHandlers(false);
  std::unique_ptr<CommandData> cmd(new CommandData);
  cmd->Command = L"X";
  CharToWide(archive, cmd->ArcName);
  CharToWide(out, cmd->ExtrPath);
  AddEndSlash(cmd->ExtrPath);
  cmd->AddArcName(cmd->ArcName);
  cmd->FileArgs.AddString(MASKALL);
  cmd->AllYes = true;
  cmd->Overwrite = OVERWRITE_ALL;
  cmd->DisableCopyright = cmd->DisableDone = cmd->DisableNames = true;
  cmd->Threads = 2;
  try { CmdExtract extract(cmd.get()); extract.DoExtract(); }
  catch(RAR_EXIT code) { ErrHandler.SetErrorCode(code); }
  Ps5UnrarReleaseOutput();
  return ErrHandler.GetErrorCode();
}

int main(int argc, char **argv) {
  if(argc != 4) return 2;
  std::string out = argv[2], find = "find '" + out + "' -type f -size " + argv[3] + "c | grep -q .";
  signal(SIGXFSZ, SIG_IGN);
  int bad = 0;
  for(rlim_t limit : {(rlim_t)0, (rlim_t)4096, (rlim_t)(5 * 1024 * 1024)}) {
    struct rlimit small = {limit, RLIM_INFINITY}, none = {RLIM_INFINITY, RLIM_INFINITY};
    setrlimit(RLIMIT_FSIZE, &small);
    int failed = Extract(argv[1], argv[2]);
    setrlimit(RLIMIT_FSIZE, &none);
    int healthy = Extract(argv[1], argv[2]);
    int whole = system(find.c_str()) == 0;
    fprintf(stderr, "limit=%llu failed rc=%d, next rc=%d, next size right=%d\n",
            (unsigned long long)limit, failed, healthy, whole);
    if(!failed || healthy || !whole) bad = 1;
  }
  return bad;
}
