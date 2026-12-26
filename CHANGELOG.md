# Changelog

## v0.5.2

[Release notes](docs/RELEASE_NOTES_v0.5.2.md)

- Build with PS5 payload SDK commit `dfcd88c`, which adds firmware 14.23,
  14.40 and 14.42 (#34 by eymenhuda, SDK offsets by Echo Stretch).
- Install packages straight from SMB, FTP, WebDAV and NTFS. The local source
  service refused the address that the PS5 installer asks for. Log its first
  requests and refusals in `pkg-source.log`.
- Fix crashes when an SMB server disappears during a flush, a file check or
  the list of shares. Limit how long one reply may take.
- Refuse to copy or move network folders whose list is incomplete. Unusable
  or very long names no longer hide a folder on SMB, FTP, WebDAV or NTFS.
- Keep saved connections, drives and NTFS writing after a recursive 777.
  Refuse a damaged NTFS MFT bitmap.
- Say plainly where archives can be extracted, and why an NTFS drive stays
  read-only after a package was installed from it.
- Update the archive engine to 7-Zip 26.06 (CVE-2026-125742) and libsmb2 to 6.3
  with five later memory fixes.
- Refuse to write to a USB or extended drive that is not connected, and to
  delete a whole drive or its mount folder.
- Keep the original when the destination drive reports an error, is gone or
  is full at the end of a move, also from SMB. Flush every moved folder first.
- Recover after a restart during an extraction, and set aside damaged
  archive queue records.
- Ignore a damaged upload record instead of refusing every upload. Remove
  unfinished copies from before a restart.
- Read errors correctly in saved connections, the cache, archive merging,
  the package source, exFAT USB copies and fullscreen. The SDK's own `openat`, `dup` and `unlinkat` return the
  error number, so a missing connection could close a file of another job.
  The release check now refuses them (SDK issue 97 by fernandesyuri33).
- Refuse to move an item onto itself through `/data` and `/user/data`.
- Keep running when the PC that sent the payload stops reading its output.
- Extract renamed `.tar.gz` files, `.Z`, `.taz`, `.tpz` and `.tar.lzma` in one step.
- Send long download names in other scripts complete. Explain names that
  differ only in case, folders with too many items and a busy PS5 installer.
- Keep long silent extractions running and report damaged archives that
  were counted as extracted. Rotate two more logs and remove leftovers of
  unfinished payload downloads (#29 by strongt1me).
- Detect ZIP and 7z files behind RAR names and 7-Zip self-extractors by
  content. Name a missing RAR volume and a full drive (#32 by strongt1me).
- Set aside a damaged package queue instead of refusing every installation.
  Avoid needless kernel writes in the package worker (#28 by strongt1me).
- Keep package queues and network package sources working after a recursive
  permission change exposes them. Preserve the old records separately.
- Fix Up, Refresh, selections during search, the delete prompt, dropped
  files and focus in Packages. Sort large folders faster (#30 by strongt1me).
- Refuse commands hidden in the body of another request and browser requests
  that use a public DNS name. Follow a new log client only when it changes (#31 by strongt1me).
- Fix small uploads to WebDAV servers with a login. Name a wrong SMB
  password (#33 by strongt1me).

## v0.5.1

[Release notes](docs/RELEASE_NOTES_v0.5.1.md)

- Stop a copy or move before it starts if two selected items would share
  a destination name. Keep both originals and ask for separate transfers.
- Recheck the local destination after an overwrite prompt, including files
  inside folders. Keep originals if a selection changes during a move.
- Omit the local SDK installation path from the release payload.
- Restore private permissions on BFpilot’s empty startup lock if a folder
  permission change made it public. Keep the active instance protected.
- Keep an exposed archive queue aside without running its old jobs.
  Start with a fresh queue once the archive worker is safely idle.
- Keep uploads working after a recursive permission change exposes the
  upload history. Preserve the old records separately.
- Fix typing permission values such as `777` and displaying modes such as
  `0000`. Keep Apply and Cancel reachable in short windows. Check each
  file and folder after a recursive change and report verified and skipped
  counts. Restore access to locked items when the filesystem allows it.
  Show current permissions in Search and keep special bits when toggling
  individual checkboxes.
- Check local selections again before copying, moving, deleting or changing
  permissions. Process a selected folder and its contents only once.
  Reject slashes in new names and warn before a folder merge replaces files.
- Recheck nested destinations during local merges and verify moved files
  before removing their originals. Preserve file permissions and modification
  times where supported. Handle hard links during source cleanup.
- Match transfer results and cancellations to the active copy, move or delete.
  Keep skipped moves on the clipboard without clearing a newer selection.
  Check queued uploads against the file approved for replacement.
- Keep focus inside the editor. Preserve mixed line endings on unchanged
  saves, fit long names on smaller screens and explain image load errors.
- Prevent duplicate launches and stale GitHub or catalog actions. Protect the
  built-in catalog and let users cancel a name conflict. Wait for autoload
  saves before running the list and report incomplete replies.
- Ignore old package scans and process filters, allow retry after a lost
  scan reply and treat equivalent scan paths as one folder. Make Add folder
  reachable with arrow keys. Keep storage lists, tabs and saved settings
  in sync when switching views.
- Keep recovery available after **Start over**. Check for changes to the
  destination before replacing a local file at the end of an upload.
- Keep typed paths on resize, ignore late search results after Clear and
  prevent lost edits during saves. Wait for copy preferences to save
  before clearing the clipboard.
- Stop refreshing closed logs and show errors when clearing the live log.

## v0.5.0

[Release notes](docs/RELEASE_NOTES_v0.5.0.md)

### Changes since 0.4.4

**Optional tools**

- Enable Packages, Payloads, Storage and Temperature and fan independently.
  All four start off on a fresh installation.
- Compare local PKGs with installed versions and queue installations.
  Check PS5 notifications before retrying an unconfirmed submission.
- Manage payload favorites, check GitHub releases and set up autoload.
  GitHub-only DNS can resolve supported download hosts without changing system DNS.
- Inspect disk usage, find large folders and monitor temperatures and fan speed.

**Files and controller**

- Choose English, German, French, Italian or Arabic. Arabic mirrors the layout
  and the L2/R2 section controls. Adjust text size separately on each device.
- Choose Clipboard, Destination or Both. Clipboard is the default.
- Give filenames more room on narrow screens and fold shortcuts unless a
  preference is saved. Keep fullscreen accessible with Extra large text.
- Fix a fullscreen failure after restarting the PS5 when the system menu
  loads in separate regions. If the menu cannot be identified, keep the
  current window open.
- Show folder measurements in the Size column and sort measured folders.
  Refresh the directory to clear measurements.

**Transfers, archives and drives**

- Connect to SMB, FTP and WebDAV servers. Give sleeping SMB servers up to
  30 seconds to respond. Support Basic and Digest authentication for WebDAV.
- Turn on [transfer recovery](docs/TRANSFER_RECOVERY.md) for individual
  local files of 64 MiB or more. Verify the saved portion before resuming
  an upload, copy or cross-drive move. Cancel preserves progress. Start over
  discards it. Compatible browsers can resume individual downloads.
- Select any standard part of a multipart RAR set to find the first volume.
  Keep all parts together. Use the same 7z reader for automatic and manual extraction.
- Detect supported NTFS drives in Files even when Storage is off. Browse up
  to four physical volumes read-only. Enable writing for one drive at a time.
  Close NTFS before disconnecting a drive.
- Check file identity and position before resuming a slow exFAT write
  through a reopened file. Hide Windows system folders from More at USB roots.

**Distribution**

- Include the matching source ZIP and third-party notices with the release,
  including the js-sha256 license. See [credits and licenses](NOTICE.md).

## v0.5.0-beta.2 (pre-release)

[Beta 2 release notes](docs/RELEASE_NOTES_v0.5.0-beta.2.md)

### Changes since Beta 1

- Find the first RAR volume when a later part is selected. Group standard
  volume sets in Files. Read RAR comics and self-extractors without running
  them. Exclude the historical ELF from source archives.
- Use rars for automatic and manual RAR extraction, including encrypted and
  split volumes. Scale RAR5 and RAR7 block workers with output size. Keep all
  decoders inside the single download.
- Use the same 7-Zip service for automatic and manual 7z extraction,
  including password-protected and split archives. Clarify third-party credits
  and distribution terms in [NOTICE.md](NOTICE.md).
- Show NTFS USB drives in Files and Storage automatically. Recognize a PS5
  partition even when the whole-disk scan returns no volumes. Offer explicit
  write access for a single session on supported drives. Verify the volume,
  permissions and journal first.
- Avoid a second directory walk on USB copies. Check mounted drive capacity
  consistently and skip symbolic links (#16).
- Retain live package progress when saving status fails. Reject duplicate
  submissions that overlap queue completion (#20).
- Validate fallback DNS replies against the requested hostname. Ignore invalid
  opt-in files and keep GitHub-only DNS off by default (#22).
- Merged strongt1me’s sidebar, Exit and translation improvements (#25, #26 and #27).
- Improved translated messages, date formatting, Arabic text direction and narrow layouts.
- Kept Exit on phones and computers separate from returning to the PS5 home screen.
- Added a cancel button for package scans and stopped automatic retries after cancellation.
- Added destination checks before deleting sources during network moves, checked for
  changes during text saves and protected search files against symbolic links.
- Tightened download checks, serialized cache writes and made automatic fan control
  recheck the current target before writing.

## v0.5.0-beta.1 (pre-release)

See the [release notes](docs/RELEASE_NOTES_v0.5.0-beta.1.md) for the full list and
known limitations.

- New installations open Files and Settings. Packages, Payloads, Storage and
  Temperature and fan are off until enabled. Saved choices are kept.
- Clipboard is the default copy mode. Choose Destination or Both in Settings.
- A new GitHub list contains only ItsBlurf/PoorDS4. Custom lists are kept.
- Added German, French, Italian and right-to-left Arabic. English stays the default.
- Kept SMB controls visible on short screens and added warnings for incomplete
  Storage results. Stopped scans on serious drive errors.
- Protected files changed during moves between drives and folder merges.
- Preserved local payload names on update, reported failed refreshes, and
  prevented duplicate autoload entries. Sending to the loader is reported separately
  from successful startup.
- Added L2/R2 switching between visible sections.
- Added FTP and WebDAV connections, NTFS disk images and read-only NTFS USB drives.
- Added a payload library, GitHub and catalog downloads over HTTPS, and autoload.
- Added payload and GitHub project icons, with the owner's profile picture as the
  fallback.
- Kept the Files toolbar on one line, and made the left panel (now called
  Shortcuts / Network, before Places) fold away.
- GitHub releases show the name above the files; older releases and PS4-only
  files open on request.
- Added temperatures, a fan target, text sizes, fullscreen and notifications.
- Copies, moves and deletes several items as one job on the console.
- Removed the extra space reserve (#21). Stop the package queue on an unconfirmed submission (#20).
- Fixed lost upload replies, leftover temporary folders and unreported RAR write
  errors; released kernel access before every exit.
- Fixed a crash when two HTTPS requests ran at once (Mbed TLS thread locks).
- The D-pad and Square keep working in the file list after a toolbar button,
  Places entry or checkbox was clicked.
- Extracting an archive on an FTP or WebDAV share or NTFS image gives a clear
  message instead of a technical one.
- A payload download that fails at once (no internet) now says so; messages are
  larger and stay longer.
- Reduced memory use, and closed the 7-Zip helper after extraction.
- Updated the build to SDK 0.50.

## v0.4.9 — 2026-10-24 (pre-release)

- Added SMB2/3 connections, share browsing, file operations, transfers, previews,
  text editing, space information and remote PKG support.
- Added more archive formats, AES ZIP, multiple-archive extraction and recovery
  of saved queues and partial folder merges.
- Added individual or combined downloads and top-bar Results.
- Improved large-folder copies, temporary files, overwrite handling, cancellation,
  archive permissions, long paths and PKG request handling.
- Included oz5hk's RAR cancellation fix.
- Kept the interface English-only and removed the Triangle/F1 search shortcut.
- Assigned R1 to open the highlighted item while keeping Square selection and
  normal X behavior.
- Fixed old archive progress reappearing after reload and delayed replies after sleep.
- Updated the build to SDK 0.45 and LLVM 23.1.4; corrected firmware detection and
  Windows helper linking.

## v0.4.4 — 2026-08-11

- Added Media-tile registration and a single payload containing the file manager,
  archive support and package worker.
- Added PKG details, icon preview, installation and download actions.
- Added a permissions dialog with presets and recursive changes.
- Added clickable storage summaries and improved console navigation.
- Added PS5-native FIH packages alongside CNT support, with system-package checks
  and internal-storage path mapping.
- Improved startup, shutdown, reinjection, archive cancellation and concurrency.
- Saved the last path and sort order; improved long-path display and file actions.
- Checked ZIP/RAR/7z, a FIH package and 512 MiB transfers on firmware 11.60.

## v0.4.4 Alpha 2 — 2026-08-11

- Added FIH packages and corrected installer identity on firmware 11 and newer.
- Limited installer startup waits and improved archive cancellation.
- Improved reinjection, diagnostics and worker synchronization.
- Checked the Internet Browser PKG, archives and 512 MiB transfers on firmware 11.60.

## v0.4.4 Alpha 1 — 2026-08-11

- Combined separate helpers into one `bfpilot.elf` with an included package worker.
- Added package validation, system-package rejection and internal-storage path mapping.
- Improved tile registration, startup limits and shutdown.
- Saved path/sort preferences and improved back navigation and parent-folder reveal.

## v0.4.3 — 2026-07-27

- Added text creation/editing and recursive folder uploads.
- Improved copy, move, delete, upload and archive handling.
- Kept direct-target transfers alongside Copy/Move/Paste.
- Improved large-file transfers, search and the dark interface.

## v0.4.3 Alpha 3 — 2026-07-27

- Made the toolbar more compact, with secondary actions in More.
- Adjusted the dark theme and layout for smaller screens.
- Made target transfers and clipboard transfers easier to distinguish.

## v0.4.3 Alpha 2 — 2026-07-27

- Showed upload feedback only while dragging files.
- Restored direct Copy/Move alongside Paste Here.
- Made target shortcuts set the destination without navigating away.

## v0.4.3 Alpha 1 — 2026-07-26

- Added clipboard-style Copy/Move/Paste and restored double-click opening.
- Fixed the empty-folder layout, upload feedback and virtual scrolling.
- Improved action availability and the clipboard panel.
- Added buffered large-file copying, periodic output flushing and transfer timing.
- Improved search paging and directory-relative file checks.

## v0.4.2 Test Build — 2026-07-22

- Added UTF-8 text editing with conflict checks and newline preservation.
- Added recursive drag-and-drop uploads in supported browsers.
- Kept existing files until their replacements were complete.
- Improved path, symbolic-link and filesystem-boundary checks.
- Added ShadowMountPlus write warnings and serialized file-changing operations.
- Added ELF-header validation to Windows builds.

## v0.4.1

- Used separate file-manager and Media-tile installer payloads.
- Added payload loading, permissions, multi-selection and case-insensitive paths.
- Added split 7z archives and improved toolbar wrapping.
- Stored logs, index, shortcuts and archive state under `/data/BFpilot`.

## v0.4.0 — 2026-07-14

- Improved upload buffering and connection reuse.
- Improved Index All and copy/move free-space checks.
- Tested on firmware 11.60.

## v0.3.10

- Increased transfer buffers and reduced repeated upload notifications.

## v0.3.9

- Improved uploads and multi-root indexing.
- Added copy/move free-space checks and larger buffers.
- Added I/O source checks in `scripts/check_io.py`.

## v0.3.8

- Added overwrite/merge/skip choices, checkboxes and select-all.
- Added image pan/zoom/rotation and log selection.
- Used `0777` for new files and added ZipCrypto/ZIP64 support.

## Earlier

- Added exit/reload, archives, dark theme, virtual scrolling and indexed search.
- Introduced a separate launcher installer, later combined into the main payload.
