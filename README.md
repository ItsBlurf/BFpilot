# BFpilot

A lightweight file manager for PS5. Run one payload and manage files from your
TV, phone or computer on the same local network.

[**Download**](https://github.com/ItsBlurf/BFpilot/releases) ·
[Release notes](docs/RELEASE_NOTES_v0.5.0-beta.1.md) ·
[Documentation](#documentation) ·
[Report a problem](https://github.com/ItsBlurf/BFpilot/issues/new/choose)

> **0.5.0 Beta 1 is a pre-release.** It is tested on firmware 11.60 only. The last
> stable version is [0.4.4](https://github.com/ItsBlurf/BFpilot/releases/tag/v0.4.4).

![BFpilot Files with a folder and a text file selected](docs/images/files.png)

<sub>The pictures show sample data.</sub>

## Quick start

1. Download `bfpilot.elf` from the **Assets** of your chosen [release](https://github.com/ItsBlurf/BFpilot/releases).
   The copy in the repository root is older.
2. Start your PS5 ELF loader and send the downloaded file to port `9021`.
3. Open **BFpilot** under **Media** on your PS5, or enter `http://YOUR_PS5_IP:5905/`
   in a browser on the same network. Replace `YOUR_PS5_IP` with the console’s local address.

<details>
<summary>Send the release from a PC with Python 3</summary>

From the repository folder, replace `YOUR_PS5_IP` and the file path below.

```sh
python3 payload_sender.py YOUR_PS5_IP 9021 /path/to/your/download/bfpilot.elf
```

</details>

To update, finish any active jobs, exit BFpilot, send the new file and reload the
page. Your saved settings and GitHub list are kept.

> **Use a trusted network.** BFpilot has no password. Anyone who can reach it can
> manage files on your PS5. Keep port `5905` off the public internet.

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
- Open NTFS disk images, and read NTFS USB drives.
- Search all drives, edit text files, view images.
- Load ELF, BIN and JS payloads and install PKG files.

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

**Payloads → GitHub** starts with [ItsBlurf/PoorDS4](https://github.com/ItsBlurf/PoorDS4)
as its only project. You can add others or remove it. The payload catalog is separate.

## Controller

| Button | Action |
| --- | --- |
| D-pad | Move through items and controls |
| R1 | Open the highlighted item, or press the focused button |
| Square | Select or clear the highlighted file |
| L2 / R2 | Switch between visible sections |
| X | Normal browser click |

## Compatibility

- Tested on firmware **11.60**. Reports from other firmware versions are welcome.
- Archives on a network share must be copied to the PS5 before extracting.
- Check PS5 notifications for package installation progress. Keep a network
  source online until installation finishes.

See [installation and compatibility](docs/COMPATIBILITY_STRATEGY.md) for details and
[known limitations](docs/COMPATIBILITY_STRATEGY.md#known-limitations). Keep backups
of important files.

### Downloads and DNS

Local file management works without internet access. If the console uses `127.0.0.1`
for DNS, check that its DNS service is running. The optional **GitHub-only DNS**
setting uses `1.1.1.1` or `8.8.8.8` for supported GitHub and catalog addresses
when the console lookup fails. It starts off.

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

BFpilot is [MIT licensed](LICENSE). It builds on and learned from the work of many
people in the PS5 homebrew community. Packages and Payloads were inspired by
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
