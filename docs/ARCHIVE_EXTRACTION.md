# Archive extraction

BFpilot includes its archive service, starts it when needed and closes it 30 seconds
after the last extraction. No separate payload is required. State and logs are under `/data/BFpilot/archive-integrated/`:
`job.ini`, `status.json`, `archive-worker.log` and `daemon.lock`.

## Supported formats

- **RAR:** Legacy through RAR 7, including solid archives, encrypted names,
  multipart archives and RAR-based comic books (`.cbr`). RAR self-extractors
  (`.exe` or `.sfx`) are read as data. BFpilot never runs their installer.
- **7z:** LZMA/LZMA2, passwords and `.7z.001` splits.
- **ZIP/ZIPX:** stored/deflate/ZIP64, ZipCrypto, AES and supported extra methods.
- TAR, gzip, bzip2, xz, zstd, Unix Compress, LZMA, PPMd, ARJ, CPIO, LZH/LHA,
  CAB and XAR/XIP, including supported compressed TAR forms and numbered splits.

A compressed TAR (`.tar.gz`, `.tgz`, `.tar.xz`, `.tar.zst`, `.tar.Z` and similar) unpacks
in one step, also after it was renamed. BFpilot checks the content as well as the name. A ZIP or 7z file saved as
`.rar` or `.cbr` opens with the right reader, and so does a 7-Zip self-extractor.

`GET /api/fs/archive/support` reports the available formats.

## Multipart archives

Keep all parts together and select any one of them. BFpilot checks the volume
headers and looks for the start in the same folder. This works with numbered
sets such as `game.part02.rar`, `game.003.rar`, `game_1.rar` and older
`game.rar` plus `game.r00` sets. It also recognizes numbered splits such as
`game.rar.002`. For conventional part names the Files page groups a selection
of several volumes into one job. An ordinary standalone `backup2.rar` still
opens directly. If names are inconsistent, restore the original names first.
Recovery files (`.rev`) cannot replace a missing part in BFpilot.

Legacy custom RAR3 filters use rars' instruction-limited interpreter, which
has no filesystem access. Invalid or excessively expensive filters can fail.

## Using extraction

Select up to 2,048 local archives, choose **Extract**, then choose separate
folders, the current folder or a custom destination. Enable replacement when
needed, enter a common password if applicable and start extraction.

Archives run in order. Results show completed, failed and unattempted items and
remain available after a browser refresh. A failed archive does not stop later
items. Cancel stops the current archive and leaves later items unattempted.

Destinations must be under `/data`, `/mnt/usb0-7` or `/mnt/ext0-7`. For an archive
on SMB, copy it locally first. Direct SMB extraction is not supported.

BFpilot decodes and verifies the output in private staging. Current and custom
folders preserve existing files by default. A collision detected in preflight
stops that archive before publishing any of its contents. A collision during
publication also stops the archive and preserves the colliding entry.

New files and folders use mode `0777`. Without replacement, each new file is
reserved exclusively and written from the validated stage. Publication needs
enough extra space for the largest remaining file. If interrupted during a
write, check the retained output and staging before continuing. Explicit
replacement publishes complete files by rename and preserves unrelated files and
existing directory modes. Cancel keeps files already published.

Cleanup can remove incomplete extraction output. A failed merge keeps its
temporary files and recovery record for inspection, even when cleanup is enabled.
See [temporary files and recovery](PRIVATE_STAGING.md).

## Decoder settings

Automatic mode uses the full archive service, with read-ahead and two 4 MiB output
buffers. The decoder chooses its thread count and reports
`threadMode: decoder-default`. With `threads=1..8`, the same service passes
the requested limit to rars for RAR or to 7-Zip for 7z. The actual number of
threads depends on the compression method. RAR5 and RAR7 can decode blocks
in parallel in single-volume archives with dictionaries up to 256 MiB.
The decoder uses up to one block worker per 64 MiB of output, within the
requested limit. For smaller archives it decodes directly on the calling thread.
For multipart, legacy and larger dictionaries, BFpilot keeps the 768 MiB
decoder workspace limit, which can force serial decoding. The maximum
declared dictionary is 4 GiB. A file can still exceed the workspace limit.
The reader checks up to 250,000 output entries, 128 MiB of headers per
volume and 65,536 volumes, and rejects unsafe paths.
Integrated ZIP decoding uses one thread.

The 7z service checks file counts and expansion before extracting, including
split archives. ZIP directory checks run before automatic extraction.
The integrated ZIP decoder uses 4 MiB input and 16 MiB output buffers
and flushes output every 256 MiB during large members.

## Batch API

POST `/api/fs/archive/batch` with ordered, repeated `src` and `dst` form fields.
Optional common fields are `password`, `threads`, `nice` and `cleanupPartial`.
Use `merge=2` to merge into existing folders while keeping existing files.
Use `merge=1` to replace matching files. The default requires absent, distinct
destinations.

The limit is 2,048 local regular archive files. Each source and destination can
be up to 1,023 bytes. The form-size limit allows their encoded paths, approximately
48 MiB plus overhead.

GET `/api/fs/archive/batch/status` returns the queue and each item's result.
Use `?summary=1` to return counts and only the current item. Cancel through
`/api/fs/job/cancel`. A queue can finish with failed items, so check both
`succeeded` and `failed` when its state is `done`. A failed no-replace item
reports `errorCode: "destination_exists"` on collision. The current archive
status includes `conflictPath` and `incompleteOutput` for diagnosis.

Queue state is saved under `batch/`. Passwords and path spaces are preserved;
passwords are omitted from status responses. `/api/fs/archive/status` includes
the worker's `requestId`.

Merge recovery records live under `merge/` on internal storage, including when
the output is on USB. They identify the source, temporary files and destination
so a restart can continue a partial merge without extracting again. Uncertain
recovery stops for inspection instead of repeating the job.

## Source and licenses

- RAR: [rars 0.13.4](https://crates.io/crates/rars/0.13.4) and `src/rar/`
- 7z/LZMA: `third_party/unrar-ps5/lzma2601/`
- miniz: `third_party/miniz/`
- Full archive service: `third_party/wfm-7zip-helper/`

See [NOTICE.md](../NOTICE.md) for authors, source versions and licenses.
