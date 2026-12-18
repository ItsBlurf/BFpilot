# BFpilot

A lightweight file manager for PS5. Run one payload and manage files from your
TV, phone or computer on the same local network.

[**Download**](https://github.com/ItsBlurf/BFpilot/releases) ·
[Release notes](docs/RELEASE_NOTES_v0.5.0.md) ·
[Documentation](#documentation) ·
[Report a problem](https://github.com/ItsBlurf/BFpilot/issues/new/choose)

**0.5.0** · Tested on PS5 firmware 11.6 · [Changelog](CHANGELOG.md)

![BFpilot Files with a folder and a text file selected](docs/images/files.png)

<sub>Files with all four optional features enabled. Screenshots use sample data.</sub>

## Lightweight at idle

With all four features enabled, BFpilot used **about 9–10 MB of RAM at idle**
on my PS5. It frees the search index from memory when it’s no longer in use
and closes the 7-Zip helper 30 seconds after extraction. Active jobs can use more.

I built BFpilot mainly for my own PS5 and decided to share it. I often leave
it open between jobs, so I wanted to keep it light.

If you already use WFM, PLDMGR, PKGMGR or similar payloads, keep the setup
that works for you. Even if those tools use over 50 MB of RAM together,
that’s a small amount on a PS5 and unlikely to affect everyday use.
Enable just the features you need. Close other tools using an NTFS drive before writing to it.

## Quick start

Download `bfpilot.elf` from the **Assets** of your chosen [release](https://github.com/ItsBlurf/BFpilot/releases).
The file and checksum at the root of this repository are from October 2026.
That file also reports 0.5.0. Use the release assets for the current build.

Once BFpilot is running, open it under **Media** on your PS5 or visit
`http://YOUR_PS5_IP:5905/` in a browser on the same network.
Use a trusted network. Anyone who can reach BFpilot can manage files without a password.

## Working with files

A fresh installation opens **Files** with **Settings** beside it. Select an item,
choose **Copy**, open another folder and choose **Paste Here**. Change the controls
under **Settings → Copy and move**.

| Mode | How it works |
| --- | --- |
| **Clipboard** · default | Pick **Copy** or **Move**, browse to a folder, then choose **Paste Here**. |
| **Destination** | Choose a folder in the side panel and use **Copy There** or **Move There**. |
| **Both** | Show both sets of controls. |

### More file tools

- Browse, copy, move, rename, delete and change permissions, with progress and cancel.
- Upload files and folders. Download individual files or a selection as TAR.
- Extract ZIP, RAR, 7z and [other formats](docs/ARCHIVE_EXTRACTION.md), including
  passwords, split archives and several archives in a row.
- Connect to [SMB, FTP and WebDAV](docs/NETWORK.md) servers.
- Open NTFS disk images and [NTFS USB drives](#usb-drives).
- Search all drives, edit text files, view images.
- Load ELF, BIN and JS payloads and install PKG files.

### USB drives

**Files** shows supported USB drives automatically. After plugging one in,
wait a few seconds or choose **Refresh**. For exFAT, BFpilot uses the
drive mounted by the PS5.

**NTFS opens read-only.** To make changes on a supported drive, turn on
Storage under **Settings → Features**. Back up important files and close
WFM and other tools using that drive. Choose **Storage → Overview → Enable
writing** and check the drive shown in the confirmation.

Finish all transfers, clear the selection in Files and choose **Close NTFS
volume** (under **More** if needed) before unplugging or using another tool.
Reopening starts read-only. See the [drive checks and limits](docs/COMPATIBILITY_STRATEGY.md#usb-drives).

## Make it yours

Under **Settings → Language**, choose **English** (default), **Deutsch**,
**Français**, **Italiano** or **العربية**. Arabic uses a right-to-left layout.
The browser remembers your choice when local storage is available.

![BFpilot Settings with Clipboard selected and all four features off](docs/images/settings.png)

### Optional features

All four start **off**. Enable them individually under **Settings → Features**.
Changes take effect immediately. Files can still open PKGs and payloads directly.

| Feature | What it does |
| --- | --- |
| Packages | Finds PKG files on your drives and compares them with what is installed |
| Payloads | Organizes your library, checks for updates and manages downloads, autoload and running payloads. |
| Storage | Shows free space, large files and folders, installed games and apps. |
| Temperature and fan | Shows temperatures and fan speed. Changing the fan target is a separate action. |

## Controller

| Button | Action |
| --- | --- |
| D-pad | Move through items and controls |
| R1 | Open the highlighted item, or press the focused button |
| Square | Select or clear the highlighted file |
| L2 / R2 | Move left or right through visible sections, including in Arabic |
| X | Normal browser click |

## Compatibility

- BFpilot is designed to work across PS5 firmware versions. Reports from other versions are welcome.
- Archives on a network share must be copied to the PS5 before extracting.
- Check PS5 notifications for package installation progress. Keep a network
  source online until installation finishes.

See [installation and compatibility](docs/COMPATIBILITY_STRATEGY.md) for details and
[known limitations](docs/COMPATIBILITY_STRATEGY.md#known-limitations). Keep backups
of important files.

### Downloads and DNS

Setting PS5 DNS to `127.0.0.1` tells the console to ask itself for website
addresses. Without a local DNS service such as nanoDNS, most names won’t resolve.
You can still open BFpilot by IP address and manage local files.

Turn on **Settings → GitHub-only DNS** if you want GitHub downloads to work
with that setup. When the console’s lookup fails, BFpilot asks `1.1.1.1` or
`8.8.8.8` only about supported GitHub addresses and the built-in catalog.
Other sites still depend on the PS5’s normal DNS. This option starts off,
leaves system settings unchanged and does not filter network traffic.

## Documentation

| Topic | Guides |
| --- | --- |
| Setup | [Media tile, packages and firmware](docs/COMPATIBILITY_STRATEGY.md) |
| Drives and shares | [SMB, FTP and WebDAV](docs/NETWORK.md) · [Archives](docs/ARCHIVE_EXTRACTION.md) |
| Troubleshooting | [Temporary files and recovery](docs/PRIVATE_STAGING.md) · [Transfers](docs/PERFORMANCE_STABILITY.md) · [Uploads](docs/UPLOAD_PERFORMANCE.md) |
| Development | [Building and testing](docs/BUILDING.md) · [Folder-size API](docs/BACKGROUND_SIZE_API.md) · [Changelog](CHANGELOG.md) |

When [reporting a problem](https://github.com/ItsBlurf/BFpilot/issues/new/choose),
include your firmware, BFpilot version and the steps that led to the problem.
Remove private paths, addresses and credentials from `/data/BFpilot/log.txt`
before sharing any lines.

## Credits and license

BFpilot's own code is [MIT licensed](LICENSE). The combined 0.5.0 payload
uses [GPLv3 or later](third_party/ps5-payload-sdk/LICENSE) because it includes
the PS5 SDK runtime. Only `bfpilot.elf` is needed to run BFpilot. Thanks to the PS5 homebrew community for
the ideas and tools behind BFpilot. Packages and Payloads were inspired by
[ItsPLK](https://github.com/itsPLK), Storage by
[igorwojda](https://github.com/igorwojda/ps5-disk-space-analyzer), and the fan
controls by [drakmor](https://github.com/drakmor/fan_target). Thanks to
[strongt1me](https://github.com/strongt1me) for translations and SMB improvements.
See [NOTICE.md](NOTICE.md) for original sources, contributions and third-party licenses.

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
