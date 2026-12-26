# Slate NTFS core 0.7.7

Source is the [Slate NTFS upstream repository](https://github.com/NullMagic2/slate-ntfs) at commit `b892c1eca618497db15c4957d42702be645ccc52`, annotated tag `Release_0.7.7` (`0c61c6140f59d1ad37f93a2201df6a6673e2b1d9`). The MIT license for the core is in `LICENSE`.

BFpilot reuses the writer's own empty checkpoint when both restart pages certify clean shutdown or when the secondary proves the exact final clean-page write and the primary still contains its prior bytes. The asymmetric case requires matching checkpoint state and transfer protection, and validates the empty checkpoint before admitting a writer. An interruption after a journal commit can leave the volume flag clear with an older checkpoint still visible. That state requires offline recovery.

This copy takes the core `src/lib.rs`, `src/format.rs`, `src/crypto`, `src/engine`, `src/ondisk`, and `src/ops`. BFpilot carries a reduced Cargo manifest for an offline build of that core. The unused `src/ondisk/upcase-default.bin` and corresponding `RECOVERY_MAPPING` constant are omitted along with the offline recovery tools, formatting tools, Linux kernel adapter, and upstream tests. The reader gets its case mapping from the image.

BFpilot's adapter in `src/ntfs_slate` has a separate reader and writer. Disk images and supported USB volumes use the same writer. Physical drives open read-only and require explicit approval for a temporary write session.

To include NTFS support in a BFpilot build, install the Rust `x86_64-unknown-freebsd` target and pass `BFPILOT_NTFS_IMAGE=1` to Make. Cargo runs offline with the vendored core and lockfile.

Set `BFPILOT_NTFS_IMAGE_PATH` to the absolute path of a regular NTFS image in the BFpilot process environment. Use `BFPILOT_NTFS_IMAGE_SECTOR` to override the default 512-byte sector size. `BFPILOT_NTFS_IMAGE_PARTITION` selects a partition. Use `0` for a bare volume, a 1-based slot for GPT, or MBR primary slots `1`–`4` and logical partitions `5` onward in chain order. Enter `/@ntfs-image` in the file manager path field and open **NTFS image**. You can browse directories, inspect file details, and download one file at a time. Direct file reads also accept HTTP ranges. Restart BFpilot to attach a replaced image. This experimental build exposes the configured image to clients of the BFpilot file server.

BFpilot change, 26 December 2026: the writer refuses a damaged size of the MFT
bitmap instead of overflowing (`src/engine/resident_writer.rs`).
