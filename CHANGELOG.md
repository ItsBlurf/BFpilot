# Changelog

## v0.5.0

[Release notes](docs/RELEASE_NOTES_v0.5.0.md)

Changes since Beta 2

- Keep interrupted transfers intact when the recovery prompt is dismissed.
  Only **Start over** discards progress.
- Give filenames more space on narrow screens with larger text.
- Include the js-sha256 license in the standalone third-party notices.

- Add optional [transfer recovery](docs/TRANSFER_RECOVERY.md) for large
  local files. Verify saved bytes before continuing an upload, copy or
  cross-drive move. Let compatible browsers resume individual downloads.
- Keep up to four physical NTFS volumes open for reading. Reserve writes
  for a single selected volume. Close NTFS to release all readers.
- Detect sustained exFAT write slowdowns on large USB copies and uploads.
  Check file identity and position before continuing through a fresh handle.
- Add an optional Windows system folder filter under More at USB roots.

- Check the complete selected menu regions before opening fullscreen. If
  the check exceeds its budget, leave the PS5 menu alone.
- Keep fullscreen accessible with Extra large text on compact screens.
  Fold shortcuts by default on narrow screens unless a preference is saved.
- Show completed folder measurements in the Size column. Click Size to
  sort measured folders. Refreshing the folder clears measurements.
- Give SMB connections up to 30 seconds to open. Support WebDAV Digest
  authentication in addition to Basic.

- Fix a fullscreen failure after startup when the PS5 loads the menu
  in separate memory areas or leaves gaps between its files.
  If BFpilot cannot identify the menu, it leaves the window open.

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
