# DBViewer plugin: deep dive

DBViewer ("Database Viewer") is a read-only viewer plugin for tabular files. Salamander opens it
from the **View** command (F3). It shows the data in a custom-drawn grid with column selection,
find (plain text or regex), bookmarks, copy to clipboard, and code-page conversion for 8-bit files.

| Format | Extensions registered for F3 | Parser |
|---|---|---|
| dBase / FoxPro | `*.dbf` | `CParserInterfaceDBF` (`dbflib/`) |
| CSV / delimited text | `*.csv` | `CParserInterfaceCSV` (`csvlib/`) |
| SQLite databases | `*.sqlite`, `*.sqlite3`, `*.db3` | `CParserInterfaceSQLite` (`parsqlite.cpp`) |
| JSON, JSON Lines | `*.json`, `*.jsonl`, `*.ndjson` | `CParserInterfaceJSON` (`parjson.cpp`) |
| Excel workbooks | `*.xlsx`, `*.xlsm` | `CParserInterfaceXLSX` (`parxlsx.cpp`, `zipread.cpp`) |
| Apache Parquet | `*.parquet` | `CParserInterfaceParquet` (`parparquet.cpp`) |

The parser is chosen from the file's content (see §3), so a file with an unusual extension still
opens with the right parser through File > Open or when its extension is added to Salamander's
viewer settings. `*.db` is deliberately not registered: many unrelated files use it (`Thumbs.db`).

> This note describes the `dbviewer/formats` branch (December 2026). SQLite, JSON, Excel and
> Parquet support, the table API and the parser selection by content were added there; the rest
> matches `main`. Where a note and the code disagree, trust the code.

| | |
|---|---|
| Location | `src/plugins/dbviewer/` |
| Size | about 13.7k lines of plugin code, plus about 2k lines in `csvlib/` and `dbflib/`, plus vendored zstd (about 23k lines, decompression only) |
| Output | `dbviewer.spl` (a DLL), `lang/dbviewer.slg` (English resources), `dbviewer.chm` (help) |
| Exports | `SalamanderPluginEntry`, `SalamanderPluginGetReqVer` (`dbviewer.def`) |
| Plugin type | Viewer only (`FUNCTION_VIEWER \| FUNCTION_LOADSAVECONFIGURATION \| FUNCTION_CONFIGURATION`) |
| Translations | `translations/<lang>/dbviewer.slt` (10 languages; the strings added for the new formats are machine translations marked untranslated, state 0, for translators to review) |

---

## 1. Source map

| File | Lines | Responsibility |
|---|---|---|
| `dbviewer.cpp` / `dbviewer.h` | 1754 / 154 | Plugin entry point, `CPluginInterface`, configuration load/save, extension registration (`Connect`), `ViewFile`, viewer thread, the top-level `CViewerWindow` (rebar, menu bar, toolbar, command dispatch, enablers) |
| `renmain.cpp` / `renderer.h` | 2078 / 358 | `CRendererWindow`: the grid control. Scrolling, hit testing, selection (`CSelection`), bookmarks (`CBookmarkList`), mouse and keyboard input, find, clipboard copy, code-page detection and conversion, table switching (`OnSelectTable`, `ShowTable`, `ResetView`) |
| `renpaint.cpp` | 401 | Grid painting: the header row (`PaintTopMargin`) and the body (`PaintBody`), with deleted and bookmark icons |
| `data.cpp` / `data.h` | 451 / 142 | `CDatabase`: the view model between the grid and the parser. Picks the parser (`CreateParser`), builds the columns (`BuildColumns`), switches tables (`SelectTable`) |
| `parser.cpp` / `parser.h` | 1170 / 544 | `CParserInterfaceAbstract` and the declarations of every parser. `parser.cpp` holds the DBF and CSV adapters, DBF field formatting, `IsUTF8Encoded`, and `ShowParserError` |
| `parsqlite.cpp` | 643 | SQLite parser (through `utils\sqlite.dll`) |
| `parjson.cpp` | 929 | JSON / JSON Lines parser |
| `parxlsx.cpp`, `zipread.cpp` / `zipread.h` | 1092, 387 / 57 | Excel parser; minimal read-only ZIP reader |
| `parparquet.cpp` | 2373 | Parquet parser: Thrift compact protocol, decompression, encodings, nested-column assembly |
| `zstd/` | | Vendored Zstandard 1.6.0, decompression only (see `zstd/readme.txt`; formatting disabled) |
| `dialogs.cpp` / `dialogs.h` | 922 / 209 | Dialogs: Go To, CSV Options, Properties, Configuration, Columns (Fields), Find, Select Table |
| `csvlib/` | | CSV engine. `CCSVParser<char\|wchar_t>` and `CCSVParserUTF8`. Detects the separator, text qualifier, and header row; indexes row offsets |
| `dbflib/` | | xBase engine `cDBF`: dBase II/III/IV/5/7 and FoxPro headers, memo files (`.dbt` / `.fpt`) |
| `const.h` | | Private `WM_APP` messages and global externs |
| `precomp.h` | 44 | PCH. STL headers (`<algorithm>`, `<map>`, `<string>`, `<vector>`) come before the Debug redefinition of `new`; then the Salamander SDK (`spl_*.h`), `dbg.h`, `arraylt.h`, `winliblt.h` |
| `dbviewer.rc` / `.rh` / `.rh2` | | Language-independent resources: accelerators, icons, cursors, toolbar bitmaps (`res/`), command and string IDs |
| `lang/lang.rc` / `lang.rc2` / `lang.rh` | | Language-dependent resources: strings and 7 dialogs. Compiled into the `.slg` |
| `help/` | | HTML Help sources (`dbviewer.hhp`, 21 topics, including Supported File Formats, Selecting Table, and the Select Table dialog) |
| `vcxproj/` | | `dbviewer.vcxproj`, `lang_dbviewer.vcxproj`, and `.props` files. The zstd `.c` files are compiled without the PCH, without `/RTCc`, with warnings off and `ZSTD_DISABLE_ASM` |

