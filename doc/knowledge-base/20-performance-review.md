# Performance review

Notes from a read-only performance review of the in-house code, written in December 2026 at
commit `a201fa3`. Use them to pick performance work, or to check whether a slow spot is already
known. File references are relative to the repository root. Line numbers drift: search for the
quoted code if a line no longer matches.

**How this was produced.** Six reviewers each read one slice of the code; the lead reviewer then
re-read the main claims in the source. **Nothing was built, profiled or benchmarked.** Impact
ratings are estimates from reading code, so measure before and after any change (see §9).

**Out of scope.** Vendored third-party code: `src/common/dep/*` (zlib, bzip2, sqlite, fmt, nanosvg,
pnglite, wil, crypt), `src/plugins/7zip/7za`, the WinSCP core, OpenSSL, `unrar.dll`, chmlib,
libexif. Only the Salamander glue around them was reviewed.

Impact: **H** high, **M** medium, **L** low. "Checked" means the lead reviewer re-read the code and
confirmed the claim.

---

## 1. Summary

The code is not slow because of the language or the compiler settings. Release builds already use
`/O2`, intrinsics and LTCG (`src/vcxproj/sal_release.props`,
`src/plugins/shared/vcxproj/plugin_release.props`). Most painting, lookup and network-copy paths
are already well tuned (§8).

The real costs fall into five patterns:

1. **Linear (fixed-step) array growth.** `TDirectArray` grows by a fixed `Delta`, so very large
   arrays are copied over and over (quadratic). This affects panels, the icon cache, file
   operations, Find results, archive listings and the DBViewer row index.
2. **Small, fixed I/O buffers and one request at a time.** These show up in local and USB copies,
   ZIP, TAR, ISO, the internal viewer and DBViewer.
3. **Nested loops (one list scanned once per item in another) on large inputs.** These show up in
   ZIP add and delete, 7z delete, CAB extract, the duplicate finder and the PictView icon reader.
4. **Slow work on the UI thread.** This covers directory listing, the startup association scan,
   archive listing, DBViewer CSV indexing and search, and `Sleep` loops.
5. **Constant overhead in Release builds.** `CALL_STACK_MESSAGE` formats its text with
   `_vsnprintf_s` on every call, including once per window message.

---

## 2. Quick wins (small, local, low risk)

| # | Change | Where | Impact |
|---|---|---|---|
| Q1 | Make `TDirectArray` grow geometrically (×1.5 after a threshold), and keep shrinking from bouncing back and forth | `src/common/array.h` (`EnlargeArray`), `src/plugins/shared/arraylt.h` (`EnlargeArray`) | M–H for huge folders, operations and listings. Checked |
| Q2 | Replace the byte-at-a-time CRC32 with zlib's `crc32()`, which is already compiled into salamand | `src/salamdr1.cpp` (`UpdateCrc32`) | M: checksum, ZIP, split/combine. Checked |
| Q3 | ZipCrypto: stop calling `UpdateCrc32` through the interface for every byte; use a local table | `src/plugins/zip/crypt.cpp` (`#define CRC32`) | M for encrypted ZIPs |
| Q4 | List folders with `FindFirstFileEx(..., FIND_FIRST_EX_LARGE_FETCH)` | `src/fileswn3.cpp` (`ReadDirectory`), `src/find.cpp`, `src/fileswn6.cpp`, `src/plugins/diskmap/.../TreeMap.FileData.CZDirectory.cpp` | M on network shares |
| Q5 | Use the existing async copy loop for local and removable disks too; keep the 64 KB buffer for real floppies only | `src/worker.cpp` (`useAsyncAlg`), `src/worker.h` (`REMOVABLE_DISK_COPY_BUFFER`), `src/fileswn6.cpp` | H for large local or USB copies (medium confidence). Checked |
| Q6 | TAR: seek past member data instead of reading it | `src/plugins/tar/untar.cpp` (`WriteOutData(..., NULL, NULL, TRUE, ...)`) | H for large uncompressed `.tar`. Checked |
| Q7 | Remove UI-thread sleeps: an unbounded `Sleep` loop after Explorer drops, `Sleep(400)` on refresh, `Sleep(1)` per PictView scroll step | `src/shellsup.cpp`, `src/fileswn2.cpp`, `src/plugins/pictview/render1.cpp` | M (hangs and stutter) |
| Q8 | Replace nested loops over large lists with hashed or sorted lookups | ZIP add `src/plugins/zip/add.cpp`; 7z delete `src/plugins/7zip/7zclient.cpp`; CAB `src/plugins/uncab/uncab.cpp`; duplicate-list compaction `src/find.cpp` | M–H on large archives |
| Q9 | DBViewer basics: reserve the row index, skip the redundant `fsetpos`, use a bigger stdio buffer, use 64-bit DBF seeks, skip `GetTextExtentPoint32` for left-aligned cells | `csvlib/csvlib.cpp`, `dbflib/dbflib.cpp`, `renpaint.cpp` | M–H for large files |
| Q10 | filecomp: replace the weak `h*5+c` line hash with 64-bit FNV-1a and `reserve` the map | `src/plugins/filecomp/cwoptim.cpp` | M for large logs |
| Q11 | Duplicate finder: hash the first 64 KB of each file first, and fully hash only files that still match | `src/find.cpp` (`DUPLICATES_BUFFER_SIZE`, `GetMD5Digest`) | M–H for photo and video libraries |

