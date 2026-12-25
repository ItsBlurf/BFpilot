# Network connections

Open **Network Connections** in Files to save SMB2/3, FTP and WebDAV servers. Saved
connections appear under **Network** (`/smb`) and can be browsed, copied from and
copied to like local folders. Plain FTP and HTTP WebDAV are not encrypted; use them
on a network you trust.

PKG files on a server can be installed without copying them first. Keep the server
and the file available until the PS5 finishes installing. Archives have to be copied
to the PS5 before extracting.

When a server's reply is lost, open **Results** to see the source, destination or
temporary path before you try again.

In a browser, open BFpilot by its IP address or a local name such as `ps5` or
`ps5.lan`. Other names are refused so that a website cannot reach the console through its own name.

## FTP

- Servers need MLSD or a compatible LIST listing.
- **Upload Files**, **Upload Folder** and **Copy** send data to a temporary folder
  on the server first and then publish the name you chose. The server decides
  whether it can replace an existing file.
- Copying a folder needs a Unix-style listing and an unused destination name.
- **Move** works within one FTP connection, and from local storage, SMB or WebDAV
  into FTP. Every copied file is read back and checked before the source is removed.
- Deleting a folder needs a Unix-style `LIST -a` listing. BFpilot checks the whole
  folder first and stops at links and special files. A cancel or server error can
  leave part of the folder; refresh to see what remains.
- FTP has no version check. Another program can still change a file between
  BFpilot's last check and the rename, also when saving edited text.

## WebDAV

BFpilot supports Basic and Digest authentication over HTTP. Both leave the
file contents unencrypted. Use a trusted network.

- Files with a strong ETag can be edited and moved safely: BFpilot removes or
  replaces exactly the version it read.
- Moving a file to local storage first writes the complete copy next to the
  destination, checks it, and only then removes it from the server.

## SMB

The initial share connection allows 30 seconds for sleeping drives.

- SMB2 and SMB3 are supported. SMB1 is not.
- Folder shortcuts on a share can be saved and managed while the server is offline.