The project also compiles three shared files from `src/plugins/shared/`: `auxtools.cpp`
(`CWindowQueue`, `CThreadQueue`), `dbg.cpp` (TRACE and call-stack support), and `winliblt.cpp`
(the lightweight `CWindow` / `CDialog` framework). `parxlsx.cpp` links `xmllite.lib` through a
`#pragma comment`.

### Building just this plugin
```
set OPENSAL_BUILD_DIR=D:\Build\OpenSal\
msbuild src\plugins\dbviewer\vcxproj\dbviewer.vcxproj /p:Configuration=Debug /p:Platform=x64 /m
```
The trailing backslash in `OPENSAL_BUILD_DIR` is required. The MSBuild platform name for 32-bit
is `Win32`, not `x86`. Output goes to
`%OPENSAL_BUILD_DIR%salamander\Debug_x64\plugins\dbviewer\dbviewer.spl`, and the language DLL goes
to `...\lang\english.slg`. The SQLite support needs `utils\sqlite.dll`, built by
`src/vcxproj/sqlite/sqlite.vcxproj` (part of `salamand.sln`). See
[05-build-and-tooling.md](05-build-and-tooling.md).

---

## 2. Architecture

```
Salamander core (salamand.exe)
   │  LoadLibrary("dbviewer.spl")
   ▼
SalamanderPluginEntry(CSalamanderPluginEntryAbstract*)        dbviewer.cpp
   ├─ stores SalGeneral, SalamanderGUI, SalamanderDebug (global interface pointers)
   ├─ LoadLanguageModule → HLanguage (.slg)
   ├─ InitViewer(): accelerators, default font, InitializeWinLib()
   └─ returns &PluginInterface (CPluginInterface)

CPluginInterface::Connect      → AddViewer(...)   (extensions added later are forced by ConfigVersion)
CPluginInterface::Load/SaveConfiguration → registry via CSalamanderRegistryAbstract
CPluginInterfaceForViewer::ViewFile(name, rect, …, enumFilesSourceUID, index)
   └─ ThreadQueue.StartThread(ViewerThreadBody)   ← one thread + message loop per window
         └─ CViewerWindow (top-level, CWindow from winliblt)
               ├─ Rebar ─┬─ CGUIMenuBarAbstract   (Salamander custom menu bar)
               │         └─ CGUIToolBarAbstract   (Salamander custom toolbar)
               └─ CRendererWindow (child, custom-painted grid)
                     └─ CDatabase
                           └─ CParserInterfaceAbstract*   (chosen by CDatabase::CreateParser)
                                 ├─ CParserInterfaceSQLite  → utils\sqlite.dll (LoadLibrary)
                                 ├─ CParserInterfaceParquet → zstd (vendored), host zlib
                                 ├─ CParserInterfaceXLSX    → CZipReader + host zlib, XmlLite
                                 ├─ CParserInterfaceJSON
                                 ├─ CParserInterfaceDBF     → cDBF (dbflib)
                                 └─ CParserInterfaceCSV     → CCSVParser<T> / CCSVParserUTF8 (csvlib)
```