---

## 3. Core (`salamand.exe`)

### 3.1 Directory listing, refresh, sorting, icons
| Finding | Where | Impact | Fix sketch |
|---|---|---|---|
| When the main window is active, a folder that changes constantly is fully re-listed, re-sorted and redrawn about every 200 ms (`REFRESH_PAUSE`). The adaptive delay applies only to the inactive window | `src/snooper.cpp` (`ignoreRefreshesAbsTimeout`), `src/consts.h` | H | Use the adaptive delay for the active window too, e.g. `max(200, 2 × last refresh)`. Long term: `ReadDirectoryChangesW` with incremental updates |
| The default sort calls ANSI `CompareString(LOCALE_USER_DEFAULT…)` for each text segment of every comparison | `src/sort.cpp` (`StrCmpLogicalEx`) | H for 100k+ files | Compute a sort key per item once (`LCMapStringEx(LCMAP_SORTKEY \| SORT_DIGITSASNUMBERS)`), then sort an index array |
| A refresh sorts three times when the sort is not by name: the old listing by name, the new listing by name, then the new listing by the user's key | `src/fileswn0.cpp` (`RefreshDirectory`), `src/fileswn3.cpp` | M–H | Carry flags over through a name hash map, then sort once |
| The disk listing never calls `SetDelta`, so `Files`/`Dirs` (delta 800) and `IconCache` (delta 30) grow linearly | `src/salamand.h` (`CFilesArray`), `src/icncache.cpp`, `src/fileswn3.cpp` | M–H | Q1, or pre-size from the previous counts |
| `RefreshListBox` runs `GetTextExtentPoint32` on every item on every refresh; `CreateMap` measures everything again when a drag-select starts | `src/fileswn2.cpp`, `src/filesmap.cpp` | M | Cache widths per extension and per association, and reuse `nameColWidths` |
| Disk listing uses plain `FindFirstFile` on the UI thread | `src/fileswn3.cpp` | M–H on SMB | Q4; later, list on a worker thread |
| When either panel shows a network drive, an Explorer drop runs a loop of `Sleep(1000)` plus a re-count that can run forever | `src/shellsup.cpp` | M–H | Cap the iterations and replace the loop with a posted delayed refresh |
| A manual refresh on a drive whose change notifications failed sleeps 400 ms and lists the folder twice | `src/fileswn2.cpp` (`Sleep(400)`) | M | Check existence with `GetFileAttributes` instead |
| The icon reader finds each item with a linear `strcmp` over the whole listing while holding `ICSleepSection` | `src/fileswn1.cpp` | M | Store the panel index, or build a name map; post only for visible items |
| Each icon re-parses the full path (`SHILCreateFromPath`) and builds the large icon even when 16 px is wanted | `src/geticon.cpp` | M (background thread) | Bind the folder once per pass; skip the large icon |
| Thumbnail painting creates a bitmap and a DC per item per paint while holding the thumbnail lock | `src/fileswn4.cpp` | M | Draw with `StretchDIBits` from the bits, or keep a small LRU cache |

