# Contributions and third-party code

The [MIT license](LICENSE) covers BFpilot's own code. Bundled libraries,
the embedded helpers and the SDK runtime keep their own terms. The MIT
license alone does not cover redistribution of the entire compiled file.
The combined payload is distributed under the
[GNU GPL version 3](third_party/ps5-payload-sdk/LICENSE) or later, with
corresponding source and build scripts. Individual components keep their
original licenses and notices.

- **strongt1me** contributed German, French and Italian translations, server
  message matching and translation tests in [PR #24](https://github.com/ItsBlurf/BFpilot/pull/24).
  The scrolling SMB form also draws on [PR #23](https://github.com/ItsBlurf/BFpilot/pull/23).
  Adapted for the current BFpilot interface under MIT.
  Thanks also for the [sidebar fix](https://github.com/ItsBlurf/BFpilot/pull/25),
  [PS5 Exit behavior](https://github.com/ItsBlurf/BFpilot/pull/26) and
  [German wording and status translations](https://github.com/ItsBlurf/BFpilot/pull/27).
  For 0.5.2, strongt1me also wrote the changes to the
  [package worker and queue](https://github.com/ItsBlurf/BFpilot/pull/28),
  [extraction and transfers](https://github.com/ItsBlurf/BFpilot/pull/29),
  [Files navigation](https://github.com/ItsBlurf/BFpilot/pull/30),
  [request checks](https://github.com/ItsBlurf/BFpilot/pull/31),
  [archive detection](https://github.com/ItsBlurf/BFpilot/pull/32) and
  [network logins](https://github.com/ItsBlurf/BFpilot/pull/33).
- **eymenhuda** contributed the move to an SDK with firmware 14.42 support and
  the matching release check in [PR #34](https://github.com/ItsBlurf/BFpilot/pull/34).
- **oz5hk:** RAR cancellation fix, including cancellation during output and
  clearing buffered output. [PR #15](https://github.com/ItsBlurf/BFpilot/pull/15).
- **bitplane and rars contributors** provide the RAR reader via
  [rars 0.13.4](https://github.com/bitplane/rars/tree/33b2cd8c3409254cd4560ab41be0053d6ce4f8da)
  under Apache 2.0. The reader credits Igor Pavlov and Dmitry Shkarin for PPMd.
  Only reading, encryption, parallel decoding and legacy name support are enabled.
  Rust runtime adaptations in `scripts/build_rars.py` use the Rust Project
  Developers' MIT or Apache 2.0 terms.
- **Alexander Roshal** wrote UnRAR. Thanks to [bizkut](https://github.com/bizkut/unrar-ps5)
  for the earlier PS5 port. [Historical notices](third_party/unrar-ps5/BFPILOT_SOURCE.md)
  are retained. Current builds exclude both UnRAR and the 7-Zip RAR codecs.
- **Igor Pavlov** wrote [7-Zip](https://www.7-zip.org/) and the public-domain
  [LZMA SDK](https://www.7-zip.org/sdk.html). The SDK's SHA-256 implementation
  credits Wei Dai's Crypto++.
- **Rich Geldreich, Tenacious Software LLC, RAD Game Tools, Valve Software
  and Martin Raiber** wrote [miniz](https://github.com/richgel999/miniz).
  See the [MIT notice](third_party/miniz/miniz_zip.c).
- **John Törnblom and contributors** maintain the
  [PS5 payload SDK](https://github.com/ps5-payload-dev/sdk/tree/dfcd88c5b30c6afd60a8ee771e46fef23e6a6aa0),
  used here at commit `dfcd88c`, six commits after 0.50. **Echo Stretch** added
  its support for firmware 14.23, 14.40 and 14.42. **fernandesyuri33** described
  how some of its functions hide errors in [issue 97](https://github.com/ps5-payload-dev/sdk/issues/97).
  The build links SDK startup code and runtime routines. See the
  [GPLv3](third_party/ps5-payload-sdk/LICENSE) or later and the individual
  file terms, including BSD notices for FreeBSD code. The SDK builds its C++
  runtimes from [LLVM](third_party/ps5-payload-sdk/LLVM-LICENSE.txt).
- **The Rust Project Developers** provide the Rust runtime used by the NTFS
  library under [MIT or Apache 2.0](https://www.rust-lang.org/policies/licenses).
- **owendswang / WFM 7-Zip Helper:** the separately built helper source under
  `third_party/wfm-7zip-helper` is based on commit
  `131ef9d75ded2f1c3b3f886a6c06dde4d5cda82f`, updated here to 7-Zip 26.06. Most code is
  LGPL-2.1-or-later, with the per-file BSD, public-domain and unRAR terms in
  its `DOC/License.txt` and `CPP/7zip/Bundles/WfmHelper/THIRD_PARTY_NOTICES.md`.
  BFpilot's MIT license does not replace those component licenses.
- **Ronnie Sahlberg and libsmb2 contributors:** `third_party/libsmb2` is pinned
  to 6.3.0, commit `2bcb014b23a8c8cccf534eea8bda2fe5df453cfd`, plus five later memory fixes
  listed in its `BFPILOT_SOURCE.json`, under
  LGPL-2.1-or-later and its bundled per-file terms. Keep the corresponding
  library source, local changes and complete build/relink inputs available.
  The BFpilot SMB adapter is independently authored under BFpilot's MIT license.
- **Yoran Heling:** `third_party/yxml` is MIT-licensed and pinned to
  [57497cd](https://github.com/getdnsapi/yxml/commit/57497cdcacb6e5538e6bf6dad0b274896d9b3962).
  Its source and notice are included as separate dependency files.
- **Daniel Stenberg and curl contributors:** FTP, WebDAV and HTTPS
  use [curl 8.23.0](https://github.com/curl/curl/releases/tag/curl-8_23_0).
  libcurl retains the [curl license](https://curl.se/docs/copyright.html).
- **Mbed TLS contributors:** HTTPS in the main payload uses
  [Mbed TLS 3.6.8](https://github.com/Mbed-TLS/mbedtls/releases/tag/mbedtls-3.6.8),
  used under Apache-2.0 (its dual license); see `third_party/mbedtls/LICENSE`.
- **owendswang / [PS5 Web File Manager](https://github.com/owendswang/ps5-web-file-manager/tree/v1.17)** inspired automatic USB detection in Files and Storage.
  BFpilot implements discovery independently and uses Slate for NTFS access.
- **Booskazed** suggested reopening temporary output during sustained exFAT
  writes in [WFM PR #52](https://github.com/owendswang/ps5-web-file-manager/pull/52).
  WFM v1.17 also inspired transfer continuation and informed the multi-selection
  and cancellation behavior of the permissions dialog. BFpilot implements these
  features independently.
- **Chen, Yi-Cyuan** wrote [js-sha256 0.11.1](https://github.com/emn178/js-sha256/tree/v0.11.1).
  The browser loads the original source for partial upload verification.
  See [MIT license](third_party/js-sha256/LICENSE).
- **NMagic / Slate NTFS:** `third_party/slate-ntfs` contains the core of
  [Slate NTFS 0.7.7](https://github.com/NullMagic2/slate-ntfs) (MIT), which
  reads and writes NTFS volumes; see its `SOURCE.md` and `LICENSE`.
- **Mozilla and the curl project:** `third_party/cacert/cacert.pem` is Mozilla's
  root certificate list (MPL-2.0 data) as published at https://curl.se/ca/.
- **ItsBlurf / Payload Manager+:** the GitHub release download in Payloads is
  ported from ItsBlurf's own Payload Manager+ code and licensed here under MIT.
  Payload Manager+'s other parts are GPL code from its upstream project and are
  not included.

## References and acknowledgments

- [WFM v1.16](https://github.com/owendswang/ps5-web-file-manager/releases/tag/v1.16)
  (GPL-3.0) showed that reserving internal SSD space with
  `sceFsBfsExtendFile` speeds up large writes. BFpilot's implementation is
  independently written. The separate WFM 7-Zip Helper is credited above.
  WFM also showed that NTFS
  USB drives can be read through the console's raw `/dev/da` devices.
- [P2JB](https://github.com/matem6/P2JB-Y2JB-Porting) and
  [Relapse](https://github.com/ntfargo/Relapse-Exploit) clear the kernel
  read/write pipe before they end. That pointed to the same need here;
  `src/kernel_guard.c` is independently written from the public FreeBSD 11
  pipe source.
- [Elf Arsenal](https://git.etawen.dev/soniciso/elf-arsenal): recursive upload reference.
- [ps5upload](https://github.com/phantomptr/ps5upload): transfer reference.
- [ps5-payload-dev](https://github.com/ps5-payload-dev) (John Törnblom): the
  PS5 payload SDK and elfldr, plus
  [websrv](https://github.com/ps5-payload-dev/websrv) (GPLv3+) as the
  reference for the HTTP server structure, embedded static assets, browser
  behavior and PKG installation through the system installer.
- [ps5-payload-dev/ftpsrv](https://github.com/ps5-payload-dev/ftpsrv) (GPLv3+):
  payload conventions and the home-screen tile install flow.
- [itsPLK/ps5-pkg-manager](https://github.com/itsPLK/ps5-pkg-manager) (GPLv3):
  HTTP PKG streaming, byte-range serving and PKG metadata/icon handling.
- [itsPLK/ps5-payload-manager](https://github.com/itsPLK/ps5-payload-manager)
  (GPLv3): payload building and launching payloads through the loader.
- [seregonwar/zftpd](https://github.com/seregonwar/zftpd) (MIT): PS5 socket
  buffer tuning for high-throughput transfers.

These projects also informed the design of the 0.5.0 features.

- [itsPLK/ps5-payload-manager](https://github.com/itsPLK/ps5-payload-manager)
  v0.6.6 (GPLv3): payload library, autoload and running-payload management.
- [itsPLK/ps5-payloads-mirror](https://github.com/itsPLK/ps5-payloads-mirror):
  the default payload catalog (`payloads_v2.json`), fetched live.
- [itsPLK/ps5-pkg-manager](https://github.com/itsPLK/ps5-pkg-manager) v1.5.1
  (GPLv3): the Packages view and installed-version comparison.
- [igorwojda/ps5-disk-space-analyzer](https://github.com/igorwojda/ps5-disk-space-analyzer)
  v1.6.2 (GPLv3): Storage's biggest files and folders.
- [leolobato/playden-ps5](https://github.com/leolobato/playden-ps5) v0.13.0
  (GPLv3): uninstalling titles through the system installer.
- [drakmor/fan_target](https://github.com/drakmor/fan_target) (GPLv3) and
  [ItsJokerZz/nexHEN](https://github.com/ItsJokerZz/nexHEN) v1.05 (GPLv3):
  the fan target device interface.
- [strongt1me/ps5-cooling-system-center-pro](https://github.com/strongt1me/ps5-cooling-system-center-pro)
  (GPLv3): the published measurements showing which SoC sensor follows the GPU.
- [owendswang/ps5-web-browser-fullscreen](https://github.com/owendswang/ps5-web-browser-fullscreen)
  (GPLv3): the first public fullscreen browser on the PS5, and that it can be
  done by changing the system menu while it runs. BFpilot does it differently:
  it opens its page through the menu's own link and finds the five numbers it
  changes by the code around them. None of that project's code was read or used.
- [Hermes](https://github.com/facebook/hermes) (MIT, Meta Platforms) and
  [hermes-dec](https://github.com/P1sec/hermes-dec) (AGPLv3, P1 Security):
  used while studying the menu's script on a PC; not part of BFpilot.

These projects are credited as the original public work in areas BFpilot
also implements, following the credits in
[ps5-web-file-manager](https://github.com/owendswang/ps5-web-file-manager).
The credits above distinguish the original references from the components
used in the build.