### Threading model
- `ViewFile` runs on Salamander's main thread. It packs its arguments into a `CTVData`, starts a
  new thread through `CThreadQueue`, and waits on an event until the window is created. It then
  returns `Success` to Salamander.
- Each viewer window has its own thread and `GetMessage` loop. That loop also routes
  `MenuBar->IsMenuBarMessage` and `TranslateAccelerator`.
- Each window has its own parser and file handle (and SQLite connection); the parsers share no
  state. `sqlite.dll` is loaded once per process (a thread-safe static) and never unloaded.
- `CWindowQueue ViewerWindowQueue` tracks all open windows. The plugin uses it to broadcast
  configuration changes (`WM_USER_VIEWERCFGCHNG`), history clears, and setting changes. It also
  uses it to close every window when the plugin is released (`CPluginInterface::Release`).
- Configuration globals (`CfgLogFont`, `CfgDefaultCSV`, and others) are shared by all viewer
  threads without locking. In practice they are written only from dialogs and on `WM_DESTROY`.
- Files open synchronously on the viewer thread: a large CSV or Parquet row group keeps that
  window busy (Salamander itself stays responsive).

### Rendering
- `CRendererWindow` is a hand-drawn virtual grid. Only visible rows are fetched (`TopIndex`,
  `RowsOnPage`, `XOffset`). Each painted row calls `Database.FetchRecord` and then
  `GetCellText` or `GetCellTextW` for each visible column. 8-bit text goes through
  `CodeCharacters()` (table lookup) before drawing.
- Selection is a rectangular block (`CSelection` has a focus and an anchor). Click-and-drag
  auto-scrolls on a timer. Column widths can be dragged in the header. Column order and visibility
  are set in `CColumnsDialog`.
- Deleted DBF records show an icon in the left margin. Bookmarks show another icon.

### Features → code
| Feature | Where |
|---|---|
| Open, Refresh, Go To | `CRendererWindow::OnFileOpen`, `OnFileReOpen` (stays on the same table, found by name), `OnGoto` (renmain.cpp) |
| Select Table (Ctrl+T) | `CM_SELECT_TABLE` → `CRendererWindow::OnSelectTable` → `CSelectTableDialog` → `ShowTable` → `CDatabase::SelectTable`. Enabled by `vweMultiTable` when the source has more than one table; the window title shows the current table |
| Prev/Next/First/Last file in the panel | `CViewerWindow::WindowProc` `CM_FILE_*`. Uses `SalGeneral->Get{Next,Previous}FileNameForViewer` and `IsFileNameForViewerSelected` |
| Find / Find next / prev | `CViewerWindow::OnFind` → `CRendererWindow::Find`. Uses Salamander's Boyer-Moore (`CSalamanderBMSearchData`) or regex (`CSalamanderREGEXPSearchData`) objects |
| Copy | `CRendererWindow::CopySelectionToClipboard`: tab-separated, ANSI or Unicode |
| Fields (columns) | `CColumnsDialog`; shows each parser's type text |
| CSV options | `CCSVOptionsDialog`. Reopens the file with the new `CCSVConfig` |
| Properties | `CPropertiesDialog` → `parser->GetFileInfo(hEdit)` (each parser writes its own details) |
| Convert menu | `CViewerWindow::InitCodingSubmenu`, which enumerates Salamander conversion tables (8-bit files only) |
| Full screen | `CM_FULLSCREEN` in `CViewerWindow::WindowProc` |
| Configuration | `CConfigurationDialog`: font, save window position, CSV defaults |

### Persisted configuration (stored under the plugin's registry key by Salamander)
`Version`, `Use Custom Font`, `LogFont` (binary), `SavePosition`, `WindowPlacement` (binary),
`Auto Select`, `Default Coding`, `CSV Text Qualifier`, `CSV Value Separator`,
`CSV Value Separator Char`, `CSV First Row As Name`, and the `Find History\1..10` subkey.
Find history is saved only when Salamander's global `SALCFG_SAVEHISTORY` is on.