### 3.2 File operations (`src/worker.cpp`)
| Finding | Where | Impact | Fix sketch |
|---|---|---|---|
| The async (overlapped) copy loop runs only when a network path is involved. Local→local and →USB copies use a synchronous 320 KB read-then-write loop | `src/worker.cpp` (`useAsyncAlg`) | H (medium confidence) | Q5 |
| Every `DRIVE_REMOVABLE` drive gets a 64 KB buffer, as if it were a floppy | `src/worker.h`, `src/fileswn6.cpp` | H for USB sticks | Use 64 KB only when `GetDriveFormFactor` reports a floppy |
| Files are copied strictly one at a time | `src/worker.cpp` (main loop) | H for many small files on a NAS | A small worker pool for small files (high risk: prompts and progress assume serial copying) |
| Copy preparation opens every source file once more to look for alternate data streams | `src/fileswn6.cpp`, `src/worker.cpp` (`CheckFileOrDirADS`) | M–H on SMB | Query the streams on the already-open handle during the copy |
| Per copied file: `GetFileTime` + `SetFileTime` + close + `SetFileAttributes` + `GetFileAttributes` | `src/worker.cpp` | M on SMB | One `SetFileInformationByHandle(FileBasicInfo)` call before closing |
| Two blocking cross-thread `SendMessage` calls per file to the progress dialog | `src/worker.cpp` (`SetProgressDialog`) | L | Shared state plus a coalesced `PostMessage` |
| Recycle-bin delete by mask calls `SHFileOperation` once per file | `src/worker.cpp` | L–M | Batch the files per directory |

### 3.3 Find, viewer, CRC
| Finding | Where | Impact | Fix sketch |
|---|---|---|---|
| Text search maps every file into memory (`CreateFileMapping`/`MapViewOfFile`) and searches one file at a time | `src/find.cpp` | M–H | A reusable 1 MB `ReadFile` buffer; parallel search once the regex state is per-instance |
| Regex search copies or lower-cases every line, and every match takes a process-wide lock (global regexec state) | `src/find.cpp`, `src/common/regexp.cpp` | M | Search the raw buffer for `regmust` first; move the globals into the instance |
| Duplicate finder fully hashes every file that has a same-size twin, 16 KB at a time | `src/find.cpp` | M–H | Q11 |
| Removing single files from the duplicate list is O(n²) (`Delete` in a loop) | `src/find.cpp` | M | One compaction pass |
| The internal viewer uses a 60 KB window with 30 KB reads, reopens the file on refill, and polls `GetAsyncKeyState` every 10 KB while searching | `src/viewer.h`, `src/viewer2.cpp`, `src/viewer3.cpp` | M | Keep the handle open, use 1–4 MB buffers, poll by time |
| `UpdateCrc32` processes one byte per step; zlib's 4-byte version is already linked | `src/salamdr1.cpp` | M | Q2 |

