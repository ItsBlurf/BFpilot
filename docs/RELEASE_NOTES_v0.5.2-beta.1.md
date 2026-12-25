# BFpilot 0.5.2 Beta 1

**Pre-release · Tested on a PC only, not on a PS5** · [Changes since 0.5.1](https://github.com/ItsBlurf/BFpilot/compare/v0.5.1...v0.5.2-beta.1)

This beta adds startup support for newer PS5 firmware and fixes problems with
moves, archives, packages and network logins.

I don't have access to my PS5 right now, so I haven't run this version on a
console. If you need something proven, stay on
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

### Files and moves

- When you move files to another drive and that drive reports an error, is
  disconnected or is full at the last step, BFpilot now keeps the original and tells you.
- **Up** always opens the parent folder. **Refresh** reloads the open folder,
  even if you typed another path.
- Large folders sort much faster.
- The delete prompt names the items you selected.

### Archives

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

### Network

- Uploading small files to a WebDAV server with a user name and password works.
- A wrong SMB password now says so instead of blaming the address.
- Uploads to network drives wait longer for slow connections.

### Security

- Web pages can no longer slip a command to BFpilot through a refused request,
  or by pointing their own name at your console.
- In a browser, open BFpilot by its **IP address**. Local names such as `ps5` or `ps5.lan`
  also work. Other names, including `.fritz.box`, now show a message asking for the IP address.

## Tested and not tested

The full set of PC tests passed: the server, archives, moves with simulated drive
errors, network logins and the page in a real browser.

Not tested: this version on any PS5. **strongt1me** uses similar versions of these fixes
in their own build on firmware 13. Please check these first and report what you see:

- BFpilot starts and its Media tile opens
- installing a PKG, then restarting the console normally
- extracting an archive and moving a folder to a USB drive

Keep backups of important files.

## Thanks

- [strongt1me](https://github.com/strongt1me) wrote most of this update: the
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

## Before you start

- Use a trusted network. BFpilot has no password. Keep port `5905` off the public internet.
- Keep the PKG source connected until installation finishes. Check PS5
  notifications and installed content before retrying an unconfirmed submission.
- To go back, exit BFpilot and load 0.5.1 again. Your settings stay.

[Credits and licenses](https://github.com/ItsBlurf/BFpilot/blob/v0.5.2-beta.1/NOTICE.md) ·
[Compatibility notes](https://github.com/ItsBlurf/BFpilot/blob/v0.5.2-beta.1/docs/COMPATIBILITY_STRATEGY.md) ·
[Full changelog](https://github.com/ItsBlurf/BFpilot/blob/v0.5.2-beta.1/CHANGELOG.md)
