# 06 - Common Libraries (`src/common`, `src/common/dep`, `src/plugins/shared`)

Scope: the shared C++ infrastructure that sits under the core (`salamand.exe`), the helper executables and the
plugins: diagnostics (TRACE / HANDLES / MESSAGES / heap), containers, window framework, string helpers and vendored
third-party libraries. Paths are relative to the repo root. Build-flag facts come from
`src/vcxproj/sal_*.props` and `src/plugins/shared/vcxproj/plugin_*.props` (see doc 05).

## 1. The big picture: two parallel worlds

| | Core + helper exes | Plugins (`.spl` DLLs) |
|---|---|---|
| Source of shared code | `src/common/*` (compiled directly into each exe) | `src/plugins/shared/*` (SDK + "light" variants, compiled into each plugin) |
| Trace / call-stack | `common/trace.*` (own pipe to Trace Server); core call-stack in `src/callstk.*` | `shared/dbg.*`: macros that forward through `CSalamanderDebugAbstract` (`SalamanderDebug->TraceI/E/...`, `Push/Pop`) so output flows through the core's connection |
| Handle tracking | `common/handles.*`, macro `HANDLES_ENABLE` | `shared/mhandles.*`, macro `MHANDLES_ENABLE` |
| Containers | `common/array.h` | `shared/arraylt.h` (subset) |
| Window framework | `common/winlib.*` + `sheets.*` (TCHAR-based, global `HInstance`) | `shared/winliblt.*` ("light", ANSI `char`, per-plugin window class names) |
| Message boxes | `common/messages.*` (`MESSAGE_E(...)`) | embedded minimal MESSAGES module inside `shared/mhandles.cpp` |
| Strings | `common/str.*`, `strutils.*` | `shared/lukas/str.*` for plugins that need it (filecomp, renamer); otherwise plain CRT/WinAPI + `auxtools` |
| OOM handling | `common/allochan.*` | nothing in `shared/` replaces `new` or installs a new-handler (plugins simply use the CRT allocator) |
| Heap leak checks | `common/heap.*` (Debug) | plugins register DLLs via `SalamanderDebug->AddModuleWithPossibleMemoryLeaks(path)` (used by ftp, pictview, unchm) |

