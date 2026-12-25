# Installation and compatibility

BFpilot ships as one `bfpilot.elf`. The file manager, archive service, package
services and Media-tile registration are included in it.

## Firmware

The PS5 payload SDK looks up fixed kernel addresses for each firmware when a
payload starts. On a version it does not know, BFpilot ends before it opens
its page. 0.5.1 knows versions up to 14.22. Since 0.5.2 Beta 1, 14.23, 14.40 and
14.42 are included. Your ELF loader needs to support the same firmware.

## Media tile

The tile uses ID `BFPL00001`, category `65536` (Media), and opens
`http://127.0.0.1:5905/`. BFpilot starts its HTTP server before checking the tile,
so registration errors do not prevent access to the file manager.

Tile assets are checked against the included files. Registration is skipped only
when the files match and an earlier registration succeeded. BFpilot uses the
TitleDir function when available and falls back to `sceAppInstUtilAppInstallAll`
when that function cannot be resolved.

### Fullscreen on the TV

BFpilot checks the loaded PS5 menu when opening fullscreen. The same firmware
can load the menu differently after a restart. If BFpilot cannot identify the
layout safely, keep using the normal window. Try the fullscreen button once
the Home screen has finished loading. The saved preference stays unchanged.

## Package installation

Packages are validated again before submission. Supported headers include
standard `7F CNT` and PS5-native fake-package `7F FIH`. Sony reads FIH metadata;
BFpilot reports the content ID returned by the installer. NPXS system packages
are rejected. Internal `/data/...` paths are mapped to `/user/data/...` for
AppInst; other absolute local paths are passed through.

Package submission runs in a separate process, started through the existing ELF
loader when needed. Sony associates AppInst with the process's identity during
initialization, so the worker sets that identity first. Firmware 11 and newer
use SYSTEM; older or unknown versions use ShellCore. Firmware identification
uses the SDK query first, with the kernel version as a fallback. The PlayGo structure is
9,984 bytes. These details are defined in `src/appinst_pkg_abi.h` and the package
worker source.

The worker accepts commands on loopback port 9041. Initialization waits up to
10 seconds in the worker and 15 seconds for direct tile registration. A known
failed or outdated BFpilot worker can be stopped before its replacement starts;
an unknown service on that port is left alone.

The tile-registration code temporarily changes process credentials and checks
their restoration afterward. The separate package worker avoids changing the
file manager's credentials. Missing loader or kernel support produces an error
instead of continuing with guessed offsets.

## Network package sources

Packages on SMB, FTP and WebDAV servers and inside NTFS images are served to Sony through an included local HTTP service. It reads
requested ranges from the server without copying the whole package to the PS5.
It checks that the source has not changed and keeps running across an ordinary
BFpilot exit or reload. Unused sources expire after 24 hours without activity.

Keep the server and source available until installation finishes. A rejected
submission releases its source; an unconfirmed response keeps the source because
Sony may already have accepted it. Check PS5 notifications and installed content
before retrying. Queue acceptance is separate from installation completion.

## Testing

0.5.1 was tested on firmware 11.60. 0.5.2 Beta 1 was tested on a PC only and has not
run on a PS5 yet, including firmware 14.23, 14.40 and 14.42. The page is also checked on a PC in current Chrome and in
a WebKit version from 2020, close to the browser of older firmwares. System functions
that some firmwares lack are optional: BFpilot starts without them and leaves out
what needs them, such as fast file reservation or temperatures.

## USB drives

The selected NTFS volume and up to three recently opened physical volumes
can be read in the same session. Each uses its own identity. A drive switch
is refused during a pinned operation. The oldest inactive volume is dropped
when the next one needs its slot. Enabling writes, closing NTFS or selecting
a disk image releases the extra readers. Use console storage as an intermediate
step between NTFS drives. Direct NTFS-to-NTFS moves are unavailable.

On mounted exFAT USB drives, large sequential copies and uploads monitor
write times. If two consecutive windows slow down substantially, BFpilot
can reopen its temporary output after checking the file, volume, size and
position. If the filesystem cannot be identified, normal writes continue.
Physical speed varies by firmware, drive and enclosure.

BFpilot lists exFAT volumes that the PS5 mounts. If the system does not mount
a drive, BFpilot cannot display it through the exFAT path. Host tests covered
17 allocation unit sizes from 512 bytes to 32 MiB using Linux exFAT images.
The PS5 filesystem driver may accept a different range.

NTFS discovery checks the disk and, where needed, the partition exposed by
the console. Opening a drive is read-only. **Storage → Overview → Enable writing**
opens a separate write session for the selected volume. The drive must pass
checks for identity, supported geometry, folder permissions, a clean journal
and flush support. Other applications can retain old filesystem data in memory.
Close WFM and any other tools accessing the disk for the entire session.
Use **Close NTFS volume** before switching tools or disconnecting the drive.

On PS5 firmware 11.6, a 500 GB NTFS USB drive passed folder creation, uploads,
rename, readback after reopening, folder copy to console storage and deletion.
PC tests covered GPT and MBR disks with 512-byte and 4096-byte sectors.
Keep a backup. A successful test on one drive cannot establish compatibility
with every enclosure, formatting tool or power-loss scenario.

## Known limitations

- Archives on a network share or NTFS volume cannot be extracted in place. Copy them to the PS5
  first.
- Locked BitLocker volumes cannot be opened. Unsupported NTFS layouts may
  remain read-only. Use read-only mode for packages and keep the drive attached
  until installation finishes.
- A folder merge replaces files individually. An error does not undo replacements
  that already finished. See [temporary files and recovery](PRIVATE_STAGING.md).
- An extraction batch accepts up to 2,048 local archive files.
- PKG queue acceptance reports submission to Sony, not completed installation.

## Files on the PS5

Settings, logs, the index and recovery data are under `/data/BFpilot`. Temporary
output stays on the destination filesystem, including USB/ext drives when used.
Media-tile assets are under `/user/app/BFPL00001`.
