# BFpilot 0.5.0

**Tested on PS5 firmware 11.6** · [Changes since 0.4.4](https://github.com/ItsBlurf/BFpilot/compare/v0.4.4...v0.5.0)

BFpilot is a lightweight PS5 file manager. Download `bfpilot.elf` from **Assets** below.
Open BFpilot under **Media** or use a phone or computer on the same local network.
When updating, finish any active jobs and exit the previous version first.

## What’s new since 0.4.4

### Files and USB

- **NTFS drives appear automatically** in Files, even with Storage off.
  Plug in a drive and wait a few seconds, or choose **Refresh**.
- USB folder copies count files as they go and show live progress. A second scan
  no longer competes with the copy for access to the same drive.
- Copy, move or delete several items as one job. Download files individually or
  together as a TAR archive. Check **Results** for recent jobs.
- Connect to SMB, FTP and WebDAV servers. On supported network moves, BFpilot
  verifies the destination before removing the original.
- Extract multiple archives in sequence, including password-protected RAR and
  AES-encrypted ZIP files. The built-in rars reader handles RAR in both
  automatic and manual modes. Select any RAR part with the others in the
  same folder. BFpilot finds the start and counts a standard set as one
  archive when you select several parts. It can also read RAR
  comics and self-extractors without running the program. Large RAR5 and RAR7
  files can use multiple threads. BFpilot adjusts the number of workers to
  the size of the job. Automatic and manual 7z extraction share the same
  decoder and safety checks, including for split archives.
- Browse NTFS disk images and edit text files.

### Writing to NTFS drives

**Open** starts read-only. To write to a supported drive, enable Storage under
**Settings → Features**, then choose **Storage → Overview → Enable writing**.
Back up important files and close WFM and other tools using the drive first.
Keep those tools closed until you finish.

BFpilot checks the volume and its permissions before enabling writes. If it
refuses, leave the drive read-only and check it on a PC. Finish all transfers,
clear any selection in Files and choose **Close NTFS volume** (under **More**
if needed) before disconnecting the drive. Reopening starts read-only again.

### Your setup

- A fresh installation shows **Files** and **Settings**. Turn on the other
  features individually. Existing users keep their settings.
- Choose English, German, French, Italian or Arabic. English is the default.
  Each browser remembers its own language and text size.
- **Clipboard** is the default copy mode. Choose **Destination** to pick a
  folder first, or **Both** to show both controls.
- Switch sections with **L2/R2**, including mirrored navigation in Arabic.
  **R1** opens the highlighted item and **Square** selects it. The D-pad keeps
  working after toolbar clicks.
- Exit from the PS5 Media tile requests the home screen. If the browser stays
  open, press the PS button. Exiting from a phone or computer leaves the TV alone.

### Four optional features

- **Packages** finds PKGs on the console, USB drives and saved network shares.
  Cancel scans and check the queue in Results. Overlapping requests have extra
  protection against duplicate submissions.
- **Payloads** adds favorites, autoload, running payloads, update checks and
  GitHub and catalog downloads. BFpilot verifies published SHA-256 hashes when
  available and rejects incomplete responses.
- **Storage** shows free space, installed titles and the largest indexed files
  and folders. Incomplete or outdated results carry a warning.
- **Temperature and fan** shows temperatures and fan speed. Fan control is
  optional and checks for changes made by other tools.

## Lightweight at idle

With all four features enabled, BFpilot used **about 9–10 MB at idle** on my PS5.
It releases the search index from memory and closes the 7-Zip helper after
extraction. Active jobs can use more.

I built BFpilot for my own PS5 and decided to share it. Even if WFM, PLDMGR,
PKGMGR and similar tools use over 50 MB together, that’s a small amount on a
PS5 and unlikely to affect everyday use. Keep the setup that works for you.

Close WFM and any other tools using the same NTFS drive before enabling writes.

## Before you start

- Use a trusted local network. BFpilot has no password. Keep port `5905` off
  the public internet.
- PS5 DNS set to `127.0.0.1` asks a local service such as nanoDNS to resolve
  names. BFpilot remains accessible by IP. The optional **GitHub-only DNS**
  fallback covers supported GitHub and built-in catalog hosts. It leaves the
  console’s DNS settings unchanged.
- Check PS5 notifications for installation progress. Keep the source connected
  until installation finishes. Check any unconfirmed submission before retrying.
- A folder merge cannot undo completed replacements. Copy archives from
  network shares or NTFS volumes to console storage before extracting.

Thanks to [strongt1me](https://github.com/strongt1me) for the translation,
sidebar and Exit improvements and [oz5hk](https://github.com/oz5hk) for
RAR cancellation work. See [credits and licenses](https://github.com/ItsBlurf/BFpilot/blob/v0.5.0/NOTICE.md)
and [compatibility notes](https://github.com/ItsBlurf/BFpilot/blob/v0.5.0/docs/COMPATIBILITY_STRATEGY.md).

## Support

- [PayPal](https://paypal.me/nblurf)
- Bitcoin (BTC): `1CW8JWSnWc5w7yKhYk7ixAFG487nU5Jrzc`
- USDT (Tron / TRC20): `TRcrCeonXzgyxjR4LGzo4JdfEHYGGqD3gX`
