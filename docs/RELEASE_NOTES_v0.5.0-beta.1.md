# BFpilot 0.5.0 Beta 1

> **Pre-release.** This is a test version before the final 0.5.0. It is tested on
> firmware 11.60 only. If you prefer a stable version, use
> [0.4.4](https://github.com/ItsBlurf/BFpilot/releases/tag/v0.4.4).

BFpilot now has five sections: **Files, Packages, Payloads, Storage and Settings**.
Files still opens first, and L2/R2 switches between them.

## New since 0.4.9

**Packages**
- Finds PKG files on USB drives, the M.2 drive, `/data/pkg` and folders you choose,
  and shows which are new, updates or already installed.
- **Scan network** also looks at your saved SMB, FTP and WebDAV connections.

**Payloads**
- A payload library with favorites and update checks.
- Downloads from GitHub releases, the ItsPLK payload catalog or your own catalog, over
  HTTPS and checked against the published SHA-256 when there is one.
- A downloaded payload keeps its icon from the catalog. Each GitHub project shows
  its icon too, or its owner's profile picture when the project has none.
- The newest GitHub release shows its files under its name. Older releases, and
  files made only for the PS4 (zftpd ships both), open with one button.
- Autoload once after each console start, with time to cancel.
- A list of running payloads, with stop.

**Storage**
- Free space per drive, the biggest files and folders, and installed games, updates
  and add-ons with uninstall.
- NTFS USB drives can be read and copied from.

**Files**
- FTP and WebDAV connections: browse, upload, download, copy, move, edit text and
  install PKG files.
- NTFS disk images: browse, copy, upload, rename, move and delete inside them.
- Choose **Copy & paste**, **Send to folder** or both for copying and moving.
- Filter the current folder by name, and save shortcuts to network folders.
- The toolbar stays on one line: with a selection its buttons replace the create
  buttons, and what does not fit waits in **More**. Click the count to clear the
  selection.
- The left panel is now called **Shortcuts / Network** (before: Places). It folds to a
  narrow strip on the left, and stays folded on that device.
- An upload asks before it replaces a file.
- Several items are copied, moved or deleted as one job that continues on the PS5
  when the page is closed.

**Settings**
- Choose English (default), German, French or Italian. The choice is saved in
  this browser. File names stay unchanged. Some errors still appear in English.
- Temperatures, and a fan target that BFpilot can set again when a game resets it.
- Turn off Packages, Payloads, Storage or the fan controls. It works at once and
  needs no restart.
- Three text sizes, fullscreen on the PS5, and a notification when a long job ends.
- **GitHub-only DNS**, off by default, for consoles whose DNS is `127.0.0.1`.

## Fixed

- Moves between drives, into NTFS images and into existing folders check the
  original files before removing them. If something changed, check both folders
  before trying again.
- Scans stop on a serious drive error. Cancelling an index rebuild keeps the old
  index. Storage warns you if the list is incomplete.
- The SMB connection form scrolls so you can reach the buttons on a TV.
- Payload updates keep the local name, including numbered copies, and warn about
  failed checks. Autoload rejects duplicate entries and reports what was sent to
  the loader. Only the payload itself can confirm that it started.
- Fullscreen reports when the PS5 menu could not be restored.

- False "no space left" errors on drives with little free space
  ([#21](https://github.com/ItsBlurf/BFpilot/issues/21)).
- Adding several PKG files could time out
  ([#20](https://github.com/ItsBlurf/BFpilot/issues/20)).
- Uploads whose reply was lost are recovered instead of shown as failed.
- Temporary folders no longer stay behind after BFpilot was stopped during a copy.
- RAR extraction reports a failed write instead of continuing.
- BFpilot now gives back its kernel access before it closes. Without this, the
  console could become unstable.
- Messages no longer hide under the controller legend.
- Two downloads or look-ups over HTTPS at the same moment could crash BFpilot. The
  secure connection library is now built with its thread locks.
- After the cursor clicked a toolbar button, a Shortcuts / Network entry or a checkbox, the D-pad
  and Square did nothing in the file list. They now move and select rows again.
- Extracting an archive that is still on an FTP or WebDAV share or in an NTFS image
  now says to copy it to console storage first, as it already did for SMB.
- A payload download that failed at once, for example without internet or DNS,
  showed "Download started" and nothing more. It now shows why it failed. Messages
  in the corner are larger and stay longer, errors longest.

## Changed

- Lower memory use: about 7 MB at rest on firmware 11.60. The 7-Zip helper (11 MB)
  closes 30 seconds after the last extraction.
- Faster copies from FTP and WebDAV.
- System functions that some firmwares lack are now optional.
- The page is also made for the older browsers of earlier firmwares. This is checked
  on a PC only.
- Back in the top folder leaves BFpilot.
- Built with PS5 payload SDK 0.50.

## Coming from 0.4.4

This version also includes everything from the 0.4.9 pre-release: SMB connections,
the built-in archive service with more formats and AES ZIP, extracting several
archives in a row, separate downloads, **Results**, and large-folder copies that
start at once. See the
[changelog](https://github.com/ItsBlurf/BFpilot/blob/v0.5.0-beta.1/CHANGELOG.md).

## Known limitations

- Archives on a network share must be copied to the PS5 before extracting.
- BFpilot does not write to NTFS USB drives.
- A folder merge does not undo files it already replaced when a later one fails.
- A PKG accepted by the PS5 is not installed yet; check the PS5's notifications.

**Please test and report:** these were tested in a simulation on a PC, not yet on a
console: changing the fan target, uninstalling a title and real NTFS USB drives.
Installing from the Packages section and every firmware other than 11.60 also need
more testing.

## Install or update

Send `bfpilot.elf` to your ELF loader on port 9021, then open
`http://<PS5_IP>:5905/`. If BFpilot was already open, reload the page. Your settings
in `/data/BFpilot` are kept. `SHA256SUMS` below lets you check the download.

## Credits

Thanks to [strongt1me](https://github.com/strongt1me) for the translations,
translation tests and SMB dialog changes.
Packages and Payloads were inspired by [ItsPLK](https://github.com/itsPLK), Storage by
[igorwojda](https://github.com/igorwojda/ps5-disk-space-analyzer), the fan controls by
[drakmor](https://github.com/drakmor/fan_target). RAR cancellation was contributed by
[oz5hk](https://github.com/ItsBlurf/BFpilot/pull/15). All authors and licenses:
[NOTICE.md](https://github.com/ItsBlurf/BFpilot/blob/v0.5.0-beta.1/NOTICE.md).

## Support

- [PayPal](https://paypal.me/nblurf)
- Bitcoin (BTC): `1CW8JWSnWc5w7yKhYk7ixAFG487nU5Jrzc`
- USDT (Tron / TRC20): `TRcrCeonXzgyxjR4LGzo4JdfEHYGGqD3gX`
