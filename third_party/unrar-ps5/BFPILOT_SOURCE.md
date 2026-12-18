# UnRAR extraction

The original [UnRAR sources](https://www.rarlab.com/rar/unrarsrc-7.2.6.tar.gz)
by Alexander Roshal are distributed under [their own terms](src/license.txt).
The archive SHA-256 is d1afa67ef4121ebc5986815699e05db0ce8648499e5dca854f282a4c3f72c003.

Thanks to [bizkut](https://github.com/bizkut/unrar-ps5/tree/c735757) for
the original PS5 port and to oz5hk for the cancellation fix. As of 2026-12-18
BFpilot uses its own job handling, buffered file I/O, progress and cancellation
support, thread limits and LZMA SDK CPU checks. The standalone payload and
its 7z adapter are excluded. BFpilot uses the separate 7-Zip helper for 7z.

## Required notice

    UnRAR source code may be used in any software to handle
          RAR archives without limitations free of charge, but cannot be
          used to develop RAR (WinRAR) compatible archiver and to
          re-create RAR compression algorithm, which is proprietary.
          Distribution of modified UnRAR source code in separate form
          or as a part of other software is permitted, provided that
          full text of this paragraph, starting from "UnRAR source code"
          words, is included in license, or in documentation if license
          is not available, and in source code comments of resulting package.