### 3.4 Startup, plugins, archive bridge, shared UI
| Finding | Where | Impact | Fix sketch |
|---|---|---|---|
| Before the main window appears, `ReadAssociations` enumerates every `HKCR` key (roughly 10–30k registry calls). It runs again on every `SHCNE_ASSOCCHANGED` | `src/icncache.cpp`, `src/salamdr1.cpp`, `src/mainwnd3.cpp` | H | Resolve extensions lazily on a lookup miss, or scan on a worker |
| Icon-overlay handlers (OneDrive, Dropbox, Tortoise) are created synchronously at startup | `src/shiconov.cpp` | M–H | Initialize on a background thread |
| About 60 toolbar SVGs are read from loose files at every startup (`JRYFIXME` comment) | `src/svg.cpp`, `src/toolbar4.cpp` | M | Embed them as RCDATA and cache the rasterized result per DPI |
| `CALL_STACK_MESSAGE*` is live in Release and runs `_vsnprintf_s` on every call. Hot sites include `CMenuBar::IsMenuBarMessage` (every message), the main, panel and list-box `WindowProc`s, the per-item plugin wrappers in `plugins.h`, and `PackScanLine` | `src/callstk.cpp` (`Push`), `src/callstk.h` | M, spread across the whole core | Store the format pointer and the raw arguments; format only when writing a bug report |
| Archive listing runs on the UI thread and cannot be cancelled; a hung external packer hangs Salamander | `src/fileswn2.cpp`, `src/pack1.cpp` | M | Add cancel and a timeout to the external path; list on a worker later |
| Archive plugins list with delta 200, and `SetApproximateCount` is called only by undelete | `src/zip.cpp` (`CSalamanderDirectory`) | M | Plugins that know the entry count should call it |
| `CSalamanderDirectory::FindDir` searches directories linearly | `src/zip.cpp` | L–M | Hash, built lazily |
| Clipboard copy and drag resolve one PIDL per file on the UI thread | `src/shellib.cpp`, `src/shellsup.cpp` | M for large selections | Build lazily, or use `SHCreateDataObject` |
| The drive list is built synchronously (volume label and free space for each drive) | `src/drivelst.cpp` | L–M | Fill in the details from a worker |
| Load-on-start plugins (checkver is on by default) load before the message loop | `src/plugins2.cpp` | L–M | Load them on idle |

---

## 4. PictView (`src/plugins/pictview`)

Context that matters more than any single finding:

