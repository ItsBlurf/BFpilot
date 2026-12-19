# Transfer recovery

**Settings → Resume transfers** is off by default. Turn it on in the
browser you use for transfers. The setting belongs to that browser.

## What can continue

| Operation | How to continue |
| --- | --- |
| Single local file copy or cross-drive move, 64 MiB or larger | Repeat the same operation with the same source and destination. BFpilot checks the entire saved part, then checks the completed copy before publishing it. |
| Browser upload of a file of at least 64 MiB | Select the same file again in the same browser, folder and origin. BFpilot offers to resume a saved interruption or start over. |
| Browser download of one local file of at least 64 MiB | Use the browser’s download manager. A browser that supports byte ranges can continue with a matching file validator. |

These controls apply to console storage under `/data` and mounted USB or
extended storage. The PS5 browser does not use the browser download manager
path. Network connections, NTFS volumes opened by BFpilot, combined TAR
downloads, folder copies and queued multi-item copy jobs use their normal
transfer paths. A same-drive move usually needs only a rename.

## What to expect

- Verification can take time even when very little is left to transfer.
  Leave the source unchanged. A mismatched saved part must be restarted.
- Upload recovery needs the original browser record, the server receipt and
  the temporary file. BFpilot keeps the latest 128 upload receipts. A new
  file with the same name is checked against the entire saved prefix using
  SHA-256 before a resume. Choose **Resume** to continue, **Cancel** to keep
  your progress for later or **Start over** to discard it and begin again.
- BFpilot can keep partial data in private staging on the destination.
  Turning recovery off does not reclaim space. Finish the original transfer
  or start it over to remove its saved part. After a power loss or receipt
  expiry a partial file may need manual review. Never remove active staging.
- If the connection drops just as an upload finishes, check Results and
  the destination before retrying. A lost reply does not prove a failed write.
- Use only trusted networks. Browser storage holds the last partial transfer
  identifiers and paths. Clearing it can prevent automatic recovery.

See [staging and cleanup](PRIVATE_STAGING.md).
