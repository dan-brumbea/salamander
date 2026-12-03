# Can DBViewer become a standalone application?

**Short answer: yes, and it is a moderate amount of work.** DBViewer is one of the cleanest
plugins to extract:

- Its two format engines (`dbflib`, `csvlib`) already have no dependency on Salamander.
- Its window code is built on `winliblt` (plain Win32).
- It talks to the host through **about 45 calls** across six interfaces, all listed in
  [10-dbviewer-plugin.md §5](10-dbviewer-plugin.md#5-dependency-on-the-salamander-host-exhaustive).

> Update (`dbviewer/formats` branch): the SQLite, JSON, Excel and Parquet parsers add two host
> dependencies, both easy to replace: `SalGeneral->GetSalamanderZLIB()` (link zlib directly) and
> Salamander's `utils\sqlite.dll` (ship or link SQLite). XmlLite and the vendored zstd come with
> Windows and the plugin. See [10-dbviewer-plugin.md §5](10-dbviewer-plugin.md#5-dependency-on-the-salamander-host-exhaustive).

Only two areas take real work:

1. **The menu bar and toolbar.** Salamander implements these custom controls itself in the core.
2. **Code-page conversion.** DBViewer relies on Salamander's `convert/` tables and its code-page
   recognizer.

Everything else maps to a few lines of Win32 each.

---

## Options

### Option A: Generic "viewer plugin host" EXE that loads the unmodified `dbviewer.spl`
Write a small EXE that implements the Salamander SDK interfaces, calls `LoadLibrary` on
`dbviewer.spl`, calls `SalamanderPluginEntry` and then `ViewFile(...)`, and waits for the
returned lock or window.

- **Pros:** No changes to plugin code. It keeps tracking upstream automatically. The same host
  could later run other viewer plugins such as `peviewer` or `mmviewer`.
- **Cons:**
  - Every abstract interface needs a full, ABI-compatible implementation:
    `CSalamanderGeneralAbstract` alone has **255** pure virtuals, plus GUI 23, Debug 14,
    PluginEntry 12, Connect 15, Registry 9. Stubs can be generated from `spl_*.h`.
  - The **menu bar, popup, and toolbar objects (73 virtuals) must really work**. The core
    implementation in `src/menubar.cpp` and `src/toolbar*.cpp` includes the core's `precomp.h`
    and `mainwnd.h`, so lifting it out is non-trivial.
  - The host must also pass the `LAST_VERSION_OF_SALAMANDER` check and load the `.slg`.
- **Effort:** highest of the three. It pays off only if you want *several* plugins standalone.

### Option B: Same sources, second build target (recommended MVP)
Add a project such as `src/plugins/dbviewer/vcxproj/dbviewer_app.vcxproj`. It compiles the
existing plugin `.cpp` files plus three new files:

| New file | Contents |
|---|---|
| `standalone/main.cpp` | `WinMain`. Parses the command line (file path), sets up the globals that `SalamanderPluginEntry` would normally set (`SalGeneral`, `SalamanderGUI`, `SalamanderDebug`, `HLanguage = hInstance`, `DLLInstance = hInstance`), calls `InitViewer()`, loads config from `HKCU\Software\OpenSalamander\DBViewerApp`, and calls `ViewFile`. Or it creates the `CViewerWindow` on the main thread and runs the message loop. Saves config on exit |
| `standalone/host_general.cpp` | `class CStandaloneGeneral : public CSalamanderGeneralAbstract`. Generated stubs for all 255 methods (each does `TRACE_E("not implemented"); return 0;`), with real bodies for the **32 used** methods. Search objects wrap `src/common/moore.cpp` and `src/common/regexp.cpp` |
| `standalone/host_gui.cpp` | Either a minimal implementation of the 12 GUI calls plus menu/toolbar objects backed by **native `HMENU` + comctl32 toolbar**, or (simpler) code that is `#ifdef DBVIEWER_STANDALONE`'d inside `CViewerWindow` so it creates a native menu and toolbar directly |

Plugin source changes: a handful of `#ifdef DBVIEWER_STANDALONE` blocks, mostly in
`dbviewer.cpp` (`InsertMenuBand`, `InsertToolBarBand`, `FillToolBar`, `UpdateEnablers`, the
popup-menu handling) and in the `CRendererWindow::OnContextMenu` popup. Everything else compiles
unchanged.

- Link the language resources (`lang/lang.rc`) straight into the EXE, so no `.slg` is needed.
- **Pros:** One source of truth. Bug fixes flow both ways. A few days to a first working build.
- **Cons:** Carries Salamander-isms such as ANSI paths and `TDirectArray`. Generated stubs are
  noise, though they are mechanical.

### Option C: Fork and modernize
Copy the plugin into its own project or repo and remove the SDK completely. Use a native
menu and toolbar, call Win32 directly in place of `SalGeneral`, and switch to Unicode (`wchar_t`
paths, `_wfopen`). This is also the right time to fix the scale limits: 64-bit row counts, a
background CSV indexer with progress, and `_fseeki64` in `dbflib`.

- **Pros:** Cleanest result and the best base for new features (sorting, filtering, export,
  more formats such as SQLite, Parquet, or XLSX).
- **Cons:** Diverges from upstream. It is the most rewriting, though still bounded at about
  9.5k lines.

### Recommendation
Start with **Option B**. It proves the app works with the least risk and keeps the plugin
intact. If the standalone app then grows its own roadmap, move to **Option C** and use the
Option B build as the reference behaviour. Choose **Option A** only if the goal becomes "run many
Salamander viewer plugins outside Salamander".

---

## Work breakdown for Option B

| # | Task | Notes | Size |
|---|---|---|---|
| 1 | New `dbviewer_app.vcxproj` (x64 and x86, Debug and Release) | Base it on `dbviewer.vcxproj`. Change `ConfigurationType` to `Application` and the subsystem to Windows. Add `DBVIEWER_STANDALONE`. Add `lang/lang.rc` to the resources. Drop the `.def` | S |
| 2 | `WinMain` and lifetime | Command line `dbviewer.exe [file]`. With no file, open an empty window (the File→Open path already handles this). Single-threaded: create the window directly and skip `CThreadQueue` | S |
| 3 | Settings store | A small `CSalamanderRegistryAbstract` implementation over `RegCreateKeyEx` / `RegQueryValueEx`, so `LoadConfiguration` / `SaveConfiguration` are reused as they are | S |
| 4 | `CStandaloneGeneral` | Stub generator script (parse `virtual … WINAPI Name(...) = 0;` in `spl_gen.h`) plus 32 real methods. Detail below | M |
| 5 | Search | Wrap `src/common/moore.cpp` (Boyer-Moore) and `regexp.cpp` behind `CSalamanderBMSearchData` and `CSalamanderREGEXPSearchData` | S–M |
| 6 | Code pages | **Phase 1:** Windows code pages only. `EnumConversionTables` lists a fixed set (1250/1251/1252/437/850/852/KOI8-R/ISO-8859-x). `GetConversionTable` builds the 256-byte table through `MultiByteToWideChar` and `WideCharToMultiByte`. `RecognizeFileType` returns "unknown". **Phase 2:** port `src/codetbl.cpp` (`CCodeTables`) and ship `convert/` for full parity, including auto-detection | M (phase 2: M–L) |
| 7 | Native menu and toolbar | Build an `HMENU` from `MenuTemplate[]`, which is already data. Build a comctl32 toolbar from `ToolBarButtons[]`, reusing `res/tb16.bmp` / `tb256.bmp`. Translate `Enablers[]` into `EnableMenuItem` / `TB_ENABLEBUTTON` in `UpdateEnablers()`. Use `TrackPopupMenu` for the context menu | M |
| 8 | Prev/Next file | Implement `Get{Next,Previous}FileNameForViewer` by listing the current file's folder for `*.csv;*.dbf`, sorted by name. "Selected files" variants always fail, so those items stay disabled | S |
| 9 | Help | Ship `dbviewer.chm` and call `HtmlHelp()`, or hide the Help menu items | XS |
| 10 | `dbg.h` / traces | Either provide a no-op `CSalamanderDebugAbstract`, or compile with `TRACE_ENABLE` off. `CALL_STACK_MESSAGE` needs `Push`/`Pop` stubs | XS |
| 11 | Packaging | Shell "Open with" / file association (optional), an app icon (`res/main.ico` already exists), and an installer or zip | S |

Sizes: XS < ½ day, S ≈ ½–1 day, M ≈ 1–3 days, L ≈ a week. For one developer who knows Win32,
expect roughly **1.5–2.5 weeks** to reach parity with code-page phase 1.

### The 32 `CSalamanderGeneralAbstract` methods to implement for real
`SalMessageBox`, `LoadStr`, `DupStr`, `Free`, `PrintDiskSize`, `GetErrorText`,
`SafeGetOpenFileName`, `SalGetFileSize`, `CopyTextToClipboard`, `CopyTextToClipboardW`,
`SetHelpFileName`, `OpenHtmlHelp`, `GetConfigParameter`, `MultiMonCenterWindow`,
`MultiMonEnsureRectVisible`, `MultiMonGetClipRectByRect`, `GetIconLRFlags`,
`CanUse256ColorsBitmap`, `GetMouseWheelScrollLines`, `GetMouseWheelScrollChars`,
`AllocSalamanderBMSearchData`, `FreeSalamanderBMSearchData`,
`AllocSalamanderREGEXPSearchData`, `FreeSalamanderREGEXPSearchData`, `EnumConversionTables`,
`GetConversionTable`, `GetWindowsCodePage`, `RecognizeFileType`, `GetNextFileNameForViewer`,
`GetPreviousFileNameForViewer`, `IsFileNameForViewerSelected`, `SkipOneActivateRefresh`
(a no-op).

The core implementations of most of these are thin wrappers in `src/zip.cpp`
(`CSalamanderGeneral::…`) that forward to functions elsewhere in the core. Read them before
writing the standalone versions.

---

## Risks and open questions
- **License.** The code is GPL-2.0-or-later, so a standalone binary must also be distributed
  under the GPL, with source. Third-party notices are in `doc/third_party.txt`. Check them if you
  reuse `regexp.cpp`, `moore.cpp`, or any `src/common/dep` code.
- **Vtable ABI (Option A only).** Loading a prebuilt `.spl` requires that the host's interface
  layouts match the SDK headers exactly. Build both with the same headers and compiler.
- **Code-page parity.** Users of the plugin may rely on Salamander's auto-detection for
  Central-European and Cyrillic DOS/Mac encodings. Phase 1 drops that. Decide whether that is
  acceptable.
- **Scale.** The CSV engine indexes the whole file at open time, on the UI thread, with
  `DWORD` row counts. As a standalone app it will probably be judged on large files, so plan the
  Option C improvements (background indexing, progress, cancel) early if that matters.
- **Unicode paths.** File paths are ANSI `char*` throughout. A standalone app launched from
  Explorer with a non-ANSI path will fail to open the file. A quick mitigation in Option B is to
  convert the incoming wide path to its 8.3 short name. The proper fix is in Option C.
- **Translations.** `translations/*/dbviewer.slt` drive the `.slg` language DLLs. The standalone
  app can either embed English only, or keep loading `.slg` files with `LoadLibraryEx(...,
  LOAD_LIBRARY_AS_DATAFILE)` and set `HLanguage` to the result.

## Suggested first spike (half a day)
1. Copy `dbviewer.vcxproj` to `dbviewer_app.vcxproj` and make it an EXE.
2. Add `main.cpp` with a generated `CStandaloneGeneral` in which **every** method traces and
   returns 0. Also add no-op Debug and Registry implementations, and set `SalamanderGUI` to an
   object whose `Create*` methods return `NULL`.
3. Guard the menu and toolbar creation in `CViewerWindow::WM_CREATE` against `NULL`. Open a
   `.dbf` from the command line.
4. With the grid working, the trace log lists exactly which stubs are hit at runtime. That list is
   the implementation backlog.
