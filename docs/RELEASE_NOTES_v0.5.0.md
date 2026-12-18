# BFpilot 0.5.0

**Stable · Tested on PS5 firmware 11.6** · [Changes since 0.4.4](https://github.com/ItsBlurf/BFpilot/compare/v0.4.4...v0.5.0)

Download **`bfpilot.elf`** from **Assets** below. It’s the only file you need.
Finish active jobs and exit the previous version before updating.
BFpilot keeps your saved settings.

**Coming from Beta 1?** Files now detects NTFS drives automatically.
You can enable writing for one session and start a RAR extraction from a
later part. This release also improves PKG queues, translations and Exit on PS5.

## What’s new since 0.4.4

### Files and USB

- Copy, move or delete several items as one job. Download a selection as a
  TAR archive and check **Results** for recent jobs.
- Connect to **SMB, FTP and WebDAV** servers. On supported network moves,
  BFpilot checks the destination before removing the original.
- Browse NTFS disk images and supported NTFS USB drives. Drives appear in
  **Files** automatically, even with Storage off.
- USB folder copies show progress as files are counted, avoiding a second scan.

### Archives

- Keep all RAR parts in one folder and select any part. BFpilot finds the
  first volume and groups standard sets into one job per archive.
- The new **rars** reader supports encrypted and solid archives, `.cbr`
  comics and RAR self-extractors. BFpilot reads the archive without running the program.
- Extract several archives in sequence, including AES-encrypted ZIP files
  and split 7z archives.

On my PS5, a **4.43 GB password-protected RAR** took about **28 seconds**
to extract. I tried starting from parts 2 and 9 of the nine-part set.

### Writing to NTFS drives

NTFS opens **read-only**. Back up important files and close WFM and any other
tools using the drive. Enable **Storage** in **Settings → Features**, then
choose **Storage → Overview → Enable writing** for the current session.

If the drive fails BFpilot’s checks, leave it read-only and check it on a PC.
Finish transfers, clear the selection in Files and choose **Close NTFS volume**
before disconnecting the drive or opening it in another tool.

### Your setup

- New installations show **Files** and **Settings**. Enable the other
  features individually under **Settings → Features**.
- Choose English, German, French, Italian or Arabic. English is the default.
  Adjust text size and fullscreen in Settings.
- **Clipboard** is the default copy mode. Choose **Destination** to select a
  folder first or **Both** to show both sets of controls.
- Switch sections with **L2/R2**, mirrored in Arabic. **R1** opens an item
  and **Square** selects it. The D-pad keeps working after toolbar clicks.
- **Exit** from the PS5 Media tile requests the Home screen. If the browser
  stays open, press the PS button. Exiting remotely leaves the TV alone.

### Four optional features

- **Packages** scans for PKGs, compares installed versions and lets you
  cancel a scan. The queue checks for duplicate submissions.
- **Payloads** adds favorites, updates, autoload, running payloads and
  downloads from GitHub and the built-in catalog.
- **Storage** shows free space, installed games and apps, and the largest
  indexed files and folders. Warnings flag incomplete or outdated results.
- **Temperature and fan** shows temperatures and fan speed. Changing the
  fan target is a separate choice.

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

Thanks to [strongt1me](https://github.com/strongt1me) for translations, sidebar
and Exit improvements, and [oz5hk](https://github.com/oz5hk) for RAR cancellation work.

[Credits and licenses](https://github.com/ItsBlurf/BFpilot/blob/v0.5.0/NOTICE.md) ·
[Compatibility notes](https://github.com/ItsBlurf/BFpilot/blob/v0.5.0/docs/COMPATIBILITY_STRATEGY.md)

## Support

- [PayPal](https://paypal.me/nblurf)
- Bitcoin (BTC): `1CW8JWSnWc5w7yKhYk7ixAFG487nU5Jrzc`
- USDT (Tron / TRC20): `TRcrCeonXzgyxjR4LGzo4JdfEHYGGqD3gX`