`Version` (`CURRENT_CONFIG_VERSION` in `dbviewer.cpp`) also records which extensions an existing
installation has already received: 1 SQLite, 2 JSON, 3 Excel, 4 Parquet. `Connect` forces the
extensions of every newer version with `AddViewer(..., TRUE)`. Bump it when registering new ones.

---

## 3. The parser interface and how a parser is chosen

### `CParserInterfaceAbstract` (parser.h)
Every format implements: `OpenFile`, `CloseFile`, `GetFileInfo`, `GetRecordCount`,
`GetFieldCount`, `GetFieldInfo`, `FetchRecord` (prepares one row), `GetCellText` /
`GetCellTextW` (cells of the fetched row), `IsRecordDeleted`. Optional, with defaults:

| Method | Meaning |
|---|---|
| `GetIsUnicode` / `GetIsUTF8` | A Unicode parser returns column names as `wchar_t` strings (`NameMax` in bytes) and cells from `GetCellTextW`. All new parsers are Unicode and report UTF-8 |
| `GetTableCount`, `GetTableName`, `GetCurrentTable`, `SelectTable` | Sources with several tables (SQLite tables and views, Excel sheets, JSON object members holding arrays). After `SelectTable`, counts, field info and cells refer to the new table |
| `GetLastErrorText` | Text for the status `psParserError` (format-specific errors) |

Statuses added for the new formats: `psNoTables`, `psLibraryMissing`, `psParserError`.
`CDatabase::Open` shows a parser's error *before* deleting the parser, so the text survives.

### Selection (`CDatabase::CreateParser`, data.cpp)
The first 64 bytes of the file decide, in this order:
1. `SQLite format 3\0` → SQLite.
2. `PAR1`, or the `.parquet` extension → Parquet (a `.parquet` file that fails shows the error).
3. `PK\3\4` (or an OLE compound file named `.xlsx`/`.xlsm`/`.xls`) → Excel. ZIP files that are not
   workbooks fall through; a failing file with an Excel extension shows the error.
4. A JSON extension, or content starting with `{` or `[` → JSON. Text that only looks like JSON
   falls through; a failing `.json` file shows the error.
5. DBF, and if `cDBF` rejects the header, CSV (the original behavior).

To add a format: implement the interface (Unicode), add a recognizer in `CreateParser`, register
the extensions in `Connect` behind a new `ConfigVersion`, add them to `IDS_VIEWERFILTER`, and add
the strings to `dbviewer.rh2` / `lang/lang.rc2`.

---

## 4. The formats

### CSV (`csvlib/`, `CParserInterfaceCSV`)
- Checks for a BOM. UTF-16 LE/BE selects `CCSVParser<wchar_t>`. A UTF-8 BOM, or the
  `IsUTF8Encoded` heuristic over the first 64 KB, selects `CCSVParserUTF8`. Anything else selects
  `CCSVParser<char>` (8-bit; the Convert menu applies).
- `CCSVConfig` (per window, initialized from `CfgDefaultCSV`) chooses automatic detection or fixed
  values for the separator, the qualifier, and whether the first row holds column names.
- The constructor reads the whole file once (256 KB stdio buffer) and stores each row's start
  offset in `Rows`. `FetchRecord(i)` reads one row; it skips the seek when rows are read in order.

### DBF (`dbflib/`, `CParserInterfaceDBF`)
`cDBF` parses the version-specific header into `_dbf_header` / `_dbf_field` and opens
`.dbt`/`.fpt` memo files. Records are read with 64-bit offsets (`_fseeki64`), so files over 2 GB
work. Field formatting (dates, logicals, FoxPro currency/datetime/int, dBase 7 timestamps and
doubles) happens in `CParserInterfaceDBF::GetCellText`. Memo contents are not shown.

### SQLite (`parsqlite.cpp`)
- Opens the file read-only through `utils\sqlite.dll` (Salamander's own SQLite, currently 3.54.1,
  from `src/common/dep/sqlite`). The DLL exports the whole API; `CSQLiteApi` loads the functions
  with `GetProcAddress`. If the DLL is missing: `psLibraryMissing`.
