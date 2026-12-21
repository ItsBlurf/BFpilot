# BFpilot 0.5.1

**Tested on PS5 firmware 11.6**

This update fixes recursive permissions and protects your files when two devices use BFpilot at the same time.

## Permissions

Select a folder in **Files** and choose **More → Change Permissions**. Enter a value
such as `755` or `777`, or use the checkboxes. To include the contents,
check **Apply recursively to all subdirectories & files** before applying.

This applies the same mode to files and folders, even if the parent already
has that mode. Use only the access you need. Removing folder access can
make the contents inaccessible. Symbolic links are skipped and the operation
stops at a different filesystem. Cancelling stops further work. Changes
already made remain in place.

BFpilot can start again if a recursive permission change made its private
startup lock readable by everyone. It also sets aside an exposed archive
queue so old jobs won’t run again. If the upload history was exposed,
BFpilot keeps it separately and starts a fresh history. Check the destination
before retrying an interrupted upload or extraction.

## File safety

Search shows current permissions. Changing one checkbox keeps the other
permission bits. BFpilot checks that local selections still match before
acting, and handles a folder and its selected children once.

If two selected items have the same name, transfer them separately.
BFpilot stops before moving either one. If a local file changes while the
overwrite prompt is open, review it again before replacing it.

Folder merges warn about matching files. Local moves check the destination
before removing originals. Queued uploads recheck approved replacements,
and **Start over** keeps recovery available after another interruption.

## Everyday fixes

Skipped moves stay on the clipboard. A second transfer can no longer make
a cancelled one look successful. The editor keeps drafts in focus, and
payload actions wait for the right list to load or save.

[Full changelog](https://github.com/ItsBlurf/BFpilot/blob/v0.5.1/CHANGELOG.md)
