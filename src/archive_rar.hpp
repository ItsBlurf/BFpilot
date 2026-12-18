/* BFpilot's manual RAR backend. See third_party/unrar-ps5/src/license.txt
 * for Alexander Roshal's UnRAR library and its extraction-only terms. */
#pragma once

#include <algorithm>
#include <memory>
#include <stdexcept>
#include <string>
#include "rar.hpp"

extern "C" void Ps5UnrarReleaseOutput();

namespace bfpilot_rar {
/* The daemon processes one archive at a time. UnRAR keeps error state and
 * the output buffer outside CommandData, including on exception paths. */
struct Session {
  Session() {
    ErrHandler.Clean();
    ErrHandler.SetSignalHandlers(false);
    uiInit(SOUND_NOTIFY_OFF);
  }
  ~Session() {
    Ps5UnrarReleaseOutput();
    ErrHandler.MainExit = true;
  }
};

static RAR_EXIT RunUnrarExtract(const std::string &source, const std::string &stage,
                                const std::string &secret, unsigned workers) {
  Session session;
  try {
    std::unique_ptr<CommandData> storage(new CommandData());
    CommandData &job = *storage;
    job.Threads = workers ? std::min<unsigned>(workers, MaxPoolThreads) : 1;
    job.DisableNames = job.DisableDone = job.DisableCopyright = true;
    job.IgnoreGeneralAttr = job.AllYes = true;
    job.Overwrite = OVERWRITE_ALL; // The output directory is private staging.

    // Pass paths and passwords as values, never as command-line switches.
    if(!CharToWide(stage, job.ExtrPath) || job.ExtrPath.empty()) return RARX_CREATE;
    AddEndSlash(job.ExtrPath);
    if(!CharToWide(source, job.ArcName) || job.ArcName.empty()) return RARX_OPEN;
    if(!secret.empty()) {
      std::wstring key;
      if(!CharToWide(secret, key)) return RARX_BADPWD;
      job.Password.Set(key.c_str());
    }
    job.Command.assign(1, L'X');
    job.AddArcName(job.ArcName);
    job.ParseDone(); // No explicit file selection means all members.
    CmdExtract(&job).DoExtract();
  } catch(RAR_EXIT code) {
    ErrHandler.SetErrorCode(code);
  } catch(const std::bad_alloc &) {
    return RARX_MEMORY;
  } catch(const std::length_error &) {
    return RARX_MEMORY;
  } catch(...) {
    return RARX_FATAL;
  }
  return ErrHandler.GetErrorCode();
}
} // namespace bfpilot_rar
