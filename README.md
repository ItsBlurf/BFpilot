# BFpilot

Web-based file manager for the PS5. Runs as a single `bfpilot.elf`, accessible
from the console browser or another device on the same network.

[Downloads](https://github.com/ItsBlurf/BFpilot/releases) · [Release notes](docs/RELEASE_NOTES_NEXT.md) · [Changelog](CHANGELOG.md)

## Features

- Browse, copy, move, rename, delete and change permissions.
- Upload files and folders; download selections individually or as a TAR.
- Connect to SMB2/3 shares for file transfers, editing and PKG access.
- Extract ZIP/ZIPX, RAR, 7z and [other formats](docs/ARCHIVE_EXTRACTION.md),
  including supported encrypted and split archives.
- Queue multiple extractions, merge folders and review operation results.
- Search indexed paths, edit text files and view images.
- Load ELF/BIN/JS payloads and submit local or SMB-hosted PKGs for installation.
- **Payloads:** keep a payload library, download from GitHub releases or the
  PLK payload catalog, check for updates, autoload once after each console
  start, and see or stop running payloads.
- **Packages:** find PKGs on USB, M.2 and chosen folders and compare them with
  what is installed.
- **Storage:** drive space, biggest files and folders, installed titles and
  uninstall.
- **Settings:** fan target and temperatures, text size, and whether Files shows
  **Copy & paste**, **Send to folder** or both. Features you do not use (Packages,
  Payloads, Storage, Temperature and fan) can be turned off here. An off
  feature runs nothing in the background, also no autoload, and its tab is
  hidden. Files still opens packages and payloads.

Payload downloads need working DNS on the console. If its DNS is set to
`127.0.0.1` to block Sony servers, either run a DNS payload such as
[nanoDNS](https://github.com/drakmor/nanoDNS), or turn on **GitHub-only DNS**
in Settings. With that on, BFpilot asks 1.1.1.1 (then 8.8.8.8) only for
GitHub's download addresses and the built-in catalog, and only when the
console's own DNS cannot answer. It is off by default.

## Usage

Load `bfpilot.elf` through your ELF loader on port **9021**:

```sh
python3 payload_sender.py <PS5_IP> 9021 bfpilot.elf
```

Open **`http://<PS5_IP>:5905/`**. BFpilot registers a Media tile automatically;
no separate installer is needed. Reload the browser page after updating.

### Controller

| Button | Action |
| --- | --- |
| L2 / R2 | Previous / next section |
| R1 | Open the highlighted item (in other sections: press the focused button) |
| D-pad | Move through items or controls |
| Square | Toggle selection |
| X | Normal browser interaction |

R1 opens the highlighted item regardless of multi-selection.

## Compatibility

Tested on firmware **11.60**.

Direct SMB extraction is unsupported; copy the archive locally first. For SMB
installs, keep the server and source file available until installation finishes.
PKG queue acceptance does not confirm completed installation.

See [known limitations](docs/COMPATIBILITY_STRATEGY.md#known-limitations).
Keep backups of important files.

## Build

Built with [PS5 payload SDK 0.50](https://github.com/ps5-payload-dev/sdk/releases/tag/v0.50)
and LLVM 23.1.4. GNU Make and Python are also required.

```sh
export PS5_PAYLOAD_SDK=/path/to/ps5-payload-sdk
make all
make inspect-imports
```

Windows: set `PS5_PAYLOAD_SDK` and run `build.cmd` from a configured toolchain
environment. Output: `bfpilot.elf`.

To build the optional FTP/WebDAV adapter for development, download
the official [curl 8.23.0 source archive](https://github.com/curl/curl/releases/tag/curl-8_23_0).
On Linux or WSL, run `bash scripts/build_net_curl.sh ps5 curl-8.23.0.tar.xz <new-build-directory>`
with the PS5 SDK and LLVM configured. The script checks the archive SHA-256 and
keeps the build outside the SDK. Pass the resulting `install` directory as
`BFPILOT_NET_CURL_PREFIX` when running Make (or `build.cmd` with a Windows-readable
prefix). Enabled builds expose FTP and WebDAV in **Network Connections**.
Plain FTP supports MLSD and compatible LIST listings. FTP and HTTP WebDAV
use unencrypted connections.

Use **Upload Files** or **Upload Folder** to keep your filenames on FTP.
BFpilot uploads to a unique staging folder before publishing the requested
name. The server decides whether it can replace an existing file.
**Copy** to FTP stages files and folders before publishing. Folder copies
use a typed Unix-style FTP listing and require an unused destination name.
**Move** and **Paste Here** support files and folders within one FTP
connection and from local storage or SMB into FTP. Moving a WebDAV file
into FTP requires a strong source revision. Moves into FTP read back and
verify every copied file before removing the source. **Rename**, **Copy**, and **Move**
ask for confirmation before FTP publication. When a reply is lost, open
**Results** to check the source, destination, or staging path.
FTP folder deletion requires a Unix-style `LIST -a` response. BFpilot checks
the selected tree before removing entries and stops when it sees a link or
special file. Cancellation or a server error can leave a partially deleted
folder. Refresh to see the remaining files.
WebDAV files with a strong source revision can move to an unused filename
in an existing local folder. BFpilot stages the complete file on the same
device and checks the published file before removing that WebDAV revision.
FTP text editing checks the original bytes before publishing a staged save.
FTP rename has no server-side version check, so another editor can still
change the file in the interval between BFpilot's final check and rename.
The server must allow replacing the file.

Payload downloads (GitHub and catalogs) need HTTPS. Download the official
[Mbed TLS 3.6.8 archive](https://github.com/Mbed-TLS/mbedtls/releases/tag/mbedtls-3.6.8)
and add `--tls mbedtls-3.6.8.tar.bz2` to the `build_net_curl.sh` command. A
prefix built this way turns HTTPS on automatically. Optionally pass a curl
prefix without TLS as `BFPILOT_PKG_SOURCE_CURL_PREFIX` to keep the internal
PKG source helper smaller; it never uses HTTPS.

Pass `--ftp-stou` as the fourth argument to `build_net_curl.sh` to enable
**Upload with a server-generated name**. This action uploads one file into a
fresh BFpilot upload folder. It requires an FTP server that supports STOU and
allows creating files and directories. The upload result shows the path.

## Documentation

- [Archives](docs/ARCHIVE_EXTRACTION.md)
- [Installation and compatibility](docs/COMPATIBILITY_STRATEGY.md)
- [Temporary files and recovery](docs/PRIVATE_STAGING.md)
- [Transfers](docs/PERFORMANCE_STABILITY.md) and [upload troubleshooting](docs/UPLOAD_PERFORMANCE.md)
- [Folder-size API](docs/BACKGROUND_SIZE_API.md)

Settings and logs: `/data/BFpilot`. Binary checksums: [SHA256SUMS](SHA256SUMS).

## License

[MIT](LICENSE). See [NOTICE.md](NOTICE.md) for contributors and third-party licenses.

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
