Zstandard (zstd) 1.6.0 - decompression only
https://github.com/facebook/zstd/releases/tag/v1.6.0
zstd-1.6.0.tar.gz, SHA-256 2ba599ae2a257976278e7e71e998433a387bfd18aa7b78678229fd5d84f5e9b8
License: BSD or GPLv2 (dual), see LICENSE and COPYING.

Used by DBViewer to read Parquet files compressed with ZSTD.

Taken from the release, unchanged:
  LICENSE, COPYING
  lib/zstd.h, lib/zstd_errors.h
  lib/common/*.h and debug.c, entropy_common.c, error_private.c, fse_decompress.c, xxhash.c, zstd_common.c
  lib/decompress/*.c, *.h (not huf_decompress_amd64.S: built with ZSTD_DISABLE_ASM)

To update: replace these files from a newer release, then rebuild DBViewer (Win32 and x64).
