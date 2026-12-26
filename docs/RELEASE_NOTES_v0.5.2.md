# BFpilot 0.5.2

**Tested on PS5 firmware 11.6** · [Changes since 0.5.1](https://github.com/ItsBlurf/BFpilot/compare/v0.5.1...v0.5.2)

This update installs packages straight from your network and NTFS drives, protects your files in
several rare situations, adds startup support for newer PS5 firmware and updates
the archive and SMB libraries with important security fixes.

Download **`bfpilot.elf`** from **Assets** below. It's the only file you need.
Finish active jobs and exit the previous version before updating.
BFpilot keeps your saved settings.

## Newer firmware

BFpilot 0.5.1 cannot start on firmware **14.23, 14.40 and 14.42**. 0.5.2 is built
with a newer PS5 payload SDK that knows these versions. You still need a
working jailbreak with an ELF loader made for your exact firmware. The published
elfldr 0.28 does not include these three versions, so use the loader of your jailbreak.

On a PC, I ran the first startup steps of the finished file for versions from 1.00 to 14.42.
It recognizes all of them and gets past the point where 0.5.1 stops, which is what a
[user on 14.42](https://github.com/BreadJS/elnino/issues/74) saw. This does not test the features after startup.
Nobody has confirmed 0.5.2 on a real 14.x console yet. If you try it, please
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
- Saved connections, the list of drives and NTFS writing keep working after a
  recursive `777` on the data folder.
- Fixed a case where a damaged NTFS drive ended BFpilot.
- Opening a network connection that was removed can no longer disturb another running file job.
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

- **Install straight from SMB, FTP, WebDAV and NTFS USB drives.** PS5 packages
  there were always rejected before. After an install from an NTFS drive, writing to
  that drive stays off for 24 hours because the PS5 may still read it.
  If a network install fails right after updating, restart the PS5 once.
- A damaged install queue no longer blocks every later installation. BFpilot
  sets the old one aside and starts a new one. If an installation was running,
  check the PS5 notifications before installing the same package again.
- Packages keep working after a recursive `777` on `/data` or `/data/BFpilot`.
- The package helper no longer changes system folder settings that are already right.
- If the PS5 is still busy with an earlier package, BFpilot now says so and what to do.

### Network

- Updated libsmb2 to **6.3**, which fixes crashes caused by damaged server replies.
- BFpilot no longer ends when an SMB server disappears during the last step of a copy.
- If a WebDAV or FTP server leaves items out of a folder list, copying or moving that
  folder is refused. Before, a move could delete items that were never copied.
- Long file names and names that BFpilot cannot use no longer hide a whole folder.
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
24 archive types, damaged archives, SMB, FTP and WebDAV, installing packages from the
console, the network and an NTFS USB drive, writing to that drive, a queue of five
packages, payloads, settings and fullscreen on the TV. A 25-minute run of random
file operations, checked as it went, lost nothing and used no extra memory.

On a PC, more than 240,000 random file operations with sudden kills, full drives and
simulated disk errors ran without losing a file.

Not tested on a console yet: firmware 14.23, 14.40 and 14.42, exFAT USB drives with
this version, and switching the PS5 off during an extraction (only simulated on a PC).
If you use one of these firmwares, please report whether BFpilot starts. Keep backups of important files.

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
- [fernandesyuri33](https://github.com/fernandesyuri33) described how some
  [SDK functions hide errors](https://github.com/ps5-payload-dev/sdk/issues/97), which led to a fix here.
- **Igor Pavlov** for [7-Zip](https://www.7-zip.org/), and **Ronnie Sahlberg** and contributors
  for [libsmb2](https://github.com/sahlberg/libsmb2).

## Before you start

- Use a trusted network. BFpilot has no password. Keep port `5905` off the public internet.
- Keep the PKG source connected until installation finishes. Check PS5
  notifications and installed content before retrying an unconfirmed submission.
- To go back, exit BFpilot and load 0.5.1 again. Your settings stay.

[Credits and licenses](https://github.com/ItsBlurf/BFpilot/blob/v0.5.2/NOTICE.md) ·
[Compatibility notes](https://github.com/ItsBlurf/BFpilot/blob/v0.5.2/docs/COMPATIBILITY_STRATEGY.md) ·
[Full changelog](https://github.com/ItsBlurf/BFpilot/blob/v0.5.2/CHANGELOG.md)
