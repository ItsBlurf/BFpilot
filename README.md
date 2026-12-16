# BFpilot

A web-based file manager for the PS5. One payload, `bfpilot.elf`, opened from the
console's browser or from any phone or PC on the same network.

[**Download**](https://github.com/ItsBlurf/BFpilot/releases) ·
[Release notes](docs/RELEASE_NOTES_v0.5.0-beta.1.md) ·
[Changelog](CHANGELOG.md) ·
[Report a problem](https://github.com/ItsBlurf/BFpilot/issues)

> **0.5.0 Beta 1 is a pre-release.** It is tested on firmware 11.60 only. The last
> stable version is [0.4.4](https://github.com/ItsBlurf/BFpilot/releases/tag/v0.4.4).

![Files in BFpilot](docs/images/files.png)

<sub>The pictures show sample data.</sub>

## Features

**Files**

- Browse, copy, move, rename, delete and change permissions, with progress and cancel.
- Upload files and folders; download single files or a selection as TAR.
- Extract ZIP, RAR, 7z and [other formats](docs/ARCHIVE_EXTRACTION.md), including
  passwords, split archives and several archives in a row.
- Connect to [SMB, FTP and WebDAV](docs/NETWORK.md) servers.
- Open NTFS disk images, and read NTFS USB drives.
- Search all drives, edit text files, view images.
- Load ELF, BIN and JS payloads and install PKG files.

**Sections**

| Section | What it does |
| --- | --- |
| Packages | Finds PKG files on your drives and compares them with what is installed |
| Payloads | Payload library with icons, downloads from GitHub or a catalog, autoload, running payloads |
| Storage | Free space, biggest files and folders, installed games and apps |
| Settings | Temperatures and fan target, text size, fullscreen and how copying works |

Packages, Payloads, Storage and the fan controls can each be turned off in
Settings. A feature that is off runs nothing in the background.

English is the default. Choose German, French or Italian under **Settings → Language**.
The browser remembers your choice when local storage is available.

![Settings in BFpilot](docs/images/settings.png)

## Getting started

1. Start an ELF loader on the PS5 (port 9021).
2. Send the payload from your PC:

   ```sh
   python3 payload_sender.py <PS5_IP> bfpilot.elf
   ```

3. Open `http://<PS5_IP>:5905/` on any device, or use the BFpilot tile that
   appears under Media on the PS5.

To update, send the new `bfpilot.elf` and reload the page. Settings are kept.

BFpilot has no password: anyone on your network can open it. Use it on a network
you trust and do not forward port 5905 to the internet.

### Controller

| Button | Action |
| --- | --- |
| D-pad | Move through items and controls |
| R1 | Open the highlighted item, or press the focused button |
| Square | Select or clear the highlighted file |
| L2 / R2 | Previous / next section |
| X | Normal browser click |

## Compatibility

- Tested on firmware **11.60**. Other firmwares may work; reports are welcome.
- Archives on a network share must be copied to the PS5 before extracting.
- A PKG that was accepted by the PS5 is not installed yet. Follow the progress in
  the PS5's notifications, and keep a network source online until it finishes.

See [installation and compatibility](docs/COMPATIBILITY_STRATEGY.md) for details and
[known limitations](docs/COMPATIBILITY_STRATEGY.md#known-limitations). Keep backups
of important files.

### Downloads and DNS

Payload downloads need working DNS on the console. If its DNS is `127.0.0.1` to
block Sony servers, run a DNS payload such as
[nanoDNS](https://github.com/drakmor/nanoDNS), or turn on **GitHub-only DNS** in
Settings. BFpilot then asks 1.1.1.1 or 8.8.8.8 for GitHub's download addresses and
the built-in catalog, and only when the console's own DNS cannot answer. It is off
by default.

## Documentation

- [Archives](docs/ARCHIVE_EXTRACTION.md)
- [Network connections: SMB, FTP and WebDAV](docs/NETWORK.md)
- [Installation and compatibility](docs/COMPATIBILITY_STRATEGY.md)
- [Temporary files and recovery](docs/PRIVATE_STAGING.md)
- [Transfers](docs/PERFORMANCE_STABILITY.md) and [upload troubleshooting](docs/UPLOAD_PERFORMANCE.md)
- [Building and testing](docs/BUILDING.md)
- [Folder-size API](docs/BACKGROUND_SIZE_API.md)

Settings and logs are in `/data/BFpilot` on the PS5. Include `log.txt` when you
[report a problem](https://github.com/ItsBlurf/BFpilot/issues), after removing
anything private.

## Credits and license

BFpilot is [MIT licensed](LICENSE). It builds on and learned from the work of many
people in the PS5 homebrew community. Packages and Payloads were inspired by
[ItsPLK](https://github.com/itsPLK), Storage by
[igorwojda](https://github.com/igorwojda/ps5-disk-space-analyzer), and the fan
controls by [drakmor](https://github.com/drakmor/fan_target). All authors, sources
and third-party licenses are listed in [NOTICE.md](NOTICE.md).

## Support

- [PayPal](https://paypal.me/nblurf)
- Bitcoin (BTC): `1CW8JWSnWc5w7yKhYk7ixAFG487nU5Jrzc`
- USDT (Tron / TRC20): `TRcrCeonXzgyxjR4LGzo4JdfEHYGGqD3gX`

## Disclaimer

BFpilot is independent homebrew, not affiliated with or endorsed by Sony
Interactive Entertainment. PlayStation and PS5 are trademarks of their respective
owners. Intended for lawful file management and homebrew use; piracy and
unauthorized distribution of copyrighted content are not endorsed. You are
responsible for complying with applicable laws and third-party terms and for
using only content you are authorized to access. Keep backups. Provided "as is",
without warranty; liability is limited as stated in [LICENSE](LICENSE), subject
to applicable law.
