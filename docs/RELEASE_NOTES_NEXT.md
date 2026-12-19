# BFpilot update after 0.5.0 Beta 2

## Large transfers and USB drives

- Turn on **Settings → Resume transfers** in the browser you use. For a
  single local file of 64 MiB or more, repeat the copy, cross-drive move
  or upload to continue it. Eligible downloads use your browser’s download
  manager. Verification takes time, and partial files use disk space.
- Browse up to four physical NTFS volumes in read-only mode. The most
  recently selected drive is the one available for package installation.
  Enabling writes or opening an image releases the extra readers.
- On large exFAT transfers BFpilot watches for sustained slowdowns. If a
  slowdown occurs, it checks the temporary file before continuing the write.
- Use **More** on a USB drive to hide or show Windows system folders.

## Fullscreen after startup

BFpilot checks for gaps, separate menu regions and duplicate matches
when opening fullscreen after a restart. If BFpilot cannot recognize the menu,
you can keep using the current window. Your saved setting stays the same.

## Files and network connections

- The fullscreen button stays visible on narrow PS5 windows with larger text.
- On compact screens, Shortcuts / Network starts collapsed if you have
  not saved a preference. Select its heading to open it.
- Select folders one at a time to measure them, then choose Size to sort.
  Refresh the directory to discard previous measurements.
- SMB allows more time to connect to a sleeping server. WebDAV supports
  Basic and Digest authentication over HTTP.
