# BFpilot 0.5.0 Beta 1

**Pre-release · Tested on PS5 firmware 11.6** · [Stable version 0.4.4](https://github.com/ItsBlurf/BFpilot/releases/tag/v0.4.4)

BFpilot opens straight into **Files**. A fresh installation shows just **Files**
and **Settings**. Existing users keep their saved choices.

## First launch

- **Four optional features.** Packages, Payloads, Storage and Temperature and fan
  start off. Turn them on individually in **Settings → Features**. L2/R2 moves
  between visible sections.
- **Clipboard by default.** Choose **Copy** or **Move**, browse to a folder and
  select **Paste Here**. To choose a folder first, select **Destination** under
  **Settings → Copy and move**. **Both** shows both sets of controls.
- **Five languages.** English is the default. Select Deutsch, Français, Italiano
  or العربية in Settings. In Arabic, L2 moves left and R2 moves right across
  the mirrored tabs. The browser remembers your choice. File names stay unchanged.
  Some messages still appear in English.

## What’s new since 0.4.9

### Packages
- Finds PKG files on USB drives, the M.2 drive, `/data/pkg` and folders you choose,
  and shows which are new, updates or already installed.
- **Scan network** also looks at your saved SMB, FTP and WebDAV connections.

### Payloads
- A payload library with favorites and update checks.
- Downloads from GitHub releases, the ItsPLK payload catalog or your own catalog, over
  HTTPS and checked against the published SHA-256 when there is one.
- A downloaded payload keeps its icon from the catalog. Each GitHub project shows
  its icon too, or its owner's profile picture when the project has none.
- The newest GitHub release shows its files under its name. Older releases, and
  files made only for the PS4 (zftpd ships both), open with one button.
- Autoload once after each console start, with time to cancel.
- Review running payloads and stop supported ones.

### Storage
- Free space per drive, the biggest files and folders, and installed games, updates
  and add-ons with uninstall.
- NTFS USB drives can be read and copied from.

### Files
- Browse, transfer and edit files on FTP and WebDAV shares. You can also install
  PKG files from supported shares.
- Browse, copy, upload, rename, move and delete files inside NTFS disk images.
- Filter the current folder by name, and save shortcuts to network folders.
- The toolbar keeps common actions in view and moves the rest to **More**.
  Click the count to clear the selection.
- The **Shortcuts / Network** panel folds away and remembers its state on that device.
- An upload asks before it replaces a file.
- Several items are copied, moved or deleted as one job that continues on the PS5
  when the page is closed.

### Settings
- Temperatures, and a fan target that BFpilot can set again when a game resets it.
- Feature switches take effect immediately.
- Three text sizes, fullscreen on the PS5, and a notification when a long job ends.
- **GitHub-only DNS** is off by default. With PS5 DNS set to `127.0.0.1` and
  no local DNS service running, most website names won’t resolve. Enable this
  option to let BFpilot look up supported GitHub and built-in catalog addresses
  through `1.1.1.1` or `8.8.8.8` when the console lookup fails. Other sites
  still use the console’s DNS. This is not a network filter.

## Lightweight at idle

In my recent PS5 tests, BFpilot showed **9 MB of RAM or less at idle** in
Settings. It frees the search index from memory when it’s no longer in use
and closes the 7-Zip helper 30 seconds after extraction. Active jobs can use more.

I built BFpilot mainly for my own PS5 and decided to share it. I often leave
it open between jobs, so I wanted to keep it light.

If you already use WFM, PLDMGR, PKGMGR or similar payloads, keep the setup
that works for you. Even if those tools use over 50 MB of RAM together,
that’s a small amount on a PS5 and unlikely to affect everyday use.
You can run BFpilot alongside them and enable just the features you need.

## Reliability fixes

- Moves between drives, into NTFS images and into existing folders check the
  original files before removing them. If something changed, check both folders
  before trying again.
- Scans stop on a serious drive error. Cancelling an index rebuild keeps the old
  index. Storage warns you if the list is incomplete.
- The SMB form keeps its buttons visible on a TV. D-pad and Square keep working
  in Files after you click a toolbar button, a shortcut or a checkbox.
- Payload updates keep the local name, including numbered copies, and warn about
  failed checks. Autoload rejects duplicate entries and reports what was sent to
  the loader. A successful send does not confirm that the payload started.
- Fullscreen reports when the PS5 menu could not be restored.
- Small transfers no longer require an extra 256 MiB of free space
  ([#21](https://github.com/ItsBlurf/BFpilot/issues/21)).
- If a package submission times out, BFpilot reports it as unconfirmed and stops
  the queue to avoid a duplicate submission
  ([#20](https://github.com/ItsBlurf/BFpilot/issues/20)).
- BFpilot can recover a lost upload reply and clean up abandoned copy folders.
  RAR extraction stops on write errors.
- Fixed a crash during simultaneous HTTPS requests and improved startup and
  shutdown checks.
- Failed downloads explain what went wrong. Larger notices stay above the
  controller legend and errors stay visible longer.

## Changed

- Faster copies from FTP and WebDAV.
- System functions missing from some firmware versions are optional. Older
  browser compatibility has been checked on a PC only.
- Back in the top folder leaves BFpilot.
- Built with PS5 payload SDK 0.50.

## Coming from 0.4.4

This version also includes everything from the 0.4.9 pre-release: SMB connections,
the built-in archive service with more formats and AES ZIP, extracting several
archives in a row, separate downloads, **Results**, and large-folder copies that
start at once. See the
[changelog](https://github.com/ItsBlurf/BFpilot/blob/v0.5.0-beta.1/CHANGELOG.md).

## Known limitations

- Copy archives from network shares or NTFS images to console storage before extracting.
- BFpilot does not write to NTFS USB drives.
- A folder merge does not undo files it already replaced when a later one fails.
- Check PS5 notifications for installation progress after a PKG is accepted.

**Testing welcome.** Physical NTFS USB drives, package queues, fan control,
uninstalling titles and firmware versions other than 11.6 need more testing.
[Report a problem](https://github.com/ItsBlurf/BFpilot/issues/new/choose) with
your firmware, BFpilot version and steps to reproduce it.

## Install or update

1. Download `bfpilot.elf` from this release. Use `SHA256SUMS` to verify it.
2. Finish active jobs and exit the previous BFpilot. Send the new file to your
   PS5 ELF loader on port `9021`.
3. Open BFpilot under **Media** or reload `http://YOUR_PS5_IP:5905/`.
   Use a trusted local network. BFpilot has no password.

## Credits

Thanks to [strongt1me](https://github.com/strongt1me) for the German, French and Italian
translations, translation tests and SMB dialog improvements.
Packages and Payloads were inspired by [ItsPLK](https://github.com/itsPLK), Storage by
[igorwojda](https://github.com/igorwojda/ps5-disk-space-analyzer), the fan controls by
[drakmor](https://github.com/drakmor/fan_target). RAR cancellation was contributed by
[oz5hk](https://github.com/ItsBlurf/BFpilot/pull/15). All authors and licenses:
[NOTICE.md](https://github.com/ItsBlurf/BFpilot/blob/v0.5.0-beta.1/NOTICE.md).

## Support

- [PayPal](https://paypal.me/nblurf)
- Bitcoin (BTC): `1CW8JWSnWc5w7yKhYk7ixAFG487nU5Jrzc`
- USDT (Tron / TRC20): `TRcrCeonXzgyxjR4LGzo4JdfEHYGGqD3gX`
