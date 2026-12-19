# BFpilot 0.5.0

**Tested on PS5 firmware 11.6**

Manage files on your PS5 from the TV, a phone or a computer. This release
adds resumable transfers, support for multiple NTFS drives and
a fix for fullscreen after restarting the PS5.

Download **`bfpilot.elf`** from **Assets** below. It’s the only file you need.
Finish active jobs and exit the previous version before updating.
Your saved settings are kept.

## What’s new since Beta 2

### Resume large transfers

Turn on **Settings → Resume transfers** in your browser. For a single
local file of 64 MiB or more, repeat the copy, cross-drive move or upload.
Use the same browser and destination for uploads.

- **Resume** verifies the saved part before continuing.
- **Cancel** leaves your progress untouched.
- **Start over** discards the saved part and begins again.

Compatible browsers can also resume individual downloads. Folder copies and
network shares are excluded. [Transfer limits and recovery](https://github.com/ItsBlurf/BFpilot/blob/v0.5.0/docs/TRANSFER_RECOVERY.md)

### USB drives

- Browse up to four physical NTFS volumes at once in read-only mode.
  To copy between them, use console storage as an intermediate step.
- BFpilot checks for sustained slowdowns during large exFAT writes.
  The PS5 must mount the drive first.
- Choose **More** at the root of a USB drive to hide Windows system folders.

### Fullscreen and Files

- Fixed a startup issue that could show an unsupported firmware message
  after a restart. If BFpilot cannot recognize the system menu, you can
  keep working in the current window.
- Filenames have more space on narrow screens. Shortcuts start collapsed
  on compact layouts unless you saved a preference.
- Measure folders individually, then choose **Size** to sort them.
  Refreshing the folder clears measurements.
- SMB allows more time for sleeping servers to respond. WebDAV supports
  Digest authentication alongside Basic.

## Coming from an earlier release?

- **Files** and **Settings** are available by default. Open **Settings → Features**
  to enable **Packages**, **Payloads**, **Storage** or **Temperature and fan**.
- Choose English, German, French, Italian or Arabic. Arabic mirrors the layout
  and L2/R2 navigation.
- Keep multipart RAR files together and choose any standard part to begin.
  BFpilot finds the first part automatically.
- Supported NTFS drives appear in **Files** even with Storage off.
  NTFS starts read-only. Back up important data and close other drive tools
  before enabling writes in **Storage → Overview**. You can write to only
  one drive at a time. Close NTFS before unplugging a drive.
- Keep package sources connected until installation finishes. Check PS5
  notifications before retrying an unconfirmed installation.

## Credits and downloads

BFpilot’s own code is MIT licensed. The combined payload includes the PS5 SDK
runtime and is distributed under GPLv3 or later. The source ZIP and third-party
notices are included in **Assets**.

[Credits and licenses](https://github.com/ItsBlurf/BFpilot/blob/v0.5.0/NOTICE.md) ·
[Compatibility notes](https://github.com/ItsBlurf/BFpilot/blob/v0.5.0/docs/COMPATIBILITY_STRATEGY.md)

## Support

- [PayPal](https://paypal.me/nblurf)
- Bitcoin (BTC): `1CW8JWSnWc5w7yKhYk7ixAFG487nU5Jrzc`
- USDT (Tron / TRC20): `TRcrCeonXzgyxjR4LGzo4JdfEHYGGqD3gX`
