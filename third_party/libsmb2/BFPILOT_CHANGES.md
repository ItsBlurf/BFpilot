# BFpilot additions to libsmb2 6.1.0 and 6.3

Original source pin and license are in BFPILOT_SOURCE.json. The complete library
source remains available for rebuilding/relinking BFpilot. Existing `stat` and
non-replacing `rename` behavior is preserved.

- `smb2_lstat[_async]` requests FILE_OPEN_REPARSE_POINT for metadata.
- `smb2_rename_replace[_async]` explicitly requests replacement. Ordinary rename
  still refuses an existing destination; replacement is chosen only by callers
  that have staged and checked the new output.
- O_NOFOLLOW on file open requests FILE_OPEN_REPARSE_POINT, where the target
  platform exposes O_NOFOLLOW, and requests READ_ATTRIBUTES so callers can
  verify the opened type even with a write-only handle. Native Samba refused
  fstat with EACCES on an ordinary write-only handle lacking that attribute
  right. Read-data access is not added. Callers must inspect returned metadata.
- `ps5/config.h` and BFpilot's build script describe the verified PS5 SDK build.
- Optional per-directory entry and per-context aggregate directory-byte limits
  apply while decoding/prefetching, before iteration. All cached bytes are
  released on close or decoding failure. Zero keeps upstream defaults. BFpilot
  sets 100002 entries (including dot entries) and 64MiB per context, with eight
  application contexts at most. The byte counter covers retained entry/name
  payloads, not allocator overhead, transport buffers or total process RAM.

- `smb2_get_available_credits` reports the credits left, so a caller with several
  requests on the way never sends one the server has no room for.

- A synchronous call ends when the server is silent for longer than the timeout.
  A reply that stopped halfway was in no queue and never timed out.
- Reading again after a failed reply is an error. It ran past the vector array.
- The synchronous calls report a lost connection as -EIO. They returned -1, which
  reads as -EPERM, "Operation not permitted".
- A synchronous close or opendir that gives up leaves its wait record to the late
  reply. It freed the record while the request could still use it.
- A flush keeps its callback in its own record. It used the file handle, which
  the close after a lost connection frees first, and then called through it.
- A request that ends without a reply has no reply structure. `smb2_fstat` read
  one before it looked at the status.
- One reply may take ten minutes at most, however slowly it arrives.
- While one part of a compound reply is still being received, the later parts do
  not time out. Their last callback freed the record that the first still uses.

These flags express the client's request. A server can resolve native POSIX
symlinks without exposing a Windows reparse point. Native Samba 4.19.5 controls
with its default `follow symlinks = yes` demonstrated that distinction. Never
describe these additions as a universal no-follow or server-containment guarantee.
Remote walkers also require bounded depth and visited directory identities.

Host GCC build fix (11 Dec 2026): removed a duplicated `static` specifier on
`smb2_getinfo_async_flags`, introduced by the BFpilot change above. Clang only
warned; GCC rejects it. No behavior change.

On 18 December 2026 BFpilot removed three separate GPLv3+ tools that
were never used by the payload build. They are the RPM packaging script,
the socket fault injector and the standalone copy utility. The auxiliary
Automake files omit the corresponding targets and dependent tests.
The complete upstream tree is available at the revision in BFPILOT_SOURCE.json.

On 25 December 2026 BFpilot merged the upstream security release 6.3.0 and
five client-side memory fixes from the libsmb2-6-branch: 65e2856 (folder
entries that do not decode), ef1307e and 2b4e591 (security descriptors),
ede6f68 (zeroed reply structs) and fc4f1b2 (file system names). The stricter
signing, sealing and reply rules of 6.3.2 are not included yet.
