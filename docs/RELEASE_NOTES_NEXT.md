# BFpilot maintenance update

## Permissions

Select a folder in **Files** and choose **More → Change Permissions**. Enter a value
such as `755` or `777`, or use the checkboxes. To include the contents,
check **Apply recursively to all subdirectories & files** before applying.

This applies the same mode to files and folders, even if the parent already
has that mode. Use only the access you need. Removing folder access can
make the contents inaccessible. Symbolic links are skipped and the operation
stops at a different filesystem. Cancelling stops further work. Changes
already made remain in place.

## Other fixes

A restarted transfer can resume again after another interruption. Uploads
check for local changes before replacing a file. The editor, search, copy
settings and log viewer handle delayed responses more reliably.

[Full changelog](../CHANGELOG.md)
