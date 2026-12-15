# Building and testing

## Requirements

- [PS5 payload SDK 0.50](https://github.com/ps5-payload-dev/sdk/releases/tag/v0.50)
- LLVM 23.1.4, GNU Make and Python 3
- For FTP, WebDAV and HTTPS: [curl 8.23.0](https://github.com/curl/curl/releases/tag/curl-8_23_0)
  and [Mbed TLS 3.6.8](https://github.com/Mbed-TLS/mbedtls/releases/tag/mbedtls-3.6.8) source archives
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
bash scripts/build_net_curl.sh ps5 curl-8.23.0.tar.xz <new-folder> --tls mbedtls-3.6.8.tar.bz2
```

Then build with the resulting `install` folder:

```sh
make release BFPILOT_NET_CURL_PREFIX=<new-folder>/install BFPILOT_NTFS_IMAGE=1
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
| `node scripts/test_*_host.mjs` (one at a time) | Page and source checks |
| `bash scripts/host/build_host.sh` | Builds the server for Linux with a simulated PS5 |
| `bash scripts/host/run_extras_suite.sh` | Runs that server and tests its API (root, own temporary folder) |
| `python scripts/host/ui_*.py` | Browser tests against that server (needs Playwright) |

`build_host.sh` needs a curl folder built with `build_net_curl.sh host … --tls …`;
pass its `install` folder as `BFPILOT_HOST_TLS_PREFIX`.

The `ps5-*` Make targets run against a real console. Those that write only do so
with `BF_ALLOW_PS5_WRITE=1`.
