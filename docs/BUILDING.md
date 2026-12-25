# Building and testing

## Requirements

- [PS5 payload SDK](https://github.com/ps5-payload-dev/sdk) at commit
  [`dfcd88c`](https://github.com/ps5-payload-dev/sdk/tree/dfcd88c5b30c6afd60a8ee771e46fef23e6a6aa0).
  It adds firmware 14.23, 14.40 and 14.42 to [0.50](https://github.com/ps5-payload-dev/sdk/releases/tag/v0.50).
  Only `crt/` differs, so you can also use the 0.50 release and replace
  `target/lib/crt1.o` with one built from that commit. Use a path without spaces.
- LLVM 23.1.4, GNU Make and Python 3
- For FTP, WebDAV and HTTPS: [curl 8.23.0](https://github.com/curl/curl/releases/tag/curl-8_23_0)
  and [Mbed TLS 3.6.8](https://github.com/Mbed-TLS/mbedtls/releases/tag/mbedtls-3.6.8) source archives
- For RAR decoding, install Rust nightly 2026-12-18 with rust-src. Set
  `BFPILOT_RUST` to its rustup name. The build script adapts a private copy
  of the standard library to PS5 threads. It leaves the installed library
  untouched. Cargo uses the versions locked in `src/rar/Cargo.lock`.
  Run `rustup toolchain install nightly-2026-12-18 --profile minimal --component rust-src`
  and `export BFPILOT_RUST=nightly-2026-12-18` on Linux. On Windows use
  `nightly-2026-12-18-x86_64-pc-windows-gnu` and MinGW.
- For NTFS: Rust with the `x86_64-unknown-freebsd` target

## Basic build

```sh
export PS5_PAYLOAD_SDK=/path/to/ps5-payload-sdk
make all
```

On Windows, set `PS5_PAYLOAD_SDK` and run `build.cmd` from an environment with the
tools above; it passes its arguments to Make. The result is `bfpilot.elf`. This build
has no FTP, WebDAV, NTFS or payload downloads.

## Release build

Build curl once on Linux or WSL. The script checks the SHA-256 of both archives,
turns on Mbed TLS's thread locks (BFpilot can run several HTTPS requests at once)
and writes only to the new folder:

```sh
bash scripts/build_net_curl.sh ps5 curl-8.23.0.tar.xz ../bfpilot-curl-ps5 --tls mbedtls-3.6.8.tar.bz2
```

Then build with the resulting `install` folder:

```sh
make release BFPILOT_NET_CURL_PREFIX="$PWD/../bfpilot-curl-ps5/install" BFPILOT_NTFS_IMAGE=1
```

`make release` stops when one of these parts is missing, and checks that the payload
only requires system functions from `scripts/required_functions.txt`.

Options:

- `BFPILOT_PKG_SOURCE_CURL_PREFIX`: a second curl folder built without `--tls`. It
  keeps the internal package helper smaller, which never uses HTTPS.
- `--ftp-stou` for `build_net_curl.sh`: adds **Upload with a server-generated name**
  for FTP servers that support STOU.

The version is set in `Makefile` and `src/version.h`.

## Tests

The tests run on Linux or WSL and need no console:

| Command | What it checks |
| --- | --- |
| `bash scripts/run_unit_tests.sh` | Memory, packed files and JSON parts |
| `for test in scripts/*host.mjs; do node "$test" || exit 1; done` | Page, source and translation checks |
| `bash scripts/test_scan_errors.sh` | Simulated storage errors and index recovery |
| `bash scripts/host/build_host.sh` | Builds the server for Linux with a simulated PS5 |
| `bash scripts/host/run_extras_suite.sh` | Runs that server and tests its API (root, own temporary folder) |
| `python scripts/host/ui_language.py` | Language switching, right-to-left layout and dialog sizing in Chrome |
| `python3 scripts/host/test_permissions.py` | Linux walker, locked files, skipped links, depth and cancellation. Run as an ordinary user. |
| `python scripts/host/ui_permissions_dialog.py` | All permission checkboxes, layout, translated failures and multi-selection in Chrome with simulated replies |
| `python scripts/host/ui_pending_actions.py` | Delayed editor, path, search, log and setting actions with simulated replies |
| `python scripts/host/ui_action_integrity.py` | Simulated delayed replies, offline scans, wrong-source actions, duplicate launches, storage and settings |
| `python scripts/host/ui_integrity.py` | Local selections, Search permissions, keyboard focus, broken images, clipboard retries and two clients |
| `python scripts/host/ui_permissions.py` | Real form submissions and readback of nested modes on a disposable host server |
| `python scripts/host/ui_file_workflow.py` | Real browser folder uploads, TAR and separate downloads, clipboard, editor and deletion on the same kind of server |

Run `python scripts/host/run_browser_regressions.py` for the combined file and
action checks against an isolated, all-features host. The extras suite also
checks concurrent writes on a second temporary filesystem.

For the last three tests set `BFPILOT_URL` to the isolated host URL with a trailing slash.
Use a fresh fixture, Clipboard mode, English and no other jobs. The permission
API test in the extras suite also compares GET and POST with the files on disk.


`build_host.sh` needs a curl folder built with `build_net_curl.sh host … --tls …`;
pass its `install` folder as `BFPILOT_HOST_TLS_PREFIX`. The API suite needs
Linux namespaces and mount privileges. It starts and stops its own test server.

`make_fixture.py ROOT` creates a fresh test installation. Use a new, empty
folder for `ROOT`. The four optional features start off and Files uses Clipboard.
Pass `--all-features` for tests that need all sections and both copy modes.
Browser checks need Playwright, Chrome and axe-core. Set `BFPILOT_AXE` to
your local `axe.min.js`. The language and Storage warning tests use local
fixtures. Other browser tests expect a running PC test server.

The `ps5-*` Make targets run against a real console. Those that write only do so
with `BF_ALLOW_PS5_WRITE=1`.

### USB checks on Linux

The drive tests use disposable images and loop devices. Run them as root on
an isolated Linux test machine with a host build. The drive tests need
`ntfs-3g`, `sfdisk` and a host build with NTFS enabled. The exFAT checks
need `mkfs.exfat`, `mount.exfat-fuse` and `fsck.exfat`.

- `scripts/host/test_ntfs_drive.py` checks discovery, stale confirmations,
  read-only defaults, explicit write access, file operations and independent
  readback on both 512-byte and 4096-byte logical sectors.
- `scripts/host/test_exfat.py` checks mounted drives, free space, file hashes
  and progress across allocation unit sizes.
- `scripts/host/ui_ntfs.py` exercises the browser controls with simulated
  drive responses. It needs Python Playwright, Chrome and the axe script
  configured by `scripts/host/ui_harness.py`.

Real drive testing requires a separate, backed-up device. Keep the drive
connected through cleanup and verify the result after closing and reopening.
