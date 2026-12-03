# DBViewer plugin: deep dive

DBViewer ("Database Viewer") is a read-only viewer plugin for **dBase/FoxPro `.dbf`** files and
**CSV / delimited text** files. Salamander opens it from the **View** command (F3) for `*.csv;*.dbf`.
It shows the data in a custom-drawn grid with column selection, find (plain text or regex),
bookmarks, copy to clipboard, and code-page conversion.

| | |
|---|---|
| Location | `src/plugins/dbviewer/` |
| Size | about 7.6k lines of plugin code, plus about 1.9k lines in `csvlib/` and `dbflib/` |
| Output | `dbviewer.spl` (a DLL), `lang/dbviewer.slg` (English resources), `dbviewer.chm` (help) |
| Exports | `SalamanderPluginEntry`, `SalamanderPluginGetReqVer` (`dbviewer.def`) |
| Plugin type | Viewer only (`FUNCTION_VIEWER \| FUNCTION_LOADSAVECONFIGURATION \| FUNCTION_CONFIGURATION`) |
| Translations | `translations/<lang>/dbviewer.slt` (10 languages) |

---

## 1. Source map

| File | Lines | Responsibility |
|---|---|---|
| `dbviewer.cpp` / `dbviewer.h` | 1735 / 153 | Plugin entry point, `CPluginInterface`, configuration load/save, `ViewFile`, viewer thread, the top-level `CViewerWindow` (rebar, menu bar, toolbar, command dispatch, enablers) |
| `renmain.cpp` / `renderer.h` | 2023 / 352 | `CRendererWindow`: the grid control. Handles scrolling, hit testing, selection (`CSelection`), bookmarks (`CBookmarkList`), mouse and keyboard input, find, clipboard copy, code-page detection and conversion |
| `renpaint.cpp` | 399 | Grid painting: the header row (`PaintTopMargin`) and the body (`PaintBody`), with deleted and bookmark icons |
| `data.cpp` / `data.h` | 352 / 127 | `CDatabase`: the view model between the grid and the parser. It holds columns (`CDatabaseColumn`), visibility, widths, and the opened file name |
| `parser.cpp` / `parser.h` | 1158 / 177 | `CParserInterfaceAbstract` plus the two adapters `CParserInterfaceDBF` and `CParserInterfaceCSV`. Also field formatting (dates, numbers, memo) and `IsUTF8Encoded` |
| `dialogs.cpp` / `dialogs.h` | 865 / 185 | Dialogs: Go To, CSV Options, Properties, Configuration, Columns (Fields), Find |
| `csvlib/` | 909 + 164 | CSV engine. `CCSVParser<char\|wchar_t>` and `CCSVParserUTF8`. Detects the separator, text qualifier, and header row; indexes row offsets |
| `dbflib/` | 662 + 211 | xBase engine `cDBF`: dBase II/III/IV/5/7 and FoxPro headers, memo files (`.dbt` / `.fpt`) |
| `const.h` | 25 | Private `WM_APP` messages and global externs |
| `precomp.h` | 39 | PCH. Pulls in the Salamander SDK (`spl_*.h`), `dbg.h`, `arraylt.h`, `winliblt.h` |
| `dbviewer.rc` / `.rh` / `.rh2` | | Language-independent resources: accelerators, icons, cursors, toolbar bitmaps (`res/`) |
| `lang/lang.rc` / `lang.rh` | | Language-dependent resources: strings and 6 dialogs. Compiled into the `.slg` |
| `help/` | | HTML Help sources (`dbviewer.hhp`, 18 topics) |
| `vcxproj/` | | `dbviewer.vcxproj`, `lang_dbviewer.vcxproj`, and `.props` files. These import `src/plugins/shared/vcxproj/plugin_*.props` |

The project also compiles three shared files from `src/plugins/shared/`: `auxtools.cpp`
(`CWindowQueue`, `CThreadQueue`), `dbg.cpp` (TRACE and call-stack support), and `winliblt.cpp`
(the lightweight `CWindow` / `CDialog` framework).

