# BFpilot 0.5.0 Beta 2

**Pre-release · Tested on PS5 firmware 11.6** · [Changes since Beta 1](https://github.com/ItsBlurf/BFpilot/compare/v0.5.0-beta.1...v0.5.0-beta.2)

Beta 2 finds NTFS drives automatically and lets you start a multipart RAR
extraction by selecting a later part. It also improves package queues, translations
and the Files sidebar.

Download **`bfpilot.elf`** from **Assets** below. It’s the only file you need.
Finish active jobs and exit the previous version before updating.
BFpilot keeps your saved settings.

## What changed since Beta 1

### Files and USB

- Supported NTFS drives appear in **Files** even with Storage off. USB folder
  copies show progress while counting files and skip a second scan.
- On supported network moves, BFpilot checks the destination before deleting
  the original. The text editor checks for changes before saving.

### Writing to NTFS drives

NTFS opens **read-only**. Back up important files and close WFM and any other
tools using the drive. Enable **Storage** in **Settings → Features**, then
choose **Storage → Overview → Enable writing** for the current session.

If the drive fails BFpilot’s checks, leave it read-only and check it on a PC.
Finish transfers, clear the selection in Files and choose **Close NTFS volume**
before disconnecting the drive or opening it in another tool.

### Archives

- Keep all RAR parts in one folder and select any part. BFpilot finds the
  first volume and groups standard sets into one job per archive.
- The new **rars** reader supports encrypted and solid archives, `.cbr`
  comics and RAR self-extractors. BFpilot reads the archive without running the program.
- Automatic and manual 7z extraction now use the same reader, including
  for password-protected and split archives.

On my PS5, a **4.43 GB password-protected RAR** took about **28 seconds**
to extract. I tried starting from parts 2 and 9 of the nine-part set.

### Packages, downloads and controls

- Cancel a PKG scan without it restarting. The queue checks for duplicate
  submissions and keeps showing live progress if it cannot save the status.
- Payload updates reject incomplete downloads and malformed GitHub checksums.
  GitHub-only DNS checks that replies match the requested name.
- More messages and dates follow your language. Arabic paths are easier to
  read, and long labels fit better in the Files sidebar and on phones.
- **Exit** from the PS5 Media tile asks the console to return to Home. If the
  page stays open, press the PS button. Exiting remotely leaves the TV alone.
- Automatic fan control checks whether another tool changed the target before
  applying it again.

Thanks to [strongt1me](https://github.com/strongt1me) for fixing the
[sidebar](https://github.com/ItsBlurf/BFpilot/pull/25), improving
[Exit](https://github.com/ItsBlurf/BFpilot/pull/26) and contributing
[German corrections and translated messages](https://github.com/ItsBlurf/BFpilot/pull/27),
and to [oz5hk](https://github.com/oz5hk) for work on RAR cancellation.

## Coming from 0.4.4?

A fresh install opens **Files** and **Settings**. Enable **Packages**, **Payloads**,
**Storage** and **Temperature and fan** individually in **Settings → Features**.
You can also choose from five languages, adjust text size and switch between
Clipboard and Destination controls.

[Beta 1 features](https://github.com/ItsBlurf/BFpilot/releases/tag/v0.5.0-beta.1) ·
[All changes since 0.4.4](https://github.com/ItsBlurf/BFpilot/compare/v0.4.4...v0.5.0-beta.2)

## Lightweight at idle

With all four features on, BFpilot used **about 9 MB of RAM at idle**
on my PS5. It frees the search index when unused and closes the archive helper
after 30 seconds of inactivity. Active jobs can use more.

I built BFpilot for my own PS5 and often leave it open between jobs.
Even if WFM, PLDMGR, PKGMGR and similar tools use over 50 MB together,
that’s still a small amount on a PS5. Keep the setup that works for you.

## Before you start

- Use a trusted network. BFpilot has no password. Keep port `5905` off the public internet.
- If PS5 DNS is set to `127.0.0.1`, you can still open BFpilot by IP.
  **GitHub-only DNS** lets BFpilot look up supported GitHub and catalog
  addresses when normal DNS fails. It leaves system DNS unchanged.
- Keep the PKG source connected until installation finishes. Check PS5
  notifications and installed content before retrying an unconfirmed submission.
- Copy archives from network shares or NTFS volumes to console storage
  before extracting. A folder merge cannot undo completed replacements.

[Credits and licenses](https://github.com/ItsBlurf/BFpilot/blob/v0.5.0-beta.2/NOTICE.md) ·
[Compatibility notes](https://github.com/ItsBlurf/BFpilot/blob/v0.5.0-beta.2/docs/COMPATIBILITY_STRATEGY.md)

## Support

- [PayPal](https://paypal.me/nblurf)
- Bitcoin (BTC): `1CW8JWSnWc5w7yKhYk7ixAFG487nU5Jrzc`
- USDT (Tron / TRC20): `TRcrCeonXzgyxjR4LGzo4JdfEHYGGqD3gX`
