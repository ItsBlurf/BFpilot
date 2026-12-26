# BFpilot

A lightweight PS5 file manager in one payload. Manage files on your TV with
a controller or from a phone or computer on the same network.

[**Download 0.5.1**](https://github.com/ItsBlurf/BFpilot/releases/tag/v0.5.1) ·
[Release notes](docs/RELEASE_NOTES_v0.5.1.md) ·
[Documentation](#documentation) ·
[Report a problem](https://github.com/ItsBlurf/BFpilot/issues/new/choose)

**0.5.1** · Tested on PS5 firmware 11.6 · [Changelog](CHANGELOG.md)

**0.5.2 Beta 1** adds startup support for firmware 14.23, 14.40 and 14.42, plus fixes
that protect your files and updated archive and SMB libraries. Tested on PS5 firmware 11.6.
[Download the beta](https://github.com/ItsBlurf/BFpilot/releases/tag/v0.5.2-beta.1) ·
[What changed](docs/RELEASE_NOTES_v0.5.2-beta.1.md)

![Files with the Saves folder and notes.txt selected](docs/images/files.png)

<sub>Files with all four optional features enabled. Both screenshots use sample data.</sub>

## Lightweight at idle

With all four features enabled, BFpilot used **about 9 MB of RAM at idle**
on my PS5. It frees the search index when it’s no longer needed and closes
the archive helper after 30 seconds of inactivity. Active jobs can use more.

I built BFpilot for my own PS5 and decided to share it. I often leave it open
between jobs, so I wanted to keep it light. If you already use WFM, PLDMGR,
PKGMGR or similar tools, keep the setup that works for you. Even if those tools use
over 50 MB together, that’s a small amount of RAM on a PS5.

## Quick start

1. Download **`bfpilot.elf`** from the **Assets** of the [0.5.1 release](https://github.com/ItsBlurf/BFpilot/releases/tag/v0.5.1).
   On firmware 14.23, 14.40 or 14.42, use the [0.5.2 beta](https://github.com/ItsBlurf/BFpilot/releases/tag/v0.5.2-beta.1).
   The file in the repository root is an older build from October 2026.
2. Once BFpilot is running, open it under **Media** on your PS5 or visit
   `http://YOUR_PS5_IP:5905/` in a browser on the same network.

Use a trusted network. Anyone who can reach BFpilot can manage files without a password.

## Working with files

A fresh installation shows **Files** and **Settings**. Choose how to copy and
move files under **Settings → Copy and move**.

| Mode | How it works |
| --- | --- |
| **Clipboard** · default | Choose **Copy** or **Move**, then browse to a folder and select **Paste Here**. |
| **Destination** | Pick a folder in the side panel, then choose **Copy There** or **Move There**. |
| **Both** | Show both sets of controls. |

### Transfer recovery

Turn on **Settings → Resume transfers** in the browser you use. For a
single local file of **64 MiB or more**, repeat the same copy, cross-drive
move or upload. **Resume** checks the saved data and continues. **Cancel**
keeps it for later. **Start over** discards the saved progress.

For individual downloads, use your browser’s download manager.
See [supported operations and limits](docs/TRANSFER_RECOVERY.md).

### File permissions

On local storage, select files or folders and choose **More → Change Permissions**.
For one item you can also select its permissions in the file list.
**Apply recursively to all subdirectories & files** includes everything
inside the selected folders. It starts unchecked. Apply only the access
you need. Cancelling stops further changes and keeps those already made.

### More file tools

- Copy, move or delete several items in one job. Check **Results** for recent jobs.
- Upload files and folders. Download files individually or together as a TAR archive.
- Extract ZIP, RAR, 7z and [other formats](docs/ARCHIVE_EXTRACTION.md).
  Keep all parts of a standard multipart RAR in one folder and select any part.
- Connect to [SMB, FTP and WebDAV](docs/NETWORK.md) servers and browse NTFS disk images.
- Search indexed folders, rename files, change permissions, edit text and view images.
- Open PKGs and load ELF, BIN or JS payloads directly from **Files**.

### USB drives

Plug in a drive and wait a few seconds or choose **Refresh**. **Files** detects
supported NTFS drives even with Storage off. For exFAT, the PS5 must mount the drive first.

BFpilot keeps up to four physical NTFS volumes open for reading.
Opening another lets you switch between their files. Closing NTFS closes
all open volumes. Copy through console storage to transfer between them.

At the root of a USB drive, **More** can hide Windows system folders.
This only filters the list. Searching by name still finds them.

**NTFS opens read-only.** To write to a supported drive for one session, back
up important files and close WFM and any other tools using the drive. Turn on
**Storage** under **Settings → Features**, then choose **Storage → Overview → Enable writing**.
Check the drive name before confirming.

Finish all transfers, clear your selection in Files and choose **Close NTFS volume**
(under **More** if needed) before unplugging the drive or using another tool.
Reopening starts read-only. See [drive checks and limits](docs/COMPATIBILITY_STRATEGY.md#usb-drives).

## Make it yours

In **Settings**, choose a text size and language for each browser. English is
the default. **Deutsch**, **Français**, **Italiano** and **العربية** are also
available. Arabic uses a right-to-left layout.

![Settings with English and Clipboard selected and all four optional features off](docs/images/settings.png)

### Optional features

All four start **off** on a fresh installation. Turn them on individually
under **Settings → Features**. Updates keep your saved choices.

| Feature | What it does |
| --- | --- |
| Packages | Finds PKGs and compares them with installed versions. |
| Payloads | Manages favorites, downloads, updates, autoload and running payloads. |
| Storage | Shows free space, large files and folders, installed titles and NTFS controls. |
| Temperature and fan | Shows temperatures and fan speed. Changing the fan target is optional. |

## Controller

| Button | Action |
| --- | --- |
| D-pad | Move through files and controls |
| R1 | Open the highlighted item or press the focused button |
| Square | Select or clear the highlighted file |
| L2 / R2 | Switch between visible sections, with directions mirrored in Arabic |
| X | Click in the browser |

## Compatibility

BFpilot is designed for multiple PS5 firmware versions. Testing was on **11.6**.
Some features depend on the system functions available on your firmware.
0.5.1 cannot start on 14.23, 14.40 or 14.42. The 0.5.2 beta includes those versions,
but has not been confirmed on them yet.

- Copy archives from network shares or NTFS volumes to console storage before extracting.
- Keep the PKG source connected until installation finishes. Check PS5 notifications
  and installed content before retrying an unconfirmed submission.

See [installation and compatibility](docs/COMPATIBILITY_STRATEGY.md) and
[known limitations](docs/COMPATIBILITY_STRATEGY.md#known-limitations).

### Downloads and DNS

With PS5 DNS set to `127.0.0.1`, the console asks itself to look up website
names. Without a local DNS service such as nanoDNS, most lookups fail.
You can still open BFpilot by IP address and manage local files.

**Settings → GitHub-only DNS** is off by default. If a lookup fails, this
option lets BFpilot ask `1.1.1.1` or `8.8.8.8` for supported GitHub and
catalog addresses only. It leaves system DNS unchanged and does not block other traffic.

## Documentation

| Topic | Guides |
| --- | --- |
| Setup | [Media tile, packages and firmware](docs/COMPATIBILITY_STRATEGY.md) |
| Files | [USB drives](#usb-drives) · [Network shares](docs/NETWORK.md) · [Archives](docs/ARCHIVE_EXTRACTION.md) |
| Troubleshooting | [Temporary files and recovery](docs/PRIVATE_STAGING.md) · [Transfers](docs/PERFORMANCE_STABILITY.md) · [Uploads](docs/UPLOAD_PERFORMANCE.md) |
| Development | [Building and testing](docs/BUILDING.md) · [Folder-size API](docs/BACKGROUND_SIZE_API.md) · [Changelog](CHANGELOG.md) |

When [reporting a problem](https://github.com/ItsBlurf/BFpilot/issues/new/choose),
include your firmware, BFpilot version and the steps to reproduce it.
Remove private paths, addresses and credentials before sharing logs.

## Credits and license

BFpilot’s own code is [MIT licensed](LICENSE). The combined payload
includes the PS5 SDK runtime and is distributed under [GPLv3 or later](third_party/ps5-payload-sdk/LICENSE).
The release includes a source ZIP and third-party notices for anyone who wants
to rebuild it. See [NOTICE.md](NOTICE.md) for the full credits and licenses.

Thanks to [ItsPLK](https://github.com/itsPLK), [igorwojda](https://github.com/igorwojda/ps5-disk-space-analyzer)
and [drakmor](https://github.com/drakmor/fan_target) for the projects that inspired the optional features,
[strongt1me](https://github.com/strongt1me) for translations, SMB, sidebar and Exit improvements
and most of the fixes in 0.5.2 Beta 1, [eymenhuda](https://github.com/eymenhuda) for firmware 14.42 support,
and [oz5hk](https://github.com/oz5hk) for work on RAR cancellation.

## Support

- [PayPal](https://paypal.me/nblurf)
- Bitcoin (BTC): `1CW8JWSnWc5w7yKhYk7ixAFG487nU5Jrzc`
- USDT (Tron / TRC20): `TRcrCeonXzgyxjR4LGzo4JdfEHYGGqD3gX`

## Disclaimer

BFpilot is independent homebrew with no affiliation with Sony Interactive
Entertainment. PlayStation and PS5 are trademarks of their respective owners.
Use only files and software you are authorized to manage. Follow applicable laws
and third-party terms. Keep backups of important files. See the [license](LICENSE)
for warranty and liability terms.
