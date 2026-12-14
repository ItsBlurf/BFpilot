# BFpilot 0.5.0

## Added

- SMB2/3 connections, share browsing, file operations, transfers and text editing.
- SMB-hosted PKG details, icons and installation sources; payload loading from SMB.
- Built-in archive service with AES ZIP and additional formats.
- Multiple-archive extraction with destination and merge/replace options.
- Individual selected-item downloads alongside combined TAR downloads.
- Results beside Logs and Exit for file, archive and PKG status.
- FTP and WebDAV connections: browsing, uploads, downloads, copies and moves
  in both directions, text editing, folder deletion and PKG installation.
- NTFS image volumes: open an NTFS image file, browse, copy out, upload,
  create folders and text files, rename, move and delete inside it.
- NTFS USB drives, read-only: Storage, "Look for NTFS drives", then browse and
  copy to the console. Drives locked with BitLocker cannot be opened.
- Saved SMB folder shortcuts, manageable while offline.
- Filter the current folder by name.
- Sections in the top bar (Files, Packages, Payloads, Storage, Settings);
  L2/R2 switches between them. Files stays the default.
- Payloads: library with favorites, GitHub release downloads, the PLK payload
  catalog and custom catalogs, update checks, "Add to Payloads" from Files,
  autoload once per console start (with time to cancel) and a running list
  with stop. Downloads use HTTPS and are checked against published SHA-256.
- Packages: PKGs on USB drives, the M.2 drive, `/data/pkg` and chosen folders,
  marked as not installed, update, same or older than installed. Scan network
  also looks at saved SMB, FTP and WebDAV connections.
- Storage: free space per drive, biggest files and folders from the search
  index, installed games/updates/add-ons with uninstall.
- Settings: fan target (50 °C up to the console default) with an optional
  guard that reapplies it, restore default, and temperatures.
- Settings, Features: turn off Packages, Payloads, Storage or Temperature and
  fan. This works at once, without a restart. Everything is on at first.
  Turning the fan feature off puts the console's own fan target back. Running
  downloads and autoload are never cut off.
- Packages, Payloads, Storage and Temperature and fan name the creator whose work
  inspired them, with a link to support them (plain text on the PS5).
- Settings, Copy and move: Files shows **Copy & paste** (copy, open another
  folder, paste), **Send to folder** (choose the folder first), or both as
  before.
- Optional GitHub-only DNS (Settings, off by default) for consoles whose DNS
  is 127.0.0.1: only GitHub download addresses are looked up through 1.1.1.1
  or 8.8.8.8, and only when the console's DNS cannot answer.

## Fixed

- Large-folder copies waiting for a full file count before starting.
- Overwrite, merge, cancellation and recovery handling.
- Extracted-file permissions; new extracted files and directories use `0777`.
- RAR cancellation during output, contributed by oz5hk.
- PKG request handling and queue-status updates.
- Long paths, folder sizing, double-clicks and selection in large directories.
- Finished archive progress reappearing after reload and delayed replies after sleep.
- False "no space left" errors on large copies (#21); copies now check the
  internal SSD's free space before they start.
- PKG queue requests timing out while another item was being added (#20).
- Uploads whose reply was lost are recovered instead of reported as failed.
- Temporary copy folders left behind after BFpilot was stopped mid-copy.
- Folder modes no longer widened when creating paths.
- The job panel and notices no longer hide under the controller legend.
- Back at the top folder now leaves BFpilot.

## Changed

- Updated to PS5 payload SDK 0.50 and LLVM 23.1.4; the SDK knows firmware 1.00
  to 14.22. Tested on 11.60 only.
- The 7-Zip helper (about 11 MB) closes 30 seconds after the last extraction
  instead of staying until BFpilot exits.
- Less memory: packed helper programs and the certificate list move to
  `/data/BFpilot/helpers.bin` (written at each start, checked at each use),
  and browser connections that are idle for 15 seconds are closed.
- Functions that some firmwares lack (fast file reservation, temperatures) are
  optional: BFpilot starts and works without them.
- The page also works in the browser of old firmwares (checked with a WebKit
  build from 2020 on a PC).
- Installer identity now uses the SDK firmware reading before the kernel-version fallback.
- Fixed Windows helper linking and rebuilds after SDK/compiler changes.
- English-only interface; Triangle/F1 search shortcut removed.
- Faster network copies: FTP and WebDAV files stream in one request each.
- R1 opens the highlighted item regardless of selection. Square selects;
  X keeps normal browser behavior with cursor.

## Known limitations

- Direct SMB extraction is unsupported; copy the archive locally first.
- A folder merge does not undo replacements that finished before a later error.
- PKG queue acceptance is separate from installation completion.
- BFpilot does not write to NTFS USB drives. Reading them is tested on a PC with
  disk images, not yet with a real drive on a console.

## Update

Load `bfpilot.elf` and reload the browser page. No separate helper is required.
Settings remain under `/data/BFpilot`. Checksums: [SHA256SUMS](../SHA256SUMS).

Credits and licenses: [NOTICE.md](../NOTICE.md).

## Support

- [PayPal](https://paypal.me/nblurf)
- Bitcoin (BTC): `1CW8JWSnWc5w7yKhYk7ixAFG487nU5Jrzc`
- USDT (Tron / TRC20): `TRcrCeonXzgyxjR4LGzo4JdfEHYGGqD3gX`