Plugins never reference `src/common` in their vcxproj/props (verified: no `common\` include path in any plugin
project); the core exposes zlib/bzip2/crypto to plugins through the SDK headers `spl_zlib.h`, `spl_bzip2.h`,
`spl_crypt.h` (`CSalamanderCryptAbstract`) instead of having each plugin link them.

### Which executable compiles which `src/common` module (from the vcxproj files)

| Module | salamand | tserver | translator | salmon | others |
|---|---|---|---|---|---|
| `allochan array handles heap messages trace winlib` | yes | yes | yes | yes | - |
| `str` | yes | - | yes | yes | - |
| `strutils` | yes | yes | - | - | - |
| `multimon`, `sheets` | yes | yes | - | - | - |
| `moore`, `regexp` | yes | - | - | - | - |
| `dib` | - | yes | - | - | - |
| `lstrfix.cpp` / `lstrfix.c` | - | `.cpp` | `.cpp` | `.cpp` | `.cpp`: salopen, salspawn, sqlite; `.c`: setup, remove, salextx86/x64 |
| `ms_init.cpp` | own copy `src/ms_init.cpp` | own copy | own copy | `common/ms_init.cpp` | - |
| `crc32.cpp` | **not compiled by any project** (zip plugin / zip2sfx / sfxmake have private `crc32.cpp`; core has `UpdateCrc32` in `src/salamdr1.cpp`) | | | | |

## 2. Build-flag matrix (debug vs release behaviour)

Flags are set in the property sheets; the headers `#ifdef` on them.

| Macro | Effect | Core Debug | Core Release | Plugin Debug | Plugin Release |
|---|---|---|---|---|---|
| `TRACE_ENABLE` | TRACE_* send to Trace Server; else compile to empty | on | off | on | off |
| `MULTITHREADED_TRACE_ENABLE` | thread-id remap; `CreateThread`/`_beginthreadex` are macro-redirected | on | off | - | - |
| `TRACE_TO_FILE` | also log to a file in TEMP (needs TRACE_ENABLE) | off | off | - | - (set only for tserver Debug) |
| `HANDLES_ENABLE` / `MHANDLES_ENABLE` | handle/GDI/registry leak tracking | on (`HANDLES_ENABLE` + `MULTITHREADED_HANDLES_ENABLE`) | off | on (`MHANDLES_ENABLE`) | off |
| `MESSAGES_DEBUG` / `MESSAGES_DISABLE` | prefix `file:line`, enable `DMESSAGE_*` / compile MESSAGE_* out | DEBUG on | DISABLE on | n/a | n/a |
| `__DEBUG_WINLIB` | extra WinLib consistency checks | on | off | - | - |
| `_DEBUG` | array index checks (`__ARRAY_DEBUG` equivalent), `common/heap.cpp` active, `new` redefined with file/line | on | off | on | off |
| `_CRTDBG_MAP_ALLOC` | CRT leak reports with source locations | on | off | on | off |
| `SAFE_ALLOC` | drop NULL-after-allocation checks (relies on allochan) | on | on | not defined | not defined |
| `INSIDE_SALAMANDER` | SDK headers switch to core-side declarations | on | on | off | off |
| `INSIDE_SPL` | `common/str.cpp` variant for plugins (uses `spl_base.h` + `dbg.h`) | - | - | (no plugin project compiles it) | |
| `STR_DISABLE`, `HEAP_DISABLE`, `ALLOCHAN_DISABLE`, `MESSAGES_DISABLE` | opt a module out (e.g. `zip2sfx` sets `HEAP_DISABLE;STR_DISABLE;MESSAGES_DISABLE`) | | | | |

Consequences to remember when writing code:
- In Release, `TRACE_I/W/E(...)` expand to an empty inline call: **arguments are not evaluated** - never put side
  effects inside them.
- `TRACE_C(...)` is the "crash" trace: in Debug it reports to the Trace Server then writes to NULL (`*(int*)NULL = 0x666`);
  in Release (even without TRACE_ENABLE) it still performs the NULL write, deliberately, so a bug report is generated
  by salmon with a usable call stack (comment in `src/common/trace.h`; `DebugBreak()` was rejected because it breaks stack reconstruction).
- In Release the `MESSAGE_*` macros vanish, and `rsc()/spf()/err()` are intentionally not declared: they may only be
  used inside macro arguments (`messages.h`, `MESSAGES_DISABLE` branch).
- `HANDLES(f(...))` becomes plain `::f(...)` in Release, so the wrapper costs nothing but must be kept syntactically valid.

## 3. Module reference (`src/common`)

### 3.1 `trace.h/.cpp` - TRACE macros and Trace Server client
- **Purpose**: stream-style diagnostics sent to the standalone Trace Server (`src/tserver`). Thread-safe (a critical section
  guards the shared stream); thread names/IDs via `MULTITHREADED_TRACE_ENABLE`.
- **Macros**: `TRACE_I` (info), `TRACE_W` (alias of `TRACE_I`), `TRACE_E` (error), `TRACE_C` (error + crash);
  `...W` variants take wide strings; `TRACE_MI/ME/MC(file, line, str)` take an explicit location; `TRACE_IT/ET/CT/...`
  pick ANSI/wide by `UNICODE`. `ConnectToTraceServer()`, `IsConnectedToTraceServer()`, `DisconnectFromTraceServer()`,
  `SetTraceProcessName(name)`, `SetTraceThreadName(name)`.
- **Usage**: stream syntax, e.g. `TRACE_E("CreateFile failed, err=" << GetLastError());`
  (`C__TraceStream` declares overloads for char, unsigned char, int, unsigned, float, double, __int64 and unsigned __int64; streaming a wide string into the ANSI macros, or `char*` into the `...W` ones, deliberately fails at link time - `trace.h` declares the unsupported `operator<<` overloads without a body).
- **Internals**: global `C__Trace __Trace`; `GlobalAlloc`-based stream buffers (no CRT heap, so it is safe during
  heap problems); connection = mutex + file mapping handshake, then a pipe (`TRACE_CLIENT_VERSION 7`).
  Last error is saved/restored around each trace. Must not be used from `DllMain` (documented deadlock).
- **Users**: core, tserver, translator, salmon. Plugins use the `dbg.h` equivalent.

### 3.2 `handles.h/.cpp` - HANDLES() resource tracking
- **Purpose**: wraps ~130 Win32 calls (`C__Handles` methods: CreateFile, CloseHandle, GetDC/ReleaseDC, CreateBitmap, RegOpenKeyEx,
  CreateThread, LoadLibrary, CreateEvent...) in `class C__Handles` and records origin (file+line), type
  (`C__HandlesType`: handle, DC, pen, brush, bitmap, key, icon, library, event, thread, ...) and
  mismatched release (e.g. closing a bitmap with the wrong function).
- **Macros**: `HANDLES(call)` (monitored), `HANDLES_Q(call)` (quiet output type), `NOHANDLES(call)` (explicitly
  unmonitored; used e.g. in `src/callstk.cpp` crash path), `HANDLES_ADD/HANDLES_ADD_EX/HANDLES_REMOVE` for handles
  that are created/destroyed by non-wrapped APIs, `HANDLES_COUNTS_TO_TRACE()`, `HANDLES_LIST_TO_TRACE()`.
  Typical: `HANDLE h = HANDLES(CreateFile(...)); ... HANDLES(CloseHandle(h));`.
- **Debug vs release**: `HANDLES_ENABLE` only (Core Debug). On process exit the destructor lists leaks:
  a message box offers to dump them to Trace Server. In Release `HANDLES(x)` is `::x`.
- **Scale**: ~1,900 `HANDLES(` sites in core `.cpp`s and ~1,800 in plugins.
- **Init order**: `Initialize__Handles()` is invoked from `ms_init.cpp` (section 3.15).

### 3.3 `messages.h/.cpp` - message boxes with stream syntax
- **Purpose**: `MESSAGE_E(parent, "text " << value, MB_OK)` etc. Builds the string with a stream and shows `MessageBox`.
- **Macros**: `MESSAGE_I/Q/E(parent, str, buttons)` (info/question/error icons) and parent-less `MESSAGE_TI/TQ/TE(str, buttons)`;
  `...W` wide variants; `DMESSAGE_*` = same but compiled only when `MESSAGES_DEBUG`.
  Helpers: `rsc(resID)`, `spf(fmt|resID, ...)`, `err(win32Error)` (return pointers to global buffers, i.e. valid only until the next call;
  `MULTITHREADED_MESSAGES_ENABLE` adds `EnterMessagesModul()/LeaveMessagesModul()` locking);
  `SetMessagesTitle()`, `SetMessagesParent()`; requires an external `HInstance`.
- **Debug vs release**: `MESSAGES_DEBUG` prepends `file line:` to the text; `MESSAGES_DISABLE` (core Release) removes
  everything (see section 2).
- **Users**: core, tserver, translator, salmon. Note: `src/plugins/shared/lukas/messages.h` is an unrelated
  inter-process message center (`CMessageCenter`/`CMessageListener`) used by filecomp/fcremote.

### 3.4 `heap.h/.cpp` - debug heap leak reporter
- **Purpose**: Debug-only (`_DEBUG && !HEAP_DISABLE`). Checkpoints the CRT heap at startup, installs a CRT report hook
  that routes `_CRT_WARN/ERROR/ASSERT` to `TRACE_E`, and at shutdown dumps leaked blocks and shows "Detected memory leaks!".
- **API**: `AddModuleWithPossibleMemoryLeaks(fileName)`; registered DLLs are re-mapped (`LoadLibraryEx ...
  DONT_RESOLVE_DLL_REFERENCES`) before the dump so file names resolve instead of `#File Error#` - this is why Debug builds
  pin base addresses (doc 05, section 7). Up to `GCHEAP_MAX_USED_MODULES` (100).
- **Relation**: `precomp.h`/`array.h` redefine `new` as `new(_NORMAL_BLOCK, __FILE__, __LINE__)` in `_DEBUG` for useful leak locations.

### 3.5 `allochan.h/.cpp` - out-of-memory handler
- **Purpose**: installs a `_set_new_handler` + `_set_new_mode(1)` hook so `operator new`/`malloc`/`calloc`/`realloc` never
  silently return NULL: shows Abort/Retry/Ignore ("close some application and Retry"); Ignore passes the failure to the app;
  Abort terminates. Because of this, the core builds with **`SAFE_ALLOC`** and the containers skip NULL checks.
- **API**: `SetAllocHandlerMessage(message, title, warningIgnore, warningAbort)` (core: localized text in `src/salamdr1.cpp`;
  translator passes only a title). Module self-registers in an `.i_alc$m` init segment.

### 3.6 `array.h/.cpp` - container templates (`TDirectArray`, `TIndirectArray`, ...)
- `TDirectArray<T>(base, delta)`: contiguous array of values; `Add` returns the index; `Insert/Delete/Detach`;
  `At(i)`/`operator[]` (range-checked with `TRACE_C` only under `_DEBUG`/`__ARRAY_DEBUG`); `Count`, `GetData()`,
  `DestroyMembers()`, `Destroy()`, `SetDelta()`. Items are moved with memmove (so elements must not hold pointers into
  themselves). `State`/`IsGood()` report `etLowMemory/etUnknownIndex/...` unless `SAFE_ALLOC`.
- `TIndirectArray<T>(base, delta, dtDelete|dtNoDelete)`: array of `T*` that **owns** (deletes) the objects on
  `Delete/Destroy` unless `dtNoDelete`; `Detach*` removes without deleting. Built on `CArray : TDirectArray<void*>`.
- `TIndirectClassArray<T>`: pointer array whose indices never shift (`FirstFreeIndex`, `Dispose(index)` leaves holes
  that `Add` refills). `TClassArray<T>`: value-type variant using placement `new` via `DEFINE_NEW(T)` and `T::IsEmpty()`.
  `TSmallerDirectArray<T, Base, Delta>`: `WORD` counters (max 65535 items). `WITHOUT_INDIRECTARRAY` excludes the indirect classes.
- `array.cpp` only holds `operator<<` for `CErrorType` (trace output).
- **Users**: everything. Plugins use `shared/arraylt.h`, which contains only `TDirectArray`, `CArray`, `TIndirectArray`
  (verified: three class definitions). Debugger visualizer: `tools/natvis/opensal.natvis`.
- Independent of TRACE: if `TRACE_*` are not defined, array.h defines dummy ones.

### 3.7 `winlib.h/.cpp` - CWindow / CDialog framework
- **Model**: C++ objects bound to HWNDs. `CWindowsObject` (base: `HWindow`, `HelpID`, `ObjectOrigin`) ->
  `CWindow` (subclassing/creating windows, virtual `WindowProc`) and `CDialog` (modal `Execute()` / modeless `Create()`,
  virtual `DialogProc`). A global `CWindowsManager WindowsManager` maps `HWND -> CWindowsObject*` (sorted array + 256-entry
  cache, critical-section protected); `CWindow::CWindowProc` attaches on `WM_CREATE`, detaches on `WM_DESTROY`.
- **Lifetime**: `CObjectOrigin`: `ooAllocated` (deleted on destroy), `ooStatic` (HWindow nulled), `ooStandard`
  (modal = static, modeless = allocated).
- **Window creation**: `RegisterUniversalClass(...)` (class named `CWINDOW_CLASSNAME`), `Create/CreateEx` (+`W`
  Unicode variants), `AttachToWindow`, `AttachToControl(dlg, ctrlID)` (subclass an existing control), `DetachWindow`.
- **Dialog data exchange**: override `Transfer(CTransferInfo&)` and `Validate(...)`; `CTransferInfo` provides
  `EditLine` (text/int/__int64/double), `RadioButton`, `CheckBox`, `TrackBar`, `ErrorOn`; `TransferData(ttDataToWindow|ttDataFromWindow)`.
- **Init**: `InitializeWinLib()` / `ReleaseWinLib()` (core: `src/salamdr1.cpp`; `ReleaseWinLib` complains if windows
  remain), `SetupWinLibHelp(CWinLibHelp*)` (`OnHelp`, `OnContextMenu`), `SetWinLibStrings()`; `__DEBUG_WINLIB` adds checks.
- **Plugins**: `shared/winliblt.*` has the same API shape (`CWindowsObject/CWindow/CDialog/CTransferInfo`, `CWindowQueue`)
  but uses `char`, `InitializeWinLib(pluginName, dllInstance)` (the plugin name makes the registered window class
  names unique - two plugins with the same name would collide), `SetupWinLibHelp(callback)`, and property sheets
  only if `ENABLE_PROPERTYDIALOG` is defined (e.g. `dbviewer.props`, `demoplug.props`).

### 3.8 `sheets.h/.cpp` - property sheets and layout helpers
- `CPropSheetPage` (page = `CDialog`), `CPropertyDialog : TIndirectArray<CPropSheetPage>(dtNoDelete)` (classic tabbed
  sheet, `Execute()`), `CTreePropDialog` + `CTreePropHolderDlg` (tree-navigation variant used for the main
  Configuration dialog: `src/dialogs4.cpp`), `CElasticLayout` (resize-aware control placement; `AddResizeCtrl`, `LayoutCtrls`).
- **Users**: core, tserver. Plugin counterpart: `CPropertyDialog` inside `winliblt` behind `ENABLE_PROPERTYDIALOG`.

### 3.9 `str.h/.cpp` - fast ANSI string helpers
- `LowerCase[256]`/`UpperCase[256]` tables (filled at startup from `CharLowerA/CharUpperA` by a static initializer in `str.cpp`), `StrICpy`, `StrICmp`,
  `StrICmpEx`, `StrCmpEx`, `StrNICmp`, `MemICmp`, `DupStr/DupStrEx`, `StrIStr`, `StrNCat`, and
  `SPrintFToEnd_s/SWPrintFToEnd_s/STPrintFToEnd_s` (append-format helpers).
- x86 builds use inline `__asm` implementations, x64 uses C++ (`#ifdef _WIN64` in `str.cpp`). The core avoids
  `shlwapi.h` in favour of this module (comment in `src/precomp.h`).
- **Users**: salamand, salmon, translator. `INSIDE_SPL` variant exists but no plugin project compiles it.

### 3.10 `strutils.h/.cpp` - encoding conversion + smart pointers
- `ConvertU2A/ConvertAllocU2A` (UTF-16 -> code page), `ConvertA2U/ConvertAllocA2U`, `DupStr(const WCHAR*)`,
  and `CAllocP<T>` / `CStrP` (free() on destruction, `GetAndClear()`). **Users**: salamand, tserver.

### 3.11 `moore.h/.cpp` and `regexp.h/.cpp` - searching
- `CSearchData` (Boyer-Moore, `Set(pattern, flags)`, `SearchForward(text, length, start)`, `SearchBackward`), flags
  `sfCaseSensitive`, `sfForward`. `regexp.*` = Henry Spencer V8 `regexp(3)` (`regcomp/regexec`) plus
  `CRegularExpression` (`Set`, `SetLine`, `SearchForward/Backward`, `ReplaceForward`, `ExpandVariables`;
  error codes `CRegExpErrors`). **Users**: core only (Find dialog `src/find.h`, viewer `src/viewer.h`, `src/zip.cpp`);
  the renamer plugin carries its own `src/plugins/renamer/regexp.*`.

### 3.12 `multimon.h/.cpp` - multi-monitor window placement
- `MultiMonGetDefaultWindowPos`, `MultiMonCenterWindow(+ByRect)`, `MultiMonGetClipRectByRect/ByWindow`,
  `MultiMonEnsureRectVisible`, `GetTopVisibleParent`. **Users**: salamand (~36 references across core `.cpp` files), tserver.

### 3.13 `dib.h/.cpp` - DIB helpers
- `LoadBitmapAndMapColors(hInst, hRsrc, mapCount, from[], to[])`, `DIBWidth/DIBHeight`, `DIBToBitmap`. **Users**: tserver only.

### 3.14 `crc32.h/.cpp`, `lstrfix.*`
- `crc32`: table-driven CRC-32 (`MakeCrcTable`, `UpdateCrc`, `INIT_CRC`); orphaned (see matrix above).
- `lstrfix.h` redefines `lstrcpyA/W`, `lstrcpynA/W`, `lstrlenA/W`, `lstrcatA/W` to `_sal_*` implementations
  (`lstrfix.inc`) that **crash on NULL** instead of silently tolerating it (Windows' versions swallow bad pointers,
  hiding bugs). `lstrfix.cpp`/`lstrfix.c` are thin wrappers that include `lstrfix.inc`; `LSTRFIX_WITHOUT_RTL`
  (salopen, shellext) selects a CRT-free build.

### 3.15 `ms_init.cpp` - deterministic static-init order
- `#pragma init_seg(lib)` object `C__MSInit` whose constructor runs, in order: `Initialize__Trace`, `__Messages`,
  `__Heap` (Debug), `__Allochan`, `__Str`, `__Handles`, so these modules exist before any user-level static
  constructors. Each module sets its own `.i_xxx$m` init segment and exposes `Initialize__X()`.
  Core and tserver/translator keep their own `ms_init.cpp` (the core's also calls `Initialize__CallStk`);
  `common/ms_init.cpp` is used by salmon.

## 4. Third-party libraries (`src/common/dep`)

| Folder | What / version | Who uses it |
|---|---|---|
| `bzip2` | libbzip2 1.0.6 (`BZ_NO_STDIO`) | compiled into salamand; exposed to plugins via `spl_bzip2.h` (the TAR plugin also carries its own `plugins/tar/bzip`) |
| `zlib` | zlib 1.2.11 | compiled into salamand; exposed to plugins via `spl_zlib.h` |
| `crypt` | Dr Brian Gladman's AES + SHA-1 + HMAC + PWD2KEY + `fileenc` | compiled into salamand; exposed to plugins via `spl_crypt.h` |
| `pnglite` | minimal PNG reader/writer | `src/iconlist.cpp` (icon lists) |
| `nanosvg` | header-only SVG parser/rasterizer | `src/gui.cpp`, `src/svg.cpp`, `src/toolbar4.cpp` (SVG toolbar/icons) |
| `sqlite` | SQLite 3.28.0 amalgamation (`sqlite3.c`, `readme.txt` explains how to update) | built as `utils\sqlite.dll` (`src/vcxproj/sqlite`), loaded dynamically by `src/shiconov.cpp`; header copy in `src/plugins/shared/sqlite/sqlite3.h` |
| `wil` | Microsoft Windows Implementation Library (headers) | `src/tserver/openedit.cpp` (`wil/com.h`) |
| `fmt` | {fmt} 10.1.1 (headers) | vendored, but no in-tree source includes it (verified by grep) |

Include path for these: `..\common;..\common\dep` (set in `sal_base.props`); `src/common/dep/.clang-format` is `DisableFormat: true`.
Licenses are listed in `doc/third_party.txt`.

## 5. Plugin-side shared code (`src/plugins/shared`)

| File | Role |
|---|---|
| `spl_*.h` | the plugin SDK: `spl_base.h` (entry points, `CSalamanderDebugAbstract`, registry), `spl_com.h`, `spl_gen.h` (the large `CSalamanderGeneralAbstract`), `spl_gui.h`, `spl_fs.h`, `spl_arc.h`, `spl_view.h`, `spl_menu.h`, `spl_thum.h`, `spl_file.h`, `spl_vers.h` (version 5.0.0), `spl_zlib.h`, `spl_bzip2.h`, `spl_crypt.h`; `INSIDE_SALAMANDER` flips them to the core-side view |
| `dbg.h/.cpp` | plugin TRACE and call-stack. Plugin must define/initialize `CSalamanderDebugAbstract* SalamanderDebug` and `int SalamanderVersion` (`SalamanderDebug = salamander->GetSalamanderDebug();` in `SalamanderPluginEntry`). `TRACE_I/E/C(+W)` build the message in a local stream and call `SalamanderDebug->TraceI/E/IW/EW`; `TRACE_C` crashes as in core. Also `CALL_STACK_MESSAGE1..21`, `SLOW_CALL_STACK_MESSAGE*`, `DEBUG_SLOW_CALL_STACK_MESSAGE*` (RAII `CCallStackMessage` -> `SalamanderDebug->Push/Pop`; disable with `CALLSTK_DISABLE`; timing via `CALLSTK_MEASURETIMES`, on by default in `_DEBUG`). `SetTraceThreadName`, `ConnectToTraceServer` forward to the interface |
| `mhandles.h/.cpp` | plugin `HANDLES()` (guarded by `MHANDLES_ENABLE`; must call `HANDLES_CAN_USE_TRACE()` right after `dbg.h` is initialized; initialized at `lib` init level so plugins must not use handles at `lib`/`compiler` init levels); `mhandles.cpp` also embeds a tiny MESSAGES module and a private `C__Handles` |
| `arraylt.h` | "light" `TDirectArray/CArray/TIndirectArray` (same semantics as `common/array.h`; natvis covers both) |
| `winliblt.h/.cpp` | "light" WinLib (section 3.7) |
| `auxtools.h/.cpp` | `CThread` (worker-thread starter) and `CThreadQueue`/`CThreadQueueItem` (list of thread handles with per-thread lock counts; the queue name and thread id are for debugging) |
| `lukas/` | helper kit used by filecomp, fcremote, renamer, pictview, zip: `str.*` (own `LowerCase`, `CType` tables), `messages.*` (IPC `CMessageCenter`), `array2.h` (`TDirectArray2`, blocked growth), `gdi.*`, `resedit.*` (resource editing; compiled by zip, zip2sfx, sfxmake), `utilbase/utilaux/utildlg.cpp`, `diff.h` (shortest-edit-script), `counter.h`/`profile.h` (timers), `dumpmem.h` (debug-only leak checkpoints), `killdbg.h` (stubs out TRACE/CALL_STACK for projects that cannot use them) |
| `versinfo.rc2`, `statics.rh2`, `clrtable.dat`, `htmlhelp.h` | shared resource/version snippets, helpers |
| `baseaddr_*.txt`, `vcxproj/*.props` | build infrastructure (doc 05) |

Which shared modules each plugin compiles (from the vcxproj files): all but `diskmap` compile `dbg.cpp`;
`mhandles.cpp` is used by 7zip, automation, checksum, demomenu/demoplug/demoview, folders, ftp, mmviewer, nethood, portables,
unchm, undelete, unfat, uniso, unole, wmobile; `winliblt.cpp` by the GUI-heavy plugins (not by tar/pak/unarj/uncab/unlha/unmime/unrar/zip/splitcbn/checkver/ieviewer/demomenu);
`auxtools.cpp` by most dialog/thread-using plugins. `7za`, `7zwrapper`, `chmlib`, `exif`, `fcremote`, `salpvenv` do not use `dbg`/`winliblt`.

## 6. Practical guidance

- Writing core code: include through `precomp.h`; use `TRACE_E` for recoverable anomalies, `TRACE_C` for "must never happen";
  wrap every Win32 handle-returning call in `HANDLES()`; use `TIndirectArray<T>` for owned object lists;
  use `MESSAGE_E` only for developer-facing diagnostics (it is compiled out in Release - user-facing text goes through resources/`SalMessageBox`).
- Writing plugin code: use `dbg.h` macros the same way; initialize `SalamanderDebug` and `InitializeWinLib(name, hInst)` first,
  `ReleaseWinLib(hInst)` last; give the WinLib `pluginName` a unique value.
- Debug-only checks (`__ARRAY_DEBUG`, `__DEBUG_WINLIB`, `HANDLES_ENABLE`) are the reason Debug and Release can differ in
  crash behaviour; the Release `TRACE_C` NULL-write is intentional.
- Run `Trace Server` (`src/tserver`, built by `Utils (Release)`) before starting a Debug build to see TRACE output.