### Building just this plugin
```
set OPENSAL_BUILD_DIR=D:\Build\OpenSal\
msbuild src\plugins\dbviewer\vcxproj\dbviewer.vcxproj /p:Configuration=Debug /p:Platform=x64 /m
```
The trailing backslash in `OPENSAL_BUILD_DIR` is required. The MSBuild platform name for 32-bit
is `Win32`, not `x86`. Output goes to
`%OPENSAL_BUILD_DIR%salamander\Debug_x64\plugins\dbviewer\dbviewer.spl`, and the language DLL goes
to `...\lang\english.slg`. A Debug x64 build of this plugin takes about 5 s. See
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

CPluginInterface::Connect      → AddViewer("*.csv;*.dbf")
CPluginInterface::Load/SaveConfiguration → registry via CSalamanderRegistryAbstract
CPluginInterfaceForViewer::ViewFile(name, rect, …, enumFilesSourceUID, index)
   └─ ThreadQueue.StartThread(ViewerThreadBody)   ← one thread + message loop per window
         └─ CViewerWindow (top-level, CWindow from winliblt)
               ├─ Rebar ─┬─ CGUIMenuBarAbstract   (Salamander custom menu bar)
               │         └─ CGUIToolBarAbstract   (Salamander custom toolbar)
               └─ CRendererWindow (child, custom-painted grid)
                     └─ CDatabase
                           └─ CParserInterfaceAbstract*
                                 ├─ CParserInterfaceDBF → cDBF (dbflib)
                                 └─ CParserInterfaceCSV → CCSVParser<T> / CCSVParserUTF8 (csvlib)
```

### Threading model
- `ViewFile` runs on Salamander's main thread. It packs its arguments into a `CTVData`, starts a
  new thread through `CThreadQueue`, and waits on an event until the window is created. It then
  returns `Success` to Salamander.
- Each viewer window has its own thread and `GetMessage` loop. That loop also routes
  `MenuBar->IsMenuBarMessage` and `TranslateAccelerator`.
- `CWindowQueue ViewerWindowQueue` tracks all open windows. The plugin uses it to broadcast
  configuration changes (`WM_USER_VIEWERCFGCHNG`), history clears, and setting changes. It also
  uses it to close every window when the plugin is released (`CPluginInterface::Release`).
- Configuration globals (`CfgLogFont`, `CfgDefaultCSV`, and others) are shared by all viewer
  threads without locking. In practice they are written only from dialogs and on `WM_DESTROY`.

### File-open pipeline (`CRendererWindow::OpenFile` → `CDatabase::Open`)
1. The DBF parser is always tried first. If `cDBF` rejects the header, the plugin falls back to CSV.
   **The extension is not used to pick the parser.**
2. CSV path (`CParserInterfaceCSV::OpenFile`):
   - Checks for a BOM. UTF-16 LE/BE selects `CCSVParser<wchar_t>`. A UTF-8 BOM, or the
     `IsUTF8Encoded` heuristic over the first `UTF8_DETECT_BUF_SIZE` bytes, selects
     `CCSVParserUTF8`. Anything else selects `CCSVParser<char>`.
   - `CCSVConfig` (per window, initialized from `CfgDefaultCSV`) chooses either automatic
     detection or fixed values for the separator (`\t ; , space` or a custom character), the
     qualifier (`" '` or none), and whether the first row holds column names.
   - The constructor reads the **whole file once** and stores each row's start offset in
     `TDirectArray<__int64> Rows`. It also records the maximum width of each column.
     `FetchRecord(i)` then `fsetpos`es to that offset and parses one row.
3. DBF path: `cDBF` parses the version-specific header into the format-independent
   `_dbf_header` and `_dbf_field`, and opens `.dbt`/`.fpt` memo files when they exist.
   `FetchRecord` seeks `headerSize + i*recordSize`. Field formatting (dates, logicals, FoxPro
   currency/datetime/int, dBase 7 timestamps and doubles, memo dereference) happens in
   `CParserInterfaceDBF::GetCellText`.