- Tables first, then views, by name; SQLite's own `sqlite_*` tables are left out.
- Rows are read in blocks of 256 and cached as UTF-16. Tables with a rowid are paged by rowid
  through a sparse index (rowid of every block's first row, extended lazily), so opening is
  instant and any block is reached directly; the first jump to the end of a big table scans the
  rowids once. Views and `WITHOUT ROWID` tables are paged with `LIMIT/OFFSET`; reading blocks in
  order continues the running query.
- NULL is an empty cell, BLOBs show as `(BLOB, n bytes)`, columns with numeric type affinity are
  right-aligned. Properties shows the SQLite version, the table and its `CREATE` statement.

### JSON (`parjson.cpp`)
- Three layouts: **JSON Lines** (`.jsonl`/`.ndjson`, or a file whose first line is a complete
  value followed by more): one record per line; a **top-level array**: one record per element;
  a **top-level object**: each member whose value is an array is a table (an object without such
  members is one record, table `(root)`).
- Opening scans the file once in 1 MB chunks, records where each record starts and ends, and
  collects the columns as the union of the object keys in first-seen order (at most 1000; the rest
  are counted in Properties). Rows are parsed again when fetched, through a 1 MB read-ahead.
- Strings are unescaped (including `\u` surrogate pairs), null is an empty cell, nested values
  show as compact JSON text, and records that are not objects (or invalid JSON Lines) go to a
  `(value)` column. Records over 64 MB are shown truncated as raw text.

### Excel (`parxlsx.cpp`, `zipread.cpp`)
- `CZipReader` reads the central directory (ZIP64 included) and opens entries as an
  `ISequentialStream` that inflates on the fly with the zlib from
  `SalGeneral->GetSalamanderZLIB()`. XmlLite (part of Windows) streams the XML.
- Reads `_rels/.rels` → workbook part → its relationships, sheets, shared strings and styles.
  Every worksheet is a table; chart sheets are skipped.
- The selected sheet is parsed completely into a compact store: 12 bytes per non-empty cell plus
  UTF-8 text; shared strings are referenced, not copied. Columns are named A, B, C... and row
  numbers match the sheet.
- Numbers show with up to 15 significant digits; cells with a date/time number format (built-in
  ids, or custom codes classified by `ClassifyFormatCode`) show as ISO dates/times, including the
  1900 leap-year bug and the 1904 date system. Also TRUE/FALSE, error values, formula results,
  rich and inline strings (without phonetic runs).
- Encrypted workbooks and `.xls` (OLE compound files) are reported as unsupported. A sheet beyond
  the cell/text limits is shown partly, with a note in Properties.

### Parquet (`parparquet.cpp`)
- The footer is decoded with a small Thrift compact-protocol reader (`CThrift`). Leaf columns are
  shown with dotted names (`s.a`); `CPqLeaf` keeps the physical/logical type and the maximum
  definition and repetition levels.
- Row groups are decoded one at a time when their rows are fetched (the last one is kept), into
  typed arrays with a per-row value index; dictionary strings are not copied.
- Codecs: uncompressed, Snappy and LZ4_RAW (small built-in decoders), GZIP (host zlib), ZSTD
  (vendored zstd). LZO, BROTLI and Hadoop-framed LZ4 are reported in the affected column's cells.
- Encodings: PLAIN, dictionary, RLE/bit-packed hybrid, DELTA_BINARY_PACKED,
  DELTA_LENGTH_BYTE_ARRAY, DELTA_BYTE_ARRAY, BYTE_STREAM_SPLIT; data pages v1 and v2.
- Display: dates, times, timestamps (milli/micro/nano, and legacy INT96), decimals of any width,
  unsigned integers, floats with the shortest text that reads back as the same value, UUIDs,
  FLOAT16, strings, and binary as text when it is valid UTF-8, otherwise hex.
- **Lists and maps** (`CNestedBuilder`): each leaf column inside a repeated group is rebuilt per
  row from its repetition and definition levels: `[1, 2]`, `[["a"], []]`, `null` for a missing
  element, strings quoted as in JSON. A row whose top-level list is missing is an empty cell. Map
  keys and values are separate leaves, so each shows as a list. Rows may span pages (v1). Row text
  is capped at 4096 bytes.
- A column that cannot be read shows the reason in its cells instead of failing the whole file.

### Untrusted input
All new parsers treat the file as hostile: reads are bounds-checked; scanning of JSON and
skipping of Thrift structures is iterative or depth-limited (no stack overflow from deep nesting);
sizes from the file (ZIP entries, Parquet pages, row groups, DELTA blocks, level counts) are
capped before allocating; XmlLite runs with DTDs prohibited and a depth limit; decompressed output
per ZIP entry is capped; allocation failures while decoding a Parquet column are caught and shown
in that column.

### How the parsers were tested
Each new parser was compiled into a standalone harness (stub precompiled header, the real
`sqlite.dll` / vendored zlib / zstd) with Debug run-time checks (`/RTCsuc`, reports routed to
stderr), and every cell was compared with an independent dump: SQLite via Python's `sqlite3`,
JSON via generated expectations, Excel via hand-written workbooks with Python-computed values,
Parquet via pyarrow 24 and polars files (all codecs, both page versions, all encodings, nested
lists/maps). Random and backward row access was checked against sequential reads. Robustness
inputs: truncated files, damaged headers and footers, XXE and deep-nesting XML, 200,000-deep JSON
nesting, and 300 randomly corrupted Parquet files. None of this has run inside Salamander's UI
yet: menus, the Select Table dialog, Properties and F3 registration need a manual check.

---

## 5. Dependency on the Salamander host (exhaustive)

These calls were found with grep over `*.cpp` in the plugin. This list sets the scope of any
standalone port (see [11-dbviewer-standalone.md](11-dbviewer-standalone.md)).

### `CSalamanderGeneralAbstract` (33 distinct methods of the 255 in the interface)
| Group | Methods | Standalone replacement |
|---|---|---|
| UI helpers | `SalMessageBox`, `MultiMonCenterWindow`, `MultiMonEnsureRectVisible`, `MultiMonGetClipRectByRect`, `GetIconLRFlags`, `CanUse256ColorsBitmap`, `GetMouseWheelScrollLines`, `GetMouseWheelScrollChars` | `MessageBox`, `MonitorFromRect` / `GetMonitorInfo`, `SystemParametersInfo(SPI_GETWHEELSCROLL*)`. All small |
| Strings / memory | `LoadStr`, `DupStr`, `Free`, `PrintDiskSize`, `GetErrorText` | `LoadString`, `_strdup` / `free`, `StrFormatByteSize`, `FormatMessage` |
| Files / dialogs | `SafeGetOpenFileName`, `SalGetFileSize` | `GetOpenFileName` (or `IFileOpenDialog`), `GetFileSizeEx` |
| Clipboard | `CopyTextToClipboard`, `CopyTextToClipboardW` | About 30 lines of `OpenClipboard` / `SetClipboardData` |
| Help | `SetHelpFileName`, `OpenHtmlHelp` | `HtmlHelp()` from `htmlhelp.lib`, or drop it |
| Config | `GetConfigParameter(SALCFG_SAVEHISTORY)` | A local flag |
| Search | `AllocSalamanderBMSearchData` / `Free…`, `AllocSalamanderREGEXPSearchData` / `Free…` | Reuse `src/common/moore.cpp` and `src/common/regexp.cpp` (GPL, same repo), or use `std::regex` / `std::boyer_moore_searcher` |
| Code pages | `EnumConversionTables`, `GetConversionTable`, `GetWindowsCodePage`, `RecognizeFileType` | **Hardest group.** Port `src/codetbl.cpp` (`CCodeTables`) together with the `convert/` tables, or replace the scheme with `MultiByteToWideChar(codepage)` plus a code-page picker. Only 8-bit CSV/DBF files need it |
| Panel file enumeration | `GetNextFileNameForViewer`, `GetPreviousFileNameForViewer`, `IsFileNameForViewerSelected`, `SkipOneActivateRefresh` | No panel exists in a standalone app. Enumerate the file's folder instead (`FindFirstFile`, sorted), or drop these commands |
| Compression | `GetSalamanderZLIB` (Excel ZIP entries, Parquet GZIP) | Link zlib directly (`src/common/dep/zlib`) behind the same small `CSalamanderZLIBAbstract` shape |

### `CSalamanderGUIAbstract` (12 methods) and the objects it creates
`CreateMenuBar` / `DestroyMenuBar`, `CreateMenuPopup` / `DestroyMenuPopup` (with
`MENU_TEMPLATE_ITEM` templates and *enablers*), `CreateToolBar` / `DestroyToolBar`,
`CreateGrayscaleAndMaskBitmaps`, `PrepareToolTipText`, `ArrangeHorizontalLines`, `AttachButton`,
`GetWindowFontHeight`, `DisableWindowVisualStyles`. Salamander implements these controls itself
(`src/menubar.cpp`, `src/toolbar*.cpp`, roughly 7k lines that depend on core globals). A
standalone app should **replace** them with a native `HMENU` plus a comctl32 toolbar. The enabler
model (`DWORD Enablers[vweCount]`) maps directly onto `EnableMenuItem` / `TB_ENABLEBUTTON` in a
single `UpdateEnablers()` function.

### Other host dependencies
- `utils\sqlite.dll` next to `salamand.exe` (located with `GetModuleFileName(NULL)`): a
  standalone app ships its own copy or links SQLite statically.
- `CSalamanderPluginEntryAbstract`: entry-time only (`GetVersion`, `LoadLanguageModule`,
  `SetBasicPluginData`, and so on).
- `CSalamanderConnectAbstract::AddViewer`: registration only.
- `CSalamanderRegistryAbstract`: `OpenKey`, `CreateKey`, `GetValue`, `SetValue`, `GetSize`,
  `ClearKey`, `CloseKey`. These map one-to-one onto `Reg*` calls under
  `HKCU\Software\<App>\DBViewer`.
- `CSalamanderDebugAbstract` through `dbg.h`: `TRACE_*`, `CALL_STACK_MESSAGE*`,
  `SetThreadNameInVCAndTrace`, and `CThreadQueue` (`CallWithCallStack`, `TraceAttachThread`).
  These can be compiled out or replaced with a 20-line header.

### Already host-independent
- `dbflib/` uses only the CRT and is fully standalone.
- `csvlib/` uses only the CRT and Win32, plus `arraylt.h` (`TDirectArray`, header-only).
  `spl_com.h` is included only for types and macros.
- The JSON, Excel, Parquet and ZIP code uses only the CRT, Win32, XmlLite and the STL apart from
  `LoadStr`, `PrintDiskSize` (Properties) and the zlib interface pointer.
- `winliblt.*` (`CWindow`, `CDialog`, `CTransferInfo`) is plain Win32. Its only host link is the
  optional help callback.
- The grid code (`renmain.cpp`, `renpaint.cpp`, `data.cpp`) and the parser adapters are plain GDI
  and Win32 apart from the calls listed above.

---

## 6. Known limitations and quirks
- **ANSI file names.** The plugin receives `char*` paths with `MAX_PATH`. The new parsers convert
  them to UTF-16 before opening (`CreateFileW`), but a path that does not survive the ANSI code
  page, or a long path, still fails before it reaches them. Table and sheet names outside the code
  page show as `?` in the Select Table dialog and the title (the dialogs are ANSI).
- **Record counts are `DWORD`.** CSV indexing reads the whole file at open, on the viewer thread.
  Excel sheets and Parquet row groups are parsed completely when shown; very large ones are
  capped (Excel: shown partly; Parquet: an error in the column cells).
- **SQLite:** opening is read-only, but a database in WAL mode whose `-shm` file cannot be
  created (read-only folder) may fail to open. Jumping far into a view reads it from the start.
- **JSON:** at most 1000 columns; a `.json` file that is really pretty-printed concatenated
  objects is shown line by line.
- **Excel:** no `.xls`, `.xlsb` or `.ods`; columns are letters (the header row is a normal row);
  merged cells and hidden rows are not reflected.
- **Parquet:** no LZO, BROTLI or Hadoop-framed LZ4; map keys and values are separate list
  columns; row text of nested columns is cut at 4096 bytes; schemas nested deeper than 16 lists
  are refused; external column chunks (data in other files) are not read.
- Some features are stubbed or commented out: sorting, hiding deleted records, record view, cell
  editing (`OnEditCell`), and part of the enabler mechanism (see the TODO at the top of
  `dbviewer.cpp`).
- `CM_FILE_LAST` in the menu template uses the `vweFirstFile` enabler (`dbviewer.cpp`, the
  `IDS_MENU_FILE_LAST` line). This looks like a copy-paste slip.
- Configuration globals are shared across viewer threads without synchronization.
- The translations of the new strings are machine translations (state 0 in the `.slt` files);
  native speakers should review them in Translator. `.slt` files are positional: they must list
  exactly the English module's dialogs and strings, in resource order (see
  `src/translator/trldata.cpp`, the SLT import).