- The decoder (`PVW32Cnv.dll`) is **closed source and not in the repo** (`lib/readme.txt`: "TODO:
  Replace the PictView engine with WIC or another library").
- On x64 the plugin cannot load the 32-bit DLL, so every call goes over IPC to the 32-bit
  `salpvenv.exe` (`precomp.h`, `PICTVIEW_DLL_IN_SEPARATE_PROCESS`).
- The plugin is an ANSI build, so file names outside the system code page cannot be opened.
- `exif/` is vendored libexif, wrapped by in-house code.

| Finding | Where | Impact | Fix sketch |
|---|---|---|---|
| The helper process handles requests one at a time, on a single message loop. A large decode blocks every paint and scroll, and other viewers and the thumbnailer wait behind it. If the decoder crashes, the helper is never restarted | `PVEnvelope.cpp`, `PVMessage.h` (FIXMEs), `PVEXEWrapper.cpp` | H (x64). Checked | A worker per handle plus a liveness check, or (strategic) an in-process WIC backend |
| Every paint is an IPC round trip that creates a new shared section and a DIB on both sides | `render1.cpp`, `PVMessageEnvelope.cpp`, `PVMessageWrapper.cpp` | M | One long-lived shared section per window |
| The whole image is decoded synchronously inside the first `WM_PAINT`, with a nested `PeekMessage` pump (`FIXME: Paint during loading`) | `render1.cpp` | H for large files | Decode on a worker thread and show the EXIF thumbnail meanwhile |
| Thumbnails decode at full resolution, then shrink with a scalar box filter | `thumbs.cpp`, `Thumbnailer.cpp` | M–H for non-EXIF images | Scaled decode (JPEG DCT scaling or a WIC transform), or SIMD |
| Every thumbnail probes `Thumbs.db` and an NTFS stream (3 failing filesystem calls); EXIF orientation reopens and fully parses the file | `thumbs.cpp`, `exif/exif.c` | L–M (more on SMB) | Remove the probe or put it behind a setting; look the tag up directly |
| EXIF 90° auto-rotate is a second full-bitmap pass after decoding | `render1.cpp` | M | Apply the orientation at draw time |
| Scaling is nearest-neighbour (`COLORONCOLOR`) and is recomputed on every paint | `render1.cpp` | M | Cache the scaled bitmap per zoom level |
| The histogram has a `switch` inside the per-pixel loop and 7 increments per pixel | `PixelAccess.cpp` | L–M | Move the switch out; derive `rgb[]` afterwards |
| The 32-bit helper is not `/LARGEADDRESSAWARE`; `CMD_COPY` maps a buffer the size of the full image even for a small selection | `vcxproj/salpvenv*.props`, `render1.cpp` | M for 100+ MP images | Set the flag; clip the rectangle to the selection |
| No prefetch of the next or previous image | `render1.cpp`, `pictview.cpp` | M | Prefetch in the background (only after the serialization above is fixed) |
| `Sleep(1)` after every scroll step | `render1.cpp` | L–M | Remove it |

### Adding formats: the seams
- **Registration** (keep all of these in sync):
  - `AddViewer` lists in `pictview.cpp`, gated by `CURRENT_CONFIG_VERSION`;
  - the separate `SetThumbnailLoader` list;
  - the hard-coded ambiguous extensions in `CanViewFile`;
  - `IDS_OPENFILTER` in `lang/lang.rc2`;
  - for saving: `fs_types[]` in `saveas.cpp` and `IDS_SAVEASFILTER*`.
- **Decoder API in use:**
  - `PVOpenImageEx`, `PVGetImageInfo`, `PVReadImage2`, `PVReadImageSequence`, `PVDrawImage`,
    `PVSetStretchParameters`, `PVChangeImage`, `PVCropImage`, `PVGetHandles2`, `PVSaveImage`,
    `PVIsOutCombSupported`, `PVCloseImage`, `PVLoadFromClipboard`;
  - plus plugin-side helpers on the same function table.
- **Single dispatch seam:** `LoadPictViewDll` in `pictview.cpp` fills the function table. On x86
  it uses `GetProcAddress`; on x64 it uses the IPC stubs (`PVEXEProcStubs`). `LPPVHandle` is
  opaque.
- **WIC backend:** moderate effort as a fallback backend, high effort as a full replacement.
  - Maps easily: open, frames, size and DPI, `CopyPixels`, embedded thumbnails, scaled decode,
    orientation.
  - Hard parts: legacy formats (PCX, TGA, PSD…), the GIF/ANI sequence model, `PVImageInfo`
    details, the save-format table, and Unicode paths.
  - Suggested path: a second implementation of the same function table, with a backend tag in
    the handle.

---

## 5. DBViewer and other viewers

### DBViewer (`src/plugins/dbviewer`, see also [10](10-dbviewer-plugin.md))
| Finding | Where | Impact | Fix sketch |
|---|---|---|---|
| The CSV index scan runs on the viewer thread before its message loop starts. The window is blank and "Not responding" until the scan ends, with no progress or cancel. Salamander's main thread is *not* blocked | `dbviewer.cpp` (`OpenFile` before `GetMessage`), `csvlib/csvlib.cpp` | H | Index on a worker, publish the row count as it grows, add cancel |
| Find fetches and parses every row, then runs Boyer-Moore on each cell. Unicode cells are converted back to ANSI first (`WideCharToMultiByte(CP_ACP)`), which loses characters. `textLen < 0` on a `size_t` is never true | `renmain.cpp` (`Find`) | H | Scan raw bytes in blocks, then binary-search `Rows` to find the row; run it on a worker |
| `Rows(5000, 10000)`: 8 bytes per row, linear growth, and `Rows.Delete(0)` moves the whole array when there is a header row | `csvlib/csvlib.cpp`, `src/plugins/shared/arraylt.h` | H above 10M rows | Reserve from the file size; paged or sparse index; a row offset instead of `Delete(0)` |
| The scan loop runs about 8 branches per character and reads 60 KB at a time with no sequential-scan hint | `csvlib/csvlib.cpp` | M–H | memchr/SSE2 skip to the next special character, 1–4 MB buffers, `"rbS"` |
| Copy to clipboard parses everything twice; the size is a `DWORD` (overflows above 4G characters on x64) | `renmain.cpp` (`CopySelectionToClipboard`) | M (plus a bug) | One pass, `size_t`, a worker thread |
| Every row fetch does `fsetpos` (a syscall even when the data is already buffered) plus a read through a 4 KB stdio buffer | `csvlib/csvlib.cpp` (`FetchRecord`) | M for Find and copy | Skip the seek when reading sequentially; `setvbuf` 256 KB |
| UTF-8 cell conversion calls `MultiByteToWideChar` twice for empty cells and grows its buffer to the exact size | `csvlib/csvlib.cpp` (`CCSVParserUTF8::GetCellText`) | L–M | Return early for empty cells; geometric growth |
| Paint measures every cell with `GetTextExtentPoint32` even though only right-aligned cells use the result; walks every column of every row; `Bookmarks.IsMarked` is a linear search per cell | `renpaint.cpp` | L–M | Measure only right-aligned cells; stop at the clip edge |
| DBF uses `fseek(long)` with 32-bit math, so files over 2 GB cannot be read | `dbflib/dbflib.cpp` | M | `_fseeki64` with 64-bit math |

**Architecture changes that make new formats (xlsx, SQLite, Parquet, JSONL, fixed-width) easier:**
- a stateless `ReadRows(first, count, out)` that returns UTF-16 spans;
- a dynamic row count with a background indexer;
- an optional `Search(range, pattern, cancel)` capability;
- `CreateFileW` with memory-mapped windows;
- a sparse row index;
- parser selection by magic bytes or extension (today DBF is always tried first).

### filecomp (`src/plugins/filecomp`)
| Finding | Where | Impact |
|---|---|---|
| Myers O(ND) diff with `dmax = INT_MAX` and no "too expensive" cutoff: very different large files effectively never finish | `cwoptim.cpp`, `src/plugins/shared/lukas/diff.h` | H |
| Character-level detail (on by default) has no hunk-size cap; it stores about 24 bytes per character | `cwoptim.cpp`, `cwbase.cpp` | H |
| The line hash `h = (h << 2) + h + c` collides heavily on lines that differ only in a number | `cwoptim.cpp` | M |
| Both files are loaded one after the other; UTF-8 is decoded byte by byte; the binary compare checks 4 bytes at a time with 32 KB blocks | `textio.cpp`, `cwbase.cpp`, `worker2.cpp`, `filecache.cpp` | L–M |

### checksum (`src/plugins/checksum`)
- One worker thread, files hashed one after another.
- Each 256 KB block is read with a blocking call, then passed to each selected algorithm in turn.
- CRC goes through the core's byte-at-a-time `UpdateCrc32`; SHA-256/512 are portable tomcrypt
  code.
- Fix: a reader thread plus one hash thread per algorithm, BCrypt for SHA, and a faster CRC (Q2).

### mmviewer, peviewer, ieviewer
- `mmviewer/mp3/mpeghead.cpp` `ScanForHeader` reads one byte per `fread` with no upper bound.
- Nothing actionable in peviewer or ieviewer.

---

## 6. Archive and file-system plugins

| Finding | Where | Impact |
|---|---|---|
| TAR reads every member's data just to list the archive or skip to a member; nothing stores offsets (see the TODO) | `tar/untar.cpp` | H |
| ZIP add matches names in a nested O(existing × added) loop and copies a string before every comparison | `zip/add.cpp` | H |
| ZIP "temporary backup" is on by default, so adding to a 10 GB zip first copies 10 GB in 16 KB chunks | `zip/common.cpp` (`DefConfig`), `zip/add.cpp`, `zip/del.cpp` (`MoveData`) | H on big archives. Checked |
| DiskMap scans with plain `FindFirstFile` on one thread, plus `GetCompressedFileSize` for compressed files | `diskmap/DiskMap/TreeMap.FileData.CZDirectory.cpp`, `System.WorkerThread.h` | H |
| ZIP delete or overwrite calls `UpdateCentrDir` once per deleted file, and each call walks and `memmove`s the central directory | `zip/del.cpp` | M–H |
| 7z delete has a nested loop with `Delete(delIdx)` shifting the array | `7zip/7zclient.cpp` | M–H |
| CAB extract does a linear `CompareString` search for each entry | `uncab/uncab.cpp` | M–H |
| DiskMap layout recurses into sub-pixel items and runs on the UI thread on every resize (`TODO: optimize!`); each hover copies the whole bitmap | `diskmap/DiskMap/CDiskMap.h`, `TreeMap.TreeData.*` | M |
| ZipCrypto makes 2 interface calls per byte | `zip/crypt.cpp` | M |
| ZIP uses 16 KB buffers, seeks before every read and write, and extract does not use the read cache | `zip/typecons.h`, `zip/common.cpp`, `zip/extract.cpp` | M |
| UNISO extracts one 2 KB sector at a time with 2–3 syscalls each; random UDF reads cause about 16× read amplification | `uniso/iso9660.cpp`, `uniso/file.cpp` | M |
| 7z reopens and re-parses the archive for every operation | `7zip/7zclient.cpp`, `7zip/7zip.cpp` | M |
| ZIP uses in-house Info-ZIP deflate and inflate on one thread, while the host already exports zlib | `zip/deflate.cpp`, `zip/inflate.cpp` | M (unmeasured) |
| FTP is well tuned (4 MB receive buffer, event-driven). Minor: the listing buffer grows in 8 KB steps; upload packets are capped at 32 KB | `ftp/datacon1.cpp`, `ftp/datacon2.cpp` | L |
| Misc: undelete reads 64 KB per MFT step; gunzip calls a function for every byte; extra `SetFilePointer` calls per chunk in unrar and uncab | various | L |

---

## 7. Bugs found along the way (correctness, not performance)

| Bug | Where | Status |
|---|---|---|
| `Options.ForceBinary;` is a no-op statement; it was meant to be `= true`, so files over 2 GB go down the text path | `src/plugins/filecomp/worker.cpp` | Checked |
| `Files[i]` is used after the loop with `i == 2` (out of bounds) | `src/plugins/filecomp/cwbase.cpp` | Checked |
| `PVWrapper.MessageID++` is not atomic but is called from several threads (shared-memory name collisions) | `src/plugins/pictview/PVMessageWrapper.cpp` | Checked |
| EXIF orientation 4 is a horizontal mirror in the viewer but a vertical mirror in thumbnails | `src/plugins/pictview/render1.cpp`, `thumbs.cpp` | Reported |
| DBViewer clipboard size is a `DWORD`: overflow and heap corruption above 4G characters | `src/plugins/dbviewer/renmain.cpp` | Reported |
| DBViewer Find loses non-ANSI characters; `textLen < 0` on a `size_t` | `src/plugins/dbviewer/renmain.cpp` | Reported |
| `dbflib` cannot seek past 2 GB | `src/plugins/dbviewer/dbflib/dbflib.cpp` | Reported |
| `InitEXIF` is not thread-safe; `PulseEvent` is used for progress (wakeups can be lost) | `src/plugins/pictview` | Reported |

False alarm, already ruled out: the x64 `StrICmp` indexes `LowerCase[]` with a plain `char`, but
the core is built with `/J` (`src/vcxproj/sal_base.props`), so `char` is unsigned.

---

## 8. Already well optimized (don't chase)

- **Panel painting** clips to visible items, redraws focus changes from a cached bitmap, and uses
  no per-item GDI objects.
- **Lookups** for icons, associations and visible items are binary searches; `PackIsArchive` is
  bucketed by the last character.
- **Refresh** merges are linear, and `probablyUselessRefresh` avoids reloading icons.
- **Network copies** use 8 overlapped blocks of up to 1 MB with adaptive sizing.
- **Progress dialogs** draw on a 100 ms timer.
- **Find** results use a virtual list view, refreshed every 100 items or 500 ms.
- **Sequential file opens** set `FILE_FLAG_SEQUENTIAL_SCAN`; copy targets are pre-allocated.
- **Release tracing:** `TRACE_*` compiles to nothing, and `HANDLES()` is a plain call.
- **Plugins** load lazily; `plugins.ver` is parsed only when it changes.
- **DBViewer** uses `ExtTextOut` with clipping, `ScrollWindowEx`, and column widths taken from
  headers only.
- **FTP** has large socket buffers and is event-driven.
- **7z** extracts multiple items with a single `Extract()` call (no re-decoding of solid blocks
  per file).
- **Release build flags:** `/O2`, `/Oi`, LTCG. Not used: PGO, and `/arch:AVX2` on x64 (SSE2
  baseline). Both are optional later steps.

---

## 9. Language question

**Moving to another language is not recommended for performance.** None of the findings above
come from C++. They are about algorithms, buffer sizes and threading, and a rewrite would fix none
of them. In addition:

- the plugin ABI is C++ vtables (`spl_*.h`);
- the code base is about 660k lines of in-house Win32/GDI code;
- the toolchain is current (v143, `stdcpplatest`, LTCG).

Use modern C++ in new and touched code: `std::vector`, `std::unordered_map`, thread pools,
BCrypt, `CreateFileW`.

The one case worth weighing is **new parsers for untrusted formats**. There the concern is memory
safety, not speed:

- for images, prefer WIC, which ships with Windows;
- for SQLite, use the vendored library;
- consider Rust (as a static library behind a C interface) only for hand-written complex parsers
  such as xlsx or Parquet, and only if the team accepts a second toolchain.

## 10. Quick-win status (branch `perf/quick-wins`, December 2026)

| # | Status | Notes |
|---|---|---|
| Q1 array growth | Done, unit-tested | `TDirectArray` in `array.h` and `arraylt.h`: grows by half its size once it holds 1024+ items (at most 64 MB per step) and keeps the old behaviour below that. Shrinking waits until the array is at most half full. Adding 1M 64-byte items: 5.6 s → 32 ms |
| Q2 CRC32 | Done, unit-tested | Slicing-by-8 in `UpdateCrc32`: 565 → 2567 MB/s, results identical |
| Q3 ZipCrypto CRC | Done, compiled | Local table in `zip/crypt.cpp` |
| Q4 large fetch | Done, compiled | `SalFindFirstFileLarge` (`common/handles.h`) used by the panel listing, Find, the operation scan, `MoveFiles` and the post-drop count; DiskMap also uses `FindExInfoBasic` |
| Q5 copy | Partly done | The 64 KB buffer is now used for real floppies only (`IsFloppyDrive` in `fileswn6.cpp`). The async loop is still not used for local copies: the code records an earlier measurement against it, so re-measure first |
| Q6 TAR | Done, compiled | `CDecompressFile::SkipUncompressed` seeks over entry data while listing or skipping, when the archive is uncompressed and no data checksum is needed |
| Q7 UI sleeps | Partly done | The post-drop wait is capped at 5 passes. The second full listing after `Sleep(400)` is replaced by a one-call probe. The PictView `Sleep(1)` calls are left alone (they may pace the selection rectangle redraw; cannot run PictView without the decoder) |
| Q8 nested loops | Partly done | ZIP add: a length pre-filter skips the copy and `CompareString`. 7z delete: indexed lookup. Duplicate list: one-pass compaction. CAB: deferred, because its locale-aware comparison needs sort-key hashing to keep the same matches |
| Q9 DBViewer basics | Done | CSV: 256 KB stdio buffer, no seek for sequential rows, early return for empty UTF-8 cells (compared against the old parser: identical cell contents, full pass 235 → 66 ms ANSI, 308 → 132 ms UTF-8). DBF: 64-bit seeks, 256 KB buffer. Paint: measures only right-aligned cells |
| Q10 filecomp hash | Done, compiled | FNV-1a and `reserve`. Also fixed the two filecomp bugs from §7 |
| Q11 duplicate finder | Done, compiled | Hashes the first 64 KB of each file first, then the full content of the survivors. Stopping in the first pass drops files that only have a partial digest |

"Compiled" means the full solution builds (Debug x64, no warnings, plus core Release x64), but the
change has not been exercised in the running application yet.

## 11. Measuring

Before changing anything, build a fixed benchmark set and time it before and after each change:

- a folder with 100k files, both local and on an SMB share;
- a 2 GB CSV and a DBF with more than 1M records;
- a large uncompressed `.tar` and a ZIP with 100k entries;
- a copy of 50k small files to a NAS, and a single 10 GB file copied local→local and →USB.