4. `CDatabase::Open` builds the `Columns` array from the parser's field info and sizes each
   column with `GetTextExtentPoint32` on the current font.
5. Encoding: Unicode files show as `UTF-8` / `UTF-16`. For 8-bit files, when **Auto Select** is
   on, `RecognizeCodePage()` samples up to 100 rows (about 10 KB), calls Salamander's
   `RecognizeFileType` to guess the code page, and then gets a 256-byte translation table from
   `GetConversionTable` (tables come from `convert/*/convert.cfg`). Otherwise the plugin applies
   the user's `DefaultCoding`.

### Rendering
- `CRendererWindow` is a hand-drawn virtual grid. Only visible rows are fetched (`TopIndex`,
  `RowsOnPage`, `XOffset`). Each painted row calls `Database.FetchRecord` and then
  `GetCellText` or `GetCellTextW` for each visible column. 8-bit text goes through
  `CodeCharacters()` (table lookup) before `TextOut`.
- Selection is a rectangular block (`CSelection` has a focus and an anchor). Click-and-drag
  auto-scrolls on a timer. Column widths can be dragged in the header. Column order and visibility
  are set in `CColumnsDialog`.
- Deleted DBF records show an icon in the left margin. Bookmarks show another icon.

### Features → code
| Feature | Where |
|---|---|
| Open, Refresh, Go To | `CRendererWindow::OnFileOpen`, `OnFileReOpen`, `OnGoto` (renmain.cpp) |
| Prev/Next/First/Last file in the panel | `CViewerWindow::WindowProc` `CM_FILE_*`. Uses `SalGeneral->Get{Next,Previous}FileNameForViewer` and `IsFileNameForViewerSelected` |
| Find / Find next / prev | `CViewerWindow::OnFind` → `CRendererWindow::Find`. Uses Salamander's Boyer-Moore (`CSalamanderBMSearchData`) or regex (`CSalamanderREGEXPSearchData`) objects |
| Copy | `CRendererWindow::CopySelectionToClipboard`: tab-separated, ANSI or Unicode |
| Fields (columns) | `CColumnsDialog` |
| CSV options | `CCSVOptionsDialog`. Reopens the file with the new `CCSVConfig` |
| Properties | `CPropertiesDialog` → `parser->GetFileInfo(hEdit)` |
| Convert menu | `CViewerWindow::InitCodingSubmenu`, which enumerates Salamander conversion tables |
| Full screen | `CM_FULLSCREEN` in `CViewerWindow::WindowProc` |
| Configuration | `CConfigurationDialog`: font, save window position, CSV defaults |

### Persisted configuration (stored under the plugin's registry key by Salamander)
`Version`, `Use Custom Font`, `LogFont` (binary), `SavePosition`, `WindowPlacement` (binary),
`Auto Select`, `Default Coding`, `CSV Text Qualifier`, `CSV Value Separator`,
`CSV Value Separator Char`, `CSV First Row As Name`, and the `Find History\1..10` subkey.
Find history is saved only when Salamander's global `SALCFG_SAVEHISTORY` is on.

---

## 3. Dependency on the Salamander host (exhaustive)

These calls were found with grep over `*.cpp` in the plugin. This list sets the scope of any
standalone port.

