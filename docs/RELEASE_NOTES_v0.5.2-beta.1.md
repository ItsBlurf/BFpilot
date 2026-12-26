# BFpilot 0.5.2 Beta 1

**Pre-release · Tested on PS5 firmware 11.6** · [Changes since 0.5.1](https://github.com/ItsBlurf/BFpilot/compare/v0.5.1...v0.5.2-beta.1)

This beta adds startup support for newer PS5 firmware, protects your files in
several rare situations and updates the archive and SMB libraries with their
latest security fixes. If you prefer a stable release, stay on
[0.5.1](https://github.com/ItsBlurf/BFpilot/releases/tag/v0.5.1).

Download **`bfpilot.elf`** from **Assets** below. It's the only file you need.
Finish active jobs and exit the previous version before updating.
BFpilot keeps your saved settings.

## Newer firmware

BFpilot 0.5.1 cannot start on firmware **14.23, 14.40 and 14.42**. This beta is built
with a newer PS5 payload SDK that knows these versions. You still need a
working jailbreak and ELF loader for your firmware.

Nobody has confirmed it on these versions yet. If you try it, please
[tell me](https://github.com/ItsBlurf/BFpilot/issues/new/choose) your firmware and whether BFpilot starts.

## What changed since 0.5.1

### Protecting your files

- **USB drive not connected:** BFpilot refuses to copy, move, upload or extract to it.
  Before, the files went to the console's memory and were lost at power off.
- **Moves:** if the destination drive reports an error, is unplugged or is full at the
  last step, the original stays and BFpilot tells you. This includes moves from SMB.
- **Deleting a whole drive** from the list is refused. Open the drive to choose what to delete.
- **Console switched off during an extraction:** file jobs work again after the restart.
  Before, BFpilot could stay busy until its records were removed by hand.
- A damaged upload record no longer blocks every upload, and leftovers of an
  interrupted copy are cleaned up after a restart.
- Moving a folder onto itself through `/data` and `/user/data` is refused.

### Files

- **Up** always opens the parent folder. **Refresh** reloads the open folder,
  even if you typed another path.
- Large folders sort much faster.
- The delete prompt names the items you selected.
- Long file names in Japanese, Arabic and other scripts download complete.
- Clearer messages when a name differs only in upper and lower case, or a folder has too many items to move at once.

### Archives

- Updated from 7-Zip 26.03 to **26.06**, which fixes
  [CVE-2026-125742](https://www.vulncheck.com/advisories/7-zip-before-26.06-heap-out-of-bounds-write-via-lzx-decoder-in-cab-extraction) in CAB files and other problems.
  RAR files still use rars.
- A `.tar.gz` or `.tgz` that was renamed after it was made now extracts. So do `.Z` and `.taz`.
- BFpilot looks inside the file instead of trusting its name. A ZIP saved
  as `.cbr` or a 7z named `.rar` now extracts.
- Damaged archives that were reported as extracted now show an error.
- Clear messages when a RAR part is missing or the drive is too full.
- Long extractions that are quiet for more than two minutes are no longer given up.

### Packages

- A damaged install queue no longer blocks every later installation. BFpilot
  sets the old one aside and starts a new one. If an installation was running,
  check the PS5 notifications before installing the same package again.
- Packages keep working after a recursive `777` on `/data` or `/data/BFpilot`.
- The package helper no longer changes system folder settings that are already right.
- If the PS5 is still busy with an earlier package, BFpilot now says so and what to do.

### Network

- Updated libsmb2 to **6.3**, which fixes crashes caused by damaged server replies.
- Uploading small files to a WebDAV server with a user name and password works.
- A wrong SMB password now says so instead of blaming the address.
- Uploads to network drives wait longer for slow connections.
- BFpilot keeps running when the PC that sent it goes to sleep.

### Security

- Web pages can no longer slip a command to BFpilot through a refused request,
  or by pointing their own name at your console.
- In a browser, open BFpilot by its **IP address**. Local names such as `ps5` or `ps5.lan`
  also work. Other names, including `.fritz.box`, now show a message asking for the IP address.

## Tested and not tested

On my PS5 with firmware 11.6 I tested uploads, resume, copies, moves, permissions,
24 archive types, damaged archives, SMB, FTP and WebDAV, payloads, settings and
fullscreen on the TV. The full set of PC tests passed too, including simulated drive
errors and thousands of damaged archives.

Not tested on a console yet:

- firmware 14.23, 14.40 and 14.42
- installing a PKG with this version
- moving files to a real USB drive, and unplugging one during a job
- switching the console off during an extraction

If you try one of these, please report what you see. Keep backups of important files.

## Thanks

- [strongt1me](https://github.com/strongt1me) wrote a large part of this update: the
  [package helper](https://github.com/ItsBlurf/BFpilot/pull/28),
  [long and damaged archives](https://github.com/ItsBlurf/BFpilot/pull/29),
  [Files navigation](https://github.com/ItsBlurf/BFpilot/pull/30),
  [request security](https://github.com/ItsBlurf/BFpilot/pull/31),
  [archive detection](https://github.com/ItsBlurf/BFpilot/pull/32) and
  [network logins](https://github.com/ItsBlurf/BFpilot/pull/33).
- [eymenhuda](https://github.com/eymenhuda) brought
  [firmware 14.42 support](https://github.com/ItsBlurf/BFpilot/pull/34) to BFpilot.
- **Echo Stretch** added 14.23, 14.40 and 14.42 to the
  [PS5 payload SDK](https://github.com/ps5-payload-dev/sdk) by **John Törnblom** and contributors.
- **Igor Pavlov** for [7-Zip](https://www.7-zip.org/), and **Ronnie Sahlberg** and contributors
  for [libsmb2](https://github.com/sahlberg/libsmb2).

## Before you start

- Use a trusted network. BFpilot has no password. Keep port `5905` off the public internet.
- Keep the PKG source connected until installation finishes. Check PS5
  notifications and installed content before retrying an unconfirmed submission.
- To go back, exit BFpilot and load 0.5.1 again. Your settings stay.

[Credits and licenses](https://github.com/ItsBlurf/BFpilot/blob/v0.5.2-beta.1/NOTICE.md) ·
[Compatibility notes](https://github.com/ItsBlurf/BFpilot/blob/v0.5.2-beta.1/docs/COMPATIBILITY_STRATEGY.md) ·
[Full changelog](https://github.com/ItsBlurf/BFpilot/blob/v0.5.2-beta.1/CHANGELOG.md)
