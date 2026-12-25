# BFpilot helper fork

Source baseline is recorded in `BFPILOT_SOURCE.json`. Keep all original 7-Zip
and WFM notices and license texts. The helper is a separately linked program;
BFpilot's application license does not relicense it. Distributions must include
the corresponding helper source/build scripts and applicable notices.

The helper is built separately and embedded in BFpilot's single distributed ELF.
It starts on demand with a BFpilot-owned process, lock, Unix socket and framed
protocol identity (BF7Z/1 26.06-bf6). It never kills or replaces another daemon.
PS5 filesystem at-calls use BFpilot's checked syscall adapter. The build enables
C++ exceptions explicitly and uses the workspace SDK wrappers and response-file
linking. Source dependencies are tracked. TAR.ZST/TZST compound expansion is
included alongside the original compressed TAR variants.

The local service permits one extraction and at most eight retained tasks.
Completed tasks remain available for attach until the coordinator acknowledges
checked publication or cleanup. Idle shutdown is explicit; active tasks cannot
be stopped by that protocol. BFpilot persists the source/stage/task identity
before dispatch and verifies it on reconnect. No public network listener or
dependency on WFM's original daemon is introduced. Native R8 tests cover format
routing, failures, cancellation and coordinator restart during finalization.

Extraction fails when a handler reports damaged headers or an unexpected end.
Those handlers list only the members before the damage and return success. A TAR
without its two closing blocks is still accepted when nothing else is missing.

On 25 December 2026 BFpilot merged the official 7-Zip changes from 26.03 to
26.06 (upstream commits 9128b80, b88c6bc and d3296e3), which fix a heap write in
the CAB reader (CVE-2026-125742) and other problems. Only files already in this
tree were updated. The UnRAR code that WFM's helper added in 26.04 is not included.

On the same day the Unix compress reader (ZHandler.cpp) was added to the build.
Files ending in .Z were offered for extraction but no reader was linked.
TAR archives inside .Z, .taz, .tpz and .lzma files now unpack in one step.
A compressed TAR that was renamed after it was made opens under its new name.
A plain TAR or ZIP that is only named .tar.gz extracts as what it is.

The source-only reference and unchanged-engine controls remain available outside
the product tree for fair comparison. Do not label local modifications as an
unchanged upstream benchmark.

On 18 December 2026 BFpilot added optional 7z thread limits to the private
protocol and checks for the expanded size and member count of 7z streams,
including archives opened through the split handler. Main.cpp, WfmEngine.cpp,
WfmEngine.h and the extraction and output stream tests were updated.

On 18 December 2026 BFpilot removed the RAR handlers, crypto modules and
restricted RAR decoders from this helper. EngineObjects.mk and both build
files now link BFpilot's Rust reader. WfmEngine.cpp routes RAR volumes to
the same checked output streams, and Main.cpp sets a decoder stack size.
The original third-party notices describe the upstream version.

Later on 18 December, the bf5 service added first-volume discovery for
RAR and raw byte splits. WfmEngine.cpp checks directory identities during
descent and routes self-extracting RAR files to the reader as data.