### `CSalamanderGeneralAbstract` (32 distinct methods of the 255 in the interface)
| Group | Methods | Standalone replacement |
|---|---|---|
| UI helpers | `SalMessageBox`, `MultiMonCenterWindow`, `MultiMonEnsureRectVisible`, `MultiMonGetClipRectByRect`, `GetIconLRFlags`, `CanUse256ColorsBitmap`, `GetMouseWheelScrollLines`, `GetMouseWheelScrollChars` | `MessageBox`, `MonitorFromRect` / `GetMonitorInfo`, `SystemParametersInfo(SPI_GETWHEELSCROLL*)`. All small |
| Strings / memory | `LoadStr`, `DupStr`, `Free`, `PrintDiskSize`, `GetErrorText` | `LoadString`, `_strdup` / `free`, `StrFormatByteSize`, `FormatMessage` |
| Files / dialogs | `SafeGetOpenFileName`, `SalGetFileSize` | `GetOpenFileName` (or `IFileOpenDialog`), `GetFileSizeEx` |
| Clipboard | `CopyTextToClipboard`, `CopyTextToClipboardW` | About 30 lines of `OpenClipboard` / `SetClipboardData` |
| Help | `SetHelpFileName`, `OpenHtmlHelp` | `HtmlHelp()` from `htmlhelp.lib`, or drop it |
| Config | `GetConfigParameter(SALCFG_SAVEHISTORY)` | A local flag |
| Search | `AllocSalamanderBMSearchData` / `Free…`, `AllocSalamanderREGEXPSearchData` / `Free…` | Reuse `src/common/moore.cpp` and `src/common/regexp.cpp` (GPL, same repo), or use `std::regex` / `std::boyer_moore_searcher` |
| Code pages | `EnumConversionTables`, `GetConversionTable`, `GetWindowsCodePage`, `RecognizeFileType` | **Hardest group.** Port `src/codetbl.cpp` (`CCodeTables`) together with the `convert/` tables, or replace the scheme with `MultiByteToWideChar(codepage)` plus a code-page picker |
| Panel file enumeration | `GetNextFileNameForViewer`, `GetPreviousFileNameForViewer`, `IsFileNameForViewerSelected`, `SkipOneActivateRefresh` | No panel exists in a standalone app. Enumerate the file's folder instead (`FindFirstFile`, sorted), or drop these commands |

### `CSalamanderGUIAbstract` (12 methods) and the objects it creates
`CreateMenuBar` / `DestroyMenuBar`, `CreateMenuPopup` / `DestroyMenuPopup` (with
`MENU_TEMPLATE_ITEM` templates and *enablers*), `CreateToolBar` / `DestroyToolBar`,
`CreateGrayscaleAndMaskBitmaps`, `PrepareToolTipText`, `ArrangeHorizontalLines`, `AttachButton`,
`GetWindowFontHeight`, `DisableWindowVisualStyles`. Salamander implements these controls itself
(`src/menubar.cpp`, `src/toolbar*.cpp`, roughly 7k lines that depend on core globals). A
standalone app should **replace** them with a native `HMENU` plus a comctl32 toolbar. The enabler
model (`DWORD Enablers[vweCount]`) maps directly onto `EnableMenuItem` / `TB_ENABLEBUTTON` in a
single `UpdateEnablers()` function.

### Other host interfaces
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
- `winliblt.*` (`CWindow`, `CDialog`, `CTransferInfo`) is plain Win32. Its only host link is the
  optional help callback.
- The grid code (`renmain.cpp`, `renpaint.cpp`, `data.cpp`) and the parser adapters are plain GDI
  and Win32 apart from the calls listed above.

---

## 4. Known limitations and quirks (useful for a port)
- **ANSI only.** File names are `char*` and the plugin opens them with `fopen` and `MAX_PATH`.
  Paths containing characters outside the active code page, and long paths, will fail.
- **Record counts are `DWORD` / `int`.** The CSV index holds one `__int64` per row in memory.
  Multi-GB CSVs take a full scan and a lot of RAM at open time. Nothing is loaded lazily or on a
  background thread, so the UI blocks while the file opens.
- `dbflib` seeks with `fseek(long)`, which limits DBF files to under 2 GB.
- The parser is chosen by content rather than extension. Anything that is not a DBF is treated as CSV.
- Some features are stubbed or commented out: sorting, hiding deleted records, record view, cell
  editing (`OnEditCell`), and part of the enabler mechanism (see the TODO at the top of
  `dbviewer.cpp`).
- `CM_FILE_LAST` in the menu template uses the `vweFirstFile` enabler (`dbviewer.cpp`, the
  `IDS_MENU_FILE_LAST` line). This looks like a copy-paste slip.
- Configuration globals are shared across viewer threads without synchronization.
