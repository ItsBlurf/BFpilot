# BFpilot 0.5.0 Beta 2

Tested on PS5 firmware 11.6. With all four features enabled, Settings showed
9.1 MB of RAM at idle after a file transfer. Memory use varies with the task.

## What changed since Beta 1

Thanks to [strongt1me](https://github.com/strongt1me) for fixing the
[sidebar](https://github.com/ItsBlurf/BFpilot/pull/25), improving
[Exit](https://github.com/ItsBlurf/BFpilot/pull/26) and contributing
[German corrections and translated messages](https://github.com/ItsBlurf/BFpilot/pull/27).

### Using BFpilot

- Long labels stay inside the Files sidebar. The header fits better on small
  phones, even with extra large text.
- More progress messages, errors and confirmations follow your language.
  Dates use the selected language and Arabic keeps file paths readable.
  English is still the default. Each browser remembers its own choice.
- When you exit from the PS5 itself, BFpilot asks the console to return to the
  home screen. If the page stays open, press the PS button. On a phone or
  computer, you can close the tab after BFpilot confirms it has stopped.
  If the connection drops before confirmation, BFpilot tells you.
- You can cancel a package scan. The list stays stopped until you ask for a
  new scan.

### Files and downloads

- When moving files over the network, BFpilot checks more destinations before
  deleting the originals. If it cannot verify the copy, it keeps the source.
  Reading files back can take longer on large moves.
- The text editor checks the original again just before saving. Search avoids
  following symbolic links when opening its index and activity log.
- Payload updates reject incomplete responses and malformed GitHub checksums.
  Simultaneous refreshes can no longer write the same cache file at once.
- Automatic fan control checks the current target again before writing, so it
  can back off if another tool has changed it.

For setup and the list of optional features, see the
[Beta 1 notes](RELEASE_NOTES_v0.5.0-beta.1.md).
