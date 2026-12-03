# 03 - Plugin system and SDK

Scope: how Open Salamander loads and talks to plugins (`*.spl`), what the SDK headers in
`src/plugins/shared/spl_*.h` define, how viewer plugins are structured (using `src/plugins/demoview`
as the reference), and where the core implements the other side. Companion file: `04-plugin-catalog.md`.

## 1. Key facts (TL;DR)

- A plugin is a DLL renamed `.spl`, plus a resource-only DLL `.slg` (language). Plugins live in
  `<salamander dir>\plugins\<name>\<name>.spl` and `...\plugins\<name>\lang\<lang>.slg`
  (`src/plugins1.cpp` `CPluginData::InitDLL`, `CSalamanderPluginEntry::LoadLanguageModule`).
- The ABI is plain C++ pure-virtual interfaces (vtables, `WINAPI` = stdcall, structs packed to 4 bytes via
  `#pragma pack(4)`). No import library for `salamand.exe`; the host hands interface pointers to the plugin in
  `SalamanderPluginEntry`. Plugin link line only adds `comctl32.lib` (`src/plugins/shared/vcxproj/plugin_base.props`).
- Two mandatory exports (`demoview.def`): `SalamanderPluginEntry`, `SalamanderPluginGetReqVer`. Optional:
  `SalamanderPluginGetSDKVer` (exported by `demoplug`, `diskmap`; commented out in `automation.def`).
- Host loads plugins lazily ("load on demand"). Everything needed to show menus / associations / viewer
  masks is persisted in the registry, so the DLL is only `LoadLibrary`'d when something needs it
  (`CPluginData::InitDLL` is called from every wrapper such as `CPluginData::ViewFile`, `ExecuteMenuItem`).
- Version gate: `LAST_VERSION_OF_SALAMANDER` = 103 (`src/plugins/shared/spl_vers.h`, "5.0");
  host constant `PLUGIN_REQVER` = 103 (`src/plugins.h:7`). A plugin whose `SalamanderPluginGetReqVer()` < 103 is
  rejected as "old". Version numbers < 100 are VC2008-era, >= 100 are VC2019+ (comment in `spl_vers.h`).
- All host services reach the plugin through ~6 abstract interfaces (section 2). A plugin cannot run without a
  host that implements at least `CSalamanderPluginEntryAbstract`, `CSalamanderDebugAbstract` and
  `CSalamanderGeneralAbstract` (see 4.6).

## 2. SDK headers (`src/plugins/shared/spl_*.h`)

All are `#pragma pack(4)`-wrapped, carry "This is a part of the Open Salamander SDK library", and are compiled
by both the host (with `INSIDE_SALAMANDER` defined, which makes plugin-facing methods `private` +
`friend class ...Encapsulation`, forcing host calls through the guard wrappers) and plugins (methods `public`).

| Header | Lines | Provides |
|---|---|---|
| `spl_base.h` | 982 | `CSalamanderDebugAbstract`, `CSalamanderRegistryAbstract`, `CSalamanderConnectAbstract`, `CPluginInterfaceAbstract`, `CSalamanderPluginEntryAbstract`, entry-point typedefs (`FSalamanderPluginEntry/GetReqVer/GetSDKVer`), `FUNCTION_*`, `PLUGINEVENT_*`, `MENU_EVENT_*`, `MENU_SKILLLEVEL_*`, `LOADINFO_*`, `SALHOTKEY`, `CDynamicString`, `lstrcpy`/`lstrlen` crash-on-NULL redefinitions, `SalIsWindowsVersionOrGreater` |
| `spl_gen.h` | 3161 | `CSalamanderGeneralAbstract` (~248 virtual methods), message box flags, `SALCOL_*` colors, `SALCFG_*` config ids, `SALCMD_*` commands, `CSalamanderPluginViewerData`, `CSalamanderBMSearchData`/`REGEXPSearchData`, `CSalamanderMaskGroup`, `CSalamanderMD5`, `CSalamanderPNGAbstract`, `CSalamanderPasswordManagerAbstract`, `PANEL_*` ids |
| `spl_com.h` | 882 | Shared by archivers + FS: `CQuadWord`, `CFileData` (+ `VALID_DATA_*`), `CSalamanderDirectoryAbstract`, `CSalamanderViewAbstract` (+ `CColumn`, `COLUMN_ID_*`), `CPluginDataInterfaceAbstract`, `CSalamanderForOperationsAbstract` (progress dialog, `MoveFiles`); declares `extern int SalamanderVersion` the plugin must define |
| `spl_gui.h` | 2208 | Salamander-styled controls: `CSalamanderGUIAbstract` factory + `CGUIProgressBarAbstract`, `CGUIStaticTextAbstract`, `CGUIHyperLinkAbstract`, `CGUIButtonAbstract`, `CGUIColorArrowButtonAbstract`, `CGUIMenuPopupAbstract`, `CGUIMenuBarAbstract`, `CGUIToolBarAbstract`, `CGUIIconListAbstract`, `CGUIToolbarHeaderAbstract`; `MENU_TEMPLATE_ITEM`, `WM_USER_*` notification messages (`WM_USER_INITMENUPOPUP`, `WM_USER_TBDROPDOWN`, `WM_USER_TBGETTOOLTIP`, ...) |
| `spl_view.h` | 73 | `CPluginInterfaceForViewerAbstract`: only `ViewFile` and `CanViewFile` |
| `spl_arc.h` | 192 | `CPluginInterfaceForArchiverAbstract`: `ListArchive`, `UnpackArchive`, `UnpackOneFile`, `PackToArchive`, `DeleteFromArchive`, `UnpackWholeArchive`, `CanCloseArchive`, `GetCacheInfo`, `DeleteTmpCopy`, `PrematureDeleteTmpCopy` |
| `spl_fs.h` | 608 | `CPluginInterfaceForFSAbstract` (`OpenFS`, `CloseFS`, change-drive menu, `DisconnectFS`, path conversion) and `CPluginFSInterfaceAbstract` (per-FS-instance: `ChangePath`, `ListCurrentPath`, `CopyOrMoveFromFS`, `Delete`, `ContextMenu`, ... gated by `FS_SERVICE_*` flags), `CSalamanderForViewFileOnFSAbstract`, `FSE_*` events |
| `spl_menu.h` | 119 | `CPluginInterfaceForMenuExtAbstract` (`GetMenuItemState`, `ExecuteMenuItem`, `HelpForMenuItem`, `BuildMenu`), `CSalamanderBuildMenuAbstract` (dynamic menu), `MENU_ITEM_STATE_*` |
| `spl_thum.h` | 126 | `CPluginInterfaceForThumbLoaderAbstract::LoadThumbnail`, `CSalamanderThumbnailMakerAbstract` (`SetParameters`, `ProcessBuffer`, `GetBuffer`, `SetError`, `GetCancelProcessing`) |
| `spl_vers.h` | 193 | Version macros (`VERSINFO_SALAMANDER_*`, `VERSINFO_BUILDNUMBER` = 183), `LAST_VERSION_OF_SALAMANDER` = 103, `REQUIRE_LAST_VERSION_OF_SALAMANDER` message. No `#pragma once` on purpose: it is included from `.rc` files |
| `spl_file.h` | 573 | `CSalamanderSafeFileAbstract` / `SAFE_FILE`: file I/O with built-in retry/skip/skip-all UI (`SILENT_SKIP_*`, `SILENT_OVERWRITE_*`) |
| `spl_crypt.h` | 129 | `CSalamanderCryptAbstract`: AES (`CSalAES`) + SHA-1 (`CSalSHA1`) provided by the host |
| `spl_zlib.h` | 86 | `CSalamanderZLIBAbstract`: deflate/inflate wrappers around the host's zlib (`CSalZLIB`) |
| `spl_bzip2.h` | 90 | `CSalamanderBZIP2Abstract`: bzip2 wrappers (`CSalBZIP2`) |

Two directions of interface (the thing to keep straight):

- Host -> plugin (plugin implements): `CPluginInterfaceAbstract` (root object returned by the entry point) and
  its sub-interfaces fetched via `GetInterfaceForArchiver/Viewer/MenuExt/FS/ThumbLoader()`. Sub-interfaces are
  only requested if the plugin declared the matching `FUNCTION_*` flag (or, for thumbnails, called
  `SetThumbnailLoader`).
- Plugin -> host (host implements): `CSalamanderPluginEntryAbstract` (entry only), `CSalamanderDebugAbstract`,
  `CSalamanderGeneralAbstract`, `CSalamanderGUIAbstract`, `CSalamanderSafeFileAbstract`,
  `CSalamanderConnectAbstract` (only inside `Connect`), `CSalamanderRegistryAbstract` (only inside
  Load/SaveConfiguration), `CSalamanderBuildMenuAbstract` (only inside `BuildMenu`),
  `CSalamanderForOperationsAbstract` (only inside archiver / menu commands), and sub-service getters on General:
  `GetSalamanderZLIB/BZIP2/Crypt/PNG/PasswordManager`.

### 2.1 Key interfaces

`CPluginInterfaceAbstract` (`spl_base.h:465`) - 14 methods the plugin must implement even if it does nothing:
`About`, `Release`, `LoadConfiguration`, `SaveConfiguration`, `Configuration`, `Connect`,
`ReleasePluginDataInterface`, `GetInterfaceForArchiver/Viewer/MenuExt/FS/ThumbLoader`, `Event`, `ClearHistory`,
`AcceptChangeOnPathNotification`, `PasswordManagerEvent`. (`demoview` returns `NULL` from unused getters and
leaves unused methods empty - `src/plugins/demoview/demoview.h:79`.)

`FUNCTION_*` flags (`spl_base.h:424`): `PANELARCHIVERVIEW 0x1`, `PANELARCHIVEREDIT 0x2`, `CUSTOMARCHIVERPACK 0x4`,
`CUSTOMARCHIVERUNPACK 0x8`, `CONFIGURATION 0x10`, `LOADSAVECONFIGURATION 0x20`, `VIEWER 0x40`, `FILESYSTEM 0x80`,
`DYNAMICMENUEXT 0x100`. Capabilities may be added later but never removed: if a persisted flag disappears,
`SetBasicPluginData` fails with the "reinstall plugin" error (`plugins1.cpp:1573`).

`CSalamanderPluginEntryAbstract` (`spl_base.h:711`): `GetVersion`, `GetParentWindow`, `GetSalamanderDebug`,
`SetBasicPluginData`, `GetSalamanderGeneral`, `GetLoadInformation` (`LOADINFO_INSTALL/NEWSALAMANDERVER/NEWPLUGINSVER/LOADONSTART`),
`LoadLanguageModule`, `GetCurrentSalamanderLanguageID`, `GetSalamanderGUI`, `GetSalamanderSafeFile`,
`SetPluginHomePageURL`, `AddFSName`.

`CSalamanderConnectAbstract` (`spl_base.h:244`): `AddCustomPacker/Unpacker`, `AddPanelArchiver`,
`ForceRemovePanelArchiver`, `AddViewer`, `ForceRemoveViewer`, `AddMenuItem`, `AddSubmenuStart/End`,
`SetChangeDriveMenuItem`, `SetThumbnailLoader`, `SetBitmapWithIcons` (obsolete), `SetPluginIcon`,
`SetPluginMenuAndToolbarIcon`, `SetIconListForGUI`.

`CSalamanderDebugAbstract` (`spl_base.h:104`): `TraceI/E` (+W), `TraceAttachThread`, `TraceSetThreadName`,
`CallWithCallStack`, `Push`/`Pop` (call-stack messages used by crash reports), `SetThreadNameInVC`,
`SetThreadNameInVCAndTrace`, `TraceConnectToServer`, `AddModuleWithPossibleMemoryLeaks`. Wrapped by
`src/plugins/shared/dbg.h` macros `TRACE_I/E/C`, `CALL_STACK_MESSAGE1..N`.

`CSalamanderGeneralAbstract` (`spl_gen.h:822`) - grab bag of host services, roughly:
message boxes (`SalMessageBox[Ex]`, `ShowMessageBox`, `DialogError/Overwrite/Question`), memory (`Alloc/Realloc/Free/DupStr` - the
host heap; `CFileData::Name` must be allocated there), string/path helpers (`StrICmp*`, `SalPath*`, `CutDirectory`,
`SalGetFullName`, `SalParsePath`), masks (`AgreeMask`, `AllocSalamanderMaskGroup`), panel access
(`GetPanelPath`, `GetPanelFocusedItem`, `GetPanelSelectedItem`, `SelectPanelItem`, `ChangePanelPath*`, `RefreshPanelPath`,
`PostRefreshPanelFS`), file ops (`SalCreateFileEx`, `SalMoveFile`, `SalGetTempFileName`, `SalGetFileSize`, `ClearReadOnlyAttr`),
disk cache (`GetFileFromCache`, `MoveFileToCache`, `UnlockFileInCache`, `RemoveFilesFromCache`), viewer services
(`ViewFileInPluginViewer`, `GetNextFileNameForViewer`, `GetPreviousFileNameForViewer`, `IsFileNameForViewerSelected`,
`SetSelectionOnFileNameForViewer`, `GetPanelEnumFilesParams`), configuration read-back
(`GetConfigParameter` with `SALCFG_*`; `GetCurrentColor` with `SALCOL_*`), plugin plumbing
(`SetFlagLoadOnSalamanderStart`, `PostUnloadThisPlugin`, `PostMenuExtCommand`, `CallLoadOrSaveConfiguration`,
`SetPluginBugReportInfo`, `IsPluginInstalled`, `SetHelpFileName`, `OpenHtmlHelp`, `LoadStr`), multi-monitor helpers
(`MultiMonGetClipRectByRect`, `MultiMonEnsureRectVisible`, `MultiMonCenterWindow`), char-set tools
(`EnumConversionTables`, `GetConversionTable`, `RecognizeFileType`), FS timers, throbber/security-icon, password manager, icons
(`GetSalamanderIcon`, `GetFileIcon`, `SetPluginIconOverlays`), `IsCriticalShutdown`, `LockMainWindow`.

### 2.2 Threading rules (documented per method in `spl_gen.h`)

Most methods are tagged either "Restriction: main thread" (~66 occurrences) or "can be called from any thread"
(~151). The host enforces main-thread-only methods at runtime with `TRACE_E("You can call ... only from main
thread!")` (see the guards in `src/zip.cpp`, e.g. `CSalamanderGeneral::ViewFileInPluginViewer`, which also
refuses calls from inside the entry point, detected via `Plugin == (CPluginInterfaceAbstract*)-1`). Thumbnail
loading runs on the icon-reader thread (`src/fileswn1.cpp:891`), so only thread-safe General methods may be used there.
Plugin-owned threads must be registered with the debug interface (see `CThreadQueue`, section 4.5).

## 3. Plugin lifecycle

### 3.1 Exports and the .def file

`src/plugins/demoview/demoview.def`:
```
LIBRARY DEMOVIEW.SPL
EXPORTS SalamanderPluginEntry
EXPORTS SalamanderPluginGetReqVer
```
`7zip.def` additionally exports `AddCallStackObject`; `demoplug.def` / `DiskMapPlugin.def` also export
`SalamanderPluginGetSDKVer`. `SalamanderPluginGetSDKVer` only makes sense when `GetReqVer` returns less than
`LAST_VERSION_OF_SALAMANDER` (older host compatibility); the host raises `BuiltForVersion` to the SDK version
so newer plugin methods are still called (`plugins1.cpp:2225-2238`). `demoplug` shows both modes
(`DEMOPLUG_COMPATIBLE_WITH_500` returns 103).

### 3.2 Discovery / installation

- First run or Salamander version bump: `CPlugins::AutoInstallStdPluginsDir` (`plugins2.cpp:3326`) recursively
  scans `<exe dir>\plugins` for `*.spl` (`SearchForSPLs`) and `AddPlugin`s the ones not known; plugins whose `.spl`
  vanished are removed. Called from `src/salamdr1.cpp:4265`.
- `CPlugins::ReadPluginsVer` reads `plugins\plugins.ver` (lines `version:name`, see `SearchForAddedSPLs`,
  `plugins2.cpp:2769`) to (re)install plugins added by the installer between runs. The file is not in the repo
  (the installer, `src/setup/instwiz.c`, creates it and bumps its number).
- A brand-new configuration (no registry) gets only four default plugins: ZIP, TAR, PAK, IEViewer
  (`CPlugins::Load`, `plugins2.cpp:1541-1570`).
- `AddPlugin(parent, fileName)` loads the DLL once via `InitDLL` so the plugin can declare itself.

### 3.3 What happens in `CPluginData::InitDLL` (`src/plugins1.cpp:2138`)

1. (x64 only) `IsPluginUnsupportedOnX64` - currently just `winscp\winscp.spl`.
2. Build full path (`<exe dir>\plugins\<DLLName>` unless absolute/UNC), `LoadLibrary`.
3. `GetProcAddress("SalamanderPluginEntry")` - mandatory. Then `SalamanderPluginGetReqVer` (< 103 or missing -> "old
   plugin" error), optional `SalamanderPluginGetSDKVer`.
4. `EnterPlugin()`; call `entry(&CSalamanderPluginEntry)`; `LeavePlugin()`. The plugin inside the entry point
   must call `SetBasicPluginData` exactly once (second call -> `TRACE_E`), may call `LoadLanguageModule` once.
   Returning `NULL` aborts and unloads the DLL.
5. Fetch sub-interfaces from the returned `CPluginInterfaceAbstract`; if a declared function (archiver/viewer/FS)
   has no interface, load fails (`TRACE_E "The plugin didn't provide interface for viewer"`), `Release(force)` is
   called and the DLL freed.
6. Configuration: if `FUNCTION_LOADSAVECONFIGURATION` and the registry key
   `HKCU\<Salamander root>\Plugins Configuration\<RegKeyName>` exists -> `LoadConfiguration(parent, regKey, registry)`;
   otherwise `LoadConfiguration(parent, NULL, registry)` = load defaults (registry key names:
   `src/mainwnd2.cpp:713-761`). This always precedes `Connect`.
7. Reset per-load host-side registrations (thumbnail masks, icons, FS change-drive item, static menu items - they are
   rebuilt each load) and call `Connect(parent, &CSalamanderConnect)` (`plugins1.cpp:2410`). Hotkeys are merged
   (`HotKeysMerge`) so user-assigned shortcuts survive. With `FUNCTION_DYNAMICMENUEXT`, `BuildMenu` is called
   instead of static menu registration.
8. `MainWindow->OnPluginsStateChanged()`.

All later calls into the plugin go through `CPluginData::<method>` wrappers (call-stack message +
`InitDLL`) and then through `CPluginInterface*Encapsulation` classes (`src/plugins.h:24-530`) which bracket
every call with `EnterPlugin()` / `LeavePlugin()`. `EnterPlugin` (`plugins1.cpp:27`) disables automatic current-directory
changes and stops panel refreshing (`BeginStopRefresh`) while plugin code runs; it is re-entrant (counter).

### 3.4 Registration: `SetBasicPluginData` and `Connect`

`SetBasicPluginData(name, functions, version, copyright, description, regKeyName, extensions, fsName)`
(`spl_base.h:742`, impl. `plugins1.cpp:1536`): validates (e.g. `regKeyName` required with `LOADSAVECONFIGURATION`,
`extensions` required with panel-archiver flags, `fsName` required with `FILESYSTEM`), stores everything in `CPluginData`
(persisted in registry key `Plugins`), allocates a unique registry key name / unique FS name.

`Connect` runs on every load, but registrations have install-vs-upgrade semantics (`spl_base.h:511-635` has the
authoritative rules + a worked example):
- Menu items, `SetChangeDriveMenuItem`, `SetThumbnailLoader`, icons: re-registered on every load ("clean slate").
- `AddViewer(masks, force)`, `AddPanelArchiver`, `AddCustomPacker/Unpacker`: applied only at installation of
  that capability (`CSalamanderConnect` carries five booleans computed in `InitDLL` as "capability newly turned
  on"), or when `force`/`update` is TRUE. Keep `force`/`update` FALSE in the base section; use a `ConfigVersion < N`
  upgrade section with `TRUE`, otherwise the user's removed masks would be resurrected on every start.
- `AddViewer` rejects masks containing `|` (`plugins1.cpp:638`). Viewer masks are stored in
  `MainWindow->ViewerMasks` with `ViewerType == -pluginIndex - 1` (negative = plugin viewer, vs
  `VIEWER_EXTERNAL`/`VIEWER_INTERNAL`).
- Plugin keeps its own `ConfigVersion` (`demoview.cpp:36`: 0 = no config in registry = fresh install), stored by
  `SaveConfiguration` and compared in `Connect`.

### 3.5 Load on demand / load on start

- Unloaded plugins still contribute: their menu items (persisted `Menu` subkey), viewer masks, archiver
  associations, thumbnail masks, FS names and icon list (`SetIconListForGUI` is stored in config exactly so
  icons work without loading). The DLL is loaded when a menu command runs, a viewer/archiver/FS is needed, a
  thumbnail is requested, or "Test All" / `LoadAll` is invoked (first start after language change; config
  version < 45 so FTP/WinSCP can subscribe to the Password Manager).
- `SetFlagLoadOnSalamanderStart(TRUE)` (main thread only) persists "Load On Start"; `CPlugins::HandleLoadOnStartFlag`
  loads such plugins at startup (`salamdr1.cpp:4275`). `checkver` uses it.
- Plugins can ask to be unloaded (`PostUnloadThisPlugin`) or to re-run a menu command later (`PostMenuExtCommand`).

### 3.6 Unload / `Release`

`CPluginData::Unload` (`plugins1.cpp:3030`): if `MainWindow->CanUnloadPlugin` allows -> optionally save plugin
config (`Save` -> `CPluginInterfaceAbstract::SaveConfiguration` into the same registry key; guarded by
`SALAMANDER_SAVE_IN_PROGRESS` flag) -> `DeleteManager.PluginMayBeUnloaded` (disk cache cleanup) ->
`PluginIface.Release(parent, CriticalShutdown)`. If `Release` returns FALSE the user is asked to force-unload
(`Release(parent, TRUE)`). On success: `FreeLibrary(DLL)` (the SLG module handle is freed automatically), all
sub-interface pointers reset. Contract from `spl_base.h:477-488`: when `Release` returns TRUE every plugin thread
must already be finished and every window destroyed because the code is unmapped next. In `demoview` `Release`
closes viewer windows (`ViewerWindowQueue.CloseAllWindows`), then `ThreadQueue.KillAll`, then `ReleaseViewer`.

### 3.7 Events

`CPluginInterfaceAbstract::Event(event, param)`: `PLUGINEVENT_COLORSCHANGED`, `CONFIGURATIONCHANGED`,
`PANELSSWAPPED`, `PANELACTIVATED`, `SETTINGCHANGE` (fonts regenerated -> call `SetFont()` on plugin toolbars/menubars; `demoview`
broadcasts `WM_USER_SETTINGCHANGE` to its viewer windows). Also `ClearHistory`, `AcceptChangeOnPathNotification`, `PasswordManagerEvent`
(`PME_MASTERPASSWORD*`; only for plugins that called `SetPluginUsesPasswordManager`).

## 4. Viewer plugins

### 4.1 Interface (`src/plugins/shared/spl_view.h`)

```cpp
virtual BOOL WINAPI ViewFile(const char* name, int left, int top, int width, int height,
                             UINT showCmd, BOOL alwaysOnTop, BOOL returnLock, HANDLE* lock,
                             BOOL* lockOwner, CSalamanderPluginViewerData* viewerData,
                             int enumFilesSourceUID, int enumFilesCurrentIndex) = 0;
virtual BOOL WINAPI CanViewFile(const char* name) = 0;
```
- `CanViewFile`: silent probe (no error dialogs, e.g. check a signature). `FALSE` makes the host try the next
  viewer in the user's priority list (`CFilesWindow::ViewFile`, `src/fileswn5.cpp:1026-1050`). `demoview` returns TRUE.
- `ViewFile`: must open a window and return; the plugin is expected to show the viewer in its own thread (the main
  thread calls this and must not be blocked for the lifetime of the viewer).
- `viewerData`: non-NULL only when opened via `CSalamanderGeneralAbstract::ViewFileInPluginViewer` (another
  plugin/menu command); `CPluginData::ViewFile` (panel F3 path) passes `NULL`. Plugins can extend
  `CSalamanderPluginViewerData` (first field `Size`, then `FileName`) with their own members; the built-in
  text/hex viewer does so with `CSalamanderPluginInternalViewerData` (`Mode`, `Caption`, `WholeCaption`).
- `enumFilesSourceUID` / `enumFilesCurrentIndex`: identify the panel (or Find window) and index the file came from; `-1`
  for archives / file systems / Alt+F11. Used with `GetNextFileNameForViewer` etc. for Space / Backspace "next/previous file".

### 4.2 Host-side flow (F3 in a panel)

`CFilesWindow::ViewFile` (`src/fileswn5.cpp`): pick the viewer by mask from `MainWindow->ViewerMasks` (or `AltViewerMasks`
for Alt+F3), by `HandlerID` if a history item was requested -> for plugin viewers call `plugin->CanViewFile(name)`, `continue` on FALSE
-> `switch (viewer->ViewerType)`: external (`CreateProcess`, lock = process handle), internal (`OpenViewer`), `default:` plugin ->
`plugin->ViewFile(...)` with the window placement taken from the main window (`GetWindowPlacement`, minimized state
suppressed) and `Configuration.AlwaysOnTop`. Archive/FS files first land in the disk cache, so `returnLock` = TRUE
and the plugin returns a lock event (below). `CPluginData::ViewFile` (`plugins1.cpp:3698`) additionally `HANDLES_ADD`s a
returned owned lock.

### 4.3 Threading model used by `demoview` (reference implementation)

`src/plugins/demoview/viewer.cpp`:
1. `CPluginInterfaceForViewer::ViewFile` (host main thread) creates an auto-reset `Continue` event and a heap-allocated
   `CViewerThread : CThread`; calls `t->Create(ThreadQueue)`; then `WaitForSingleObject(contEvent, INFINITE)`
   and returns `success`. All output params (`lock`, `lockOwner`, `success`) are passed as pointers into the
   caller's stack frame - the thread must fill them before `SetEvent(Continue)` and not touch them afterwards (comment at
   `viewer.cpp:224`). `viewerData` is NOT copied in `demoview` ("otherwise we would need to pass the values
   by value to the thread").
2. `CViewerThread::Body()` creates `CViewerWindow` (heap; `CWindow` with `ooStatic`), obtains the lock
   (`window->GetLock()` -> `CreateEvent`, `*lockOwner = TRUE`), restores saved placement if `CfgSavePosition`
   (with multi-monitor fix-ups: `MultiMonGetClipRectByRect`, `MultiMonEnsureRectVisible`), `CreateEx(WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
   CWINDOW_CLASSNAME2, ...)`, `ShowWindow`, `SetForegroundWindow`, signals `Continue`, then `OpenFile(Name)` and runs
   its own `GetMessage` loop: `IsMenuBarMessage` (host menu bar) -> `TranslateAccelerator` -> `TranslateMessage/DispatchMessage`.
3. `WM_CREATE`: build `SalamanderGUI->CreateMenuPopup/CreateMenuBar/CreateToolBar`, `MainMenu->LoadFromTemplate(HLanguage, MenuTemplate, ...)`
   (menu structure in a static `MENU_TEMPLATE_ITEM[]` with string ids from the SLG), a rebar hosting both, child
   renderer window; registers itself in `ViewerWindowQueue.Add(new CWindowQueueItem(HWindow))`.
4. `WM_DESTROY`: save placement, `SalamanderGUI->Destroy*`, `ViewerWindowQueue.Remove`, `SetEvent(Lock)` (this signals the host disk cache
   that the temp file can go), `PostQuitMessage(0)`. Thread ends, `CThread::UniversalBody` deletes the thread object.
5. `WM_ACTIVATE` (deactivate) -> `SalamanderGeneral->SkipOneActivateRefresh()` so the panels do not refresh when the user returns to the main window.
6. Space/Shift+Space -> `GetNextFileNameForViewer` / `GetPreviousFileNameForViewer(EnumFilesSourceUID, &EnumFilesCurrentIndex, Name, ...)`.

Lock semantics (spl_view.h comments + `viewer.cpp:945-963`): if `returnLock` is TRUE the viewer returns a non-signaled
event in `*lock` and sets `*lockOwner = TRUE` if the host should `CloseHandle` it; the event must become signaled when
the file is no longer used (window closed, or a different file loaded in the same window). If the plugin keeps the
handle itself (`lockOwner` FALSE) it must signal via `UnlockFileInCache`. If no lock is returned the file name is
valid only until `ViewFile` returns.

### 4.4 Plugin-wide viewer bookkeeping

- `Release`: close all windows (`ViewerWindowQueue.CloseAllWindows(force)`), kill threads (`ThreadQueue.KillAll(force)`), release WinLib.
- `Event(PLUGINEVENT_SETTINGCHANGE)`, `ClearHistory`, config change in `OnConfiguration`: `ViewerWindowQueue.BroadcastMessage(WM_USER_*)`
  (PostMessage to each registered window, windows may live in different threads).
- Config dialog is modal and non-reentrant (`InConfiguration` flag, `demoview.cpp:83`).

### 4.5 `CWindowQueue` / `CThreadQueue` / `CThread` (shared helpers)

- `CWindowQueue` (`src/plugins/shared/winliblt.h:416`): thread-safe linked list of `HWND`s (`CRITICAL_SECTION`).
  `Add`, `Remove`, `Empty`, `BroadcastMessage` (PostMessage), `CloseAllWindows(force, waitTime, forceWaitTime)` (broadcast `WM_CLOSE`, wait until empty).
- `CThreadQueue` (`auxtools.h:35`): owns thread handles for the plugin. `StartThread(body, param, ...)` uses `CreateThread`
  (not `_beginthreadex`, deliberately: since VC2015 `_beginthreadex` re-loads the module and would keep the DLL
  pinned after `TerminateThread`, see comment `auxtools.cpp:313`), registers the thread with `SalamanderDebug->TraceAttachThread`, and wraps the body in
  `SalamanderDebug->CallWithCallStack` so call-stack macros work. `WaitForExit`, `KillThread`, `KillAll(force, waitTime, forceWaitTime)`
  (waits, then `TerminateThread`s stragglers).
- `CThread` (`auxtools.h:109`): abstract `Body()`; must be heap-allocated, self-deletes after `Body` returns; `Create(queue)`.
  After a successful `Create`, `this` and the returned handle may already be invalid.

### 4.6 How tightly does a viewer depend on the host?

Binary coupling is via interface pointers only (no import library for `salamand.exe`; the standard link line adds just `comctl32.lib`), but the
runtime coupling is substantial. From the viewer plugins in-tree (counts from grep of `SalamanderGeneral->` / `SalamanderGUI->` calls):

| Host interface | Used by viewers for | Required? |
|---|---|---|
| `CSalamanderPluginEntryAbstract` | `GetSalamanderDebug`, `GetVersion`, `LoadLanguageModule`, `GetSalamanderGeneral`, `GetSalamanderGUI`, `SetBasicPluginData`, `SetPluginHomePageURL` | Yes - entry point cannot complete without them |
| `CSalamanderDebugAbstract` | `CALL_STACK_MESSAGE*` (active in release too unless `CALLSTK_DISABLE`), `TRACE_*`, `CThread/CThreadQueue` thread registration | Yes in practice: `dbg.h` dereferences `SalamanderDebug` on every call-stack macro |
| SLG module (via `LoadLanguageModule`) | All strings (`SalamanderGeneral->LoadStr(HLanguage, id)`), dialogs, menus, version-matched to the SPL | Yes |
| `CSalamanderGeneralAbstract` - generic | `SalMessageBox` (every viewer), `LoadStr`, `SetHelpFileName` + `OpenHtmlHelp`, `Alloc/Free/DupStr`, `StrICmp`, `SalGetFileSize`, `SalPathAppend`, `CopyTextToClipboard[W]`, `SafeGetOpenFileName`, `ExecuteAssociation`, `GetErrorText`, `PrintDiskSize`, safe wait window | Yes (but easily stubbed) |
| `CSalamanderGeneralAbstract` - window/placement | `MultiMonGetClipRectByRect`, `MultiMonEnsureRectVisible`, `MultiMonCenterWindow`, `CanUse256ColorsBitmap`, `GetIconLRFlags`, `GetMouseWheelScrollLines/Chars` | Cosmetic |
| `CSalamanderGeneralAbstract` - viewer/panel integration | `SkipOneActivateRefresh` (demoview, dbviewer, ieviewer, mmviewer), `GetNext/PreviousFileNameForViewer`, `IsFileNameForViewerSelected`, `SetUserWorkedOnPanelPath`, `GetMsgBoxParent`, `ViewFileInPluginViewer` (peviewer), `CallPluginOperationFromDisk` (mmviewer) | Only if the viewer supports file navigation / chaining; they need a live panel as the `enumFilesSourceUID` source |
| `CSalamanderGeneralAbstract` - host config / helpers | `GetConfigParameter` (viewer font, tab size, wrap: `SALCFG_VIEWER*`), `EnumConversionTables`/`GetConversionTable`/`GetWindowsCodePage`/`RecognizeFileType` (dbviewer), search objects `AllocSalamanderBMSearchData/REGEXPSearchData`, `AllocSalamanderMaskGroup` (ieviewer) | Per-plugin |
| `CSalamanderGUIAbstract` | `CreateMenuPopup`, `CreateMenuBar`, `CreateToolBar`, `CreateGrayscaleAndMaskBitmaps`, `DisableWindowVisualStyles`, `PrepareToolTipText`, `ArrangeHorizontalLines`, `Attach*` (dialog controls) | The look of the viewer window (menu bar + toolbar in demoview/dbviewer/mmviewer). ieviewer and peviewer use none of it |
| Disk cache / lock handshake | `returnLock` / `lock` / `lockOwner` in `ViewFile`; `UnlockFileInCache` | Needed for correctness with archive/FS files |

Observations:
- The host controls (`CMenuPopup`, `CMenuBar`, `CToolBar`, created with `new` inside `src/plugins3.cpp`, e.g.
  `CSalamanderGUI::CreateMenuPopup`) are the actual widgets; they talk back to the plugin window via messages defined in `spl_gui.h` (`WM_USER_INITMENUPOPUP`,
  `WM_USER_TBDROPDOWN`, `WM_USER_TBGETTOOLTIP`; font refresh after `PLUGINEVENT_SETTINGCHANGE` is done by the plugin calling `SetFont()` on its menubar/toolbar). A viewer that wants the standard look cannot avoid the host's GUI factory.
- Memory crossing the boundary (`CFileData::Name`, `DupStr` results) must use host `Alloc/Free`.
- To run/test a viewer outside Salamander you would have to supply a stub host implementing the abstract
  classes above (all pure virtual, so feasible); `ieviewer`/`peviewer` need very little, `dbviewer`/`mmviewer` a lot.
- The plugin->host dependence is one-sided and stable: version number 103 is the contract; interface growth is append-only by SDK version (`spl_vers.h` history, `doc/how_to_change.txt` is referenced but not present in this repo).

## 5. Shared helper sources compiled into plugins (`src/plugins/shared`)

Not a library: each plugin `.vcxproj` lists the `.cpp` files it needs (`demoview.vcxproj`: `auxtools.cpp`, `dbg.cpp`, `mhandles.cpp`, `winliblt.cpp`).

| File | What it is |
|---|---|
| `winliblt.h/.cpp` (457/1228 lines) | "WinLib light": thin C++ wrapper over HWND/dialogs. `CWindowsObject` -> `CWindow` (subclass/attach via a global atom + `CWindowsManager`), `CDialog`, `CPropertyDialog`/`CPropSheetPage` (`ENABLE_PROPERTYDIALOG`), `CTransferInfo` (DDX-style data transfer), `CWindowQueue`. `InitializeWinLib(pluginName, hInst)` registers two universal window classes named `"<pluginName> - WinLib Universal Window[2]"` - plugin names must differ between plugins; `ReleaseWinLib` unregisters (warns if windows remain). `ooAllocated/ooStatic/ooStandard` control deallocation on `WM_DESTROY` |
| `mhandles.h/.cpp` | `HANDLES(fn(...))` wrappers: leak/mismatched-close tracking for HANDLE/HBITMAP/HKEY/... in debug (`MHANDLES_ENABLE`, set by `plugin_debug.props`); in release they expand to `::fn`. `NOHANDLES(fn)` opt-out, `HANDLES_ADD` for manual registration, `HANDLES_CAN_USE_TRACE()` after debug init |
| `dbg.h/.cpp` | Plugin side of TRACE and CALL-STACK: `TRACE_I/E/C`, `CALL_STACK_MESSAGE1..18`, `SLOW_CALL_STACK_MESSAGE`, defines/uses `extern CSalamanderDebugAbstract* SalamanderDebug`. `TRACE_ENABLE` only in debug props; call-stack on unless `CALLSTK_DISABLE` |
| `auxtools.h/.cpp` | `CThreadQueue`, `CThread` (section 4.5) plus misc small utilities |
| `arraylt.h` | Header-only `TDirectArray<T>` / `TIndirectArray<T>` (plugin-local analogues of host arrays; used by `winliblt.h`) |
| `lukas/` | Grab-bag of utilities by one author, used selectively: `array2.h` (`TDirectArray2`), `str.*`, `messages.*` (`CMessageCenter`/`CMessageListener` pub-sub between plugin components), `utilbase.cpp` (defines the usual plugin globals `SG`, `SalGUI`, `SalamanderDebug`, `DLLInstance`, `HLanguage`), `utilaux.cpp`/`utildlg.cpp`, `lcutils.h` (small macros), `gdi.*` (`CBackbufferedDC`), `resedit.*` (`CResEdit`, PE resource update - used by `zip` SFX), `diff.h` (SES diff - `filecomp`), `counter.h`, `profile.h`, `dumpmem.h`, `killdbg.h` (stubs TRACE/CALLSTACK for projects without them). Referenced by `filecomp`, `pak`, `pictview`, `renamer`, `unarj`, `zip` |
| `sqlite/sqlite3.h` | Header only (563 KB). Included by the host (`src/shiconov.cpp`, loaded lazily from `utils\sqlite.dll`, built from `src/vcxproj/sqlite` using `src/common/dep/sqlite`), not by any plugin in this tree |
| `htmlhelp.h`, `help/en/stop.stp` | HTML Help constants for `OpenHtmlHelp`; help stop-word list |
| `versinfo.rc2`, `statics.rh2` | Shared `VERSIONINFO` template (included by every SPL and SLG; `_LANG` defines SLG mode) and 40 reserved `IDC_STATIC_n` ids |
| `baseaddr_x86.txt`, `baseaddr_x64.txt` | Debug-build preferred base addresses per module (so leak reports can load unloaded modules at the same address); used via `plugin_debug.props` `BaseAddress` |
| `clrtable.dat` | Color table data embedded in the host (`src/salamand.rc2`: `IDC_COLORTABLE RCDATA`); not plugin-specific |
| `vcxproj/*.props` | `plugin_base.props` (`.spl` extension, `OutDir`, `/MP /J`, PCH `precomp.h`, `..\..\shared` include, `ModuleDefinitionFile ..\$(ProjectName).def`, `comctl32.lib`), `plugin_debug/release.props`, `lang_base/debug/release.props` (SLG: `english.slg`, `NoEntryPoint`, `_LANG`), `x86.props`/`x64.props` (`ShortPlatform`), `root.props` (`ShortVSVer=vc2022`) |

## 6. Language modules (.slg)

- Every plugin has a sibling project `lang_<name>.vcxproj` (e.g. `src/plugins/demoview/vcxproj/lang_demoview.vcxproj`)
  compiling `lang/lang.rc` (+ `lang.rc2`, `lang.rh`) as a resource-only DLL with `NoEntryPoint` into
  `$(OPENSAL_BUILD_DIR)salamander\<Cfg>_<Plat>\plugins\<ShortProjectName>\lang\english.slg`. The solution has a `lang_*` project for every plugin except `winscp`.
- Split of resources: SLG = strings, dialogs, menus, version info; SPL (`<name>.rc`/`.rc2`) = language-neutral things
  such as bitmaps, icons, accelerators (`demoview.rc2`: `IDB_PLUGINICO`, `IDB_TOOLBAR16/256`; `demoview.rc`: `IDA_ACCELERATORS`). Both include
  `versinfo.rh2` (per plugin: `VERSINFO_MAJOR/MINORA/MINORB`, `VERSINFO_INTERNAL` = `"DEMOVIEW"` vs `"ENGLISH"` under `_LANG`).
- Loading: plugin calls `salamander->LoadLanguageModule(parent, pluginName)` once from the entry point
  (`plugins1.cpp:1710`). Host: try `<plugin dir>\lang\<Configuration.LoadedSLGName>` (same SLG name as the main app); validate with
  `IsSLGFileValid` (`src/salamdr2.cpp:2956`: VERSIONINFO `FileVersionMS/LS` of SLG must equal the SPL's exactly; reads `\VarFileInfo\Translation` for the language id);
  fallback to the SLG used last time (`LastSLGName` in registry), then `*.slg` scan + `CLanguageSelectorDialog` (or the configured alternate language
  `AltPluginSLGName`). Returns `NULL` -> the plugin must return `NULL` from the entry point. Handle is freed by the host on unload.
- Plugin string access: `SalamanderGeneral->LoadStr(HLanguage, id)` (`demoview.cpp:76`; host `LoadStr` in `src/salamdr2.cpp:33` returns a pointer into a shared rotating 10 KB static buffer - copy strings you must keep).
  `GetCurrentSalamanderLanguageID()` returns the UI language id.
- Resource ids must be distinct from the SPL ones (`demoview.rh2` is shared by both; SLG ids live in `lang.rh`).
- Version coupling consequence: bumping a plugin's `VERSINFO_*` or `VERSINFO_BUILDNUMBER` (`spl_vers.h`, currently 183) requires rebuilding the SLG too.

## 7. Core side (`src/plugins*.cpp`, `src/plugins.h`)

| File | Content |
|---|---|
| `src/plugins.h` (3420 lines) | `PLUGIN_REQVER`; `EnterPlugin/LeavePlugin`; `CPluginInterface{,ForArchiver,ForViewer,ForMenuExt,ForFS,ForThumbLoader}Encapsulation` + `CPluginDataInterfaceEncapsulation`, `CPluginFSInterfaceEncapsulation` (non-virtual wrappers that call `EnterPlugin/LeavePlugin`); declarations of `CSalamanderDebug`, `CGUI*` wrappers, `CSalamanderGUI`, `CSalamanderPasswordManager`, `CSalamanderGeneral`; `CPluginData` (one installed plugin: persisted fields + loaded state + per-plugin `SalamanderDebug/General/GUI/PasswordManager` objects); `CPlugins` (global `Plugins`: `Data` array, `Order`, timers, menu, load/save, install); `CSalamanderPluginEntry`, `CSalamanderRegistry`, `CSalamanderConnect`, `CSalamanderBuildMenu` |
| `src/plugins1.cpp` (3998) | Encapsulation bodies, `CSalamanderDebug` (call-stack `Push/Pop` plumbing), `CSalamanderConnect`, `CSalamanderBuildMenu`, `CSalamanderRegistry` (thin registry wrappers), `CSalamanderPluginEntry` (`SetBasicPluginData`, `LoadLanguageModule`, `AddFSName`), `CPluginData` (`InitDLL`, `Unload`, `Save`, menu init/execute, archiver/viewer/FS/thumb forwarding) |
| `src/plugins2.cpp` (3714) | `CPlugins`: `Load/Save/LoadOrder` (registry), `AddPlugin`, `Remove`, `CheckData`, `FindDLL`, `GetViewerIndex`/`GetPanelViewIndex`..., `ReadPluginsVer`, `AutoInstallStdPluginsDir`, `TestAll/LoadAll/HandleLoadOnStartFlag`, `UnloadAll`, Plugins-menu building and command routing (`InitMenuItems`, `ExecuteMenuItem`, `HelpForMenuItem`, hotkeys, "Last Command"), events broadcast, `IsPluginUnsupportedOnX64` |
| `src/plugins3.cpp` (604) | "GUI exposed to plugins": `CSalamanderGUI` factory (`new CMenuPopup`, `new CMenuBar`, `new CToolBar`, `Attach*` -> `C*ForPlugin` controls) |
| `src/plugins4.cpp` (423) | Plugin display order (`AddPluginToOrder`, `ChangePluginsOrder`, `ShowInBar`, `ShowInChDrv`) and FS timers (`AddPluginFSTimer`, `HandlePluginFSTimers`) |
| `src/zip.cpp` | Despite the name, holds ~250 of the `CSalamanderGeneral::*` method bodies (`ViewFileInPluginViewer` at line 2622 + free function at ~2430; `GetNextFileNameForViewer` ~3953; disk-cache methods; panel access) together with packer/unpacker config |
| elsewhere | `CSalamanderSafeFile` (`src/safefile.cpp`), `GetSalamanderZLIB` (`salzlib.cpp`), `GetSalamanderBZIP2` (`salbzip2.cpp`), password manager (`pwdmngr.cpp`), `IsSLGFileValid` (`salamdr2.cpp`), plugin viewer dispatch (`fileswn5.cpp:ViewFile`), thumbnails (`fileswn1.cpp`, `fileswn3.cpp`), plugin startup (`salamdr1.cpp:4256-4285`), unload on exit (`mainwnd3.cpp:6559` `Plugins.UnloadAll`) |

Registry layout (under the configuration root, `src/mainwnd2.cpp:713-761`): `Plugins` (one subkey per plugin: Name, DLL, Version, Copyright,
Extensions, Description, LastSLGName, HomePage, PluginIconList, Functions, Load On Start, Configuration Key, FS Name, Menu subkey, ThumbnailMasks, ...),
`Plugins Configuration\<RegKeyName>` (plugin's own settings, written through `CSalamanderRegistryAbstract`), `Plugins Order`.

Failure handling worth knowing: a plugin that crashes is blamed via call-stack (`CSalamanderDebug::Push` records messages from plugin
code; `SetPluginBugReportInfo(message, email)` customizes the Bug Report dialog - `demoview` sets it in the entry point).

## 8. Minimal viewer plugin checklist (based on `src/plugins/demoview`)

1. Copy `src/plugins/demoview` to `src/plugins/<name>`; rename `demoview.*`, `lang_demoview.*`; update `versinfo.rh2` (`VERSINFO_INTERNAL`, version, description) and `.def` (`LIBRARY <NAME>.SPL`, two exports).
2. `precomp.h`: include order `spl_com.h, spl_base.h, spl_gen.h, spl_menu.h(if used), spl_view.h, spl_vers.h, spl_gui.h, dbg.h, mhandles.h, arraylt.h, winliblt.h, auxtools.h`. Define globals: `SalamanderDebug`, `SalamanderVersion`, `SalamanderGeneral`, `SalamanderGUI`, `DLLInstance` (in `DllMain`), `HLanguage`.
3. Projects: `vcxproj/<name>.vcxproj` imports `x86/x64.props`, `plugin_base.props`, `plugin_release/debug.props`, own `<name>.props` (`WINVER=0x0601`, `ShortProjectName`); compile `precomp.cpp` (/Yc) + your files + `shared/{auxtools,dbg,mhandles,winliblt}.cpp`; `lang_<name>.vcxproj` for the SLG; add both to `src/vcxproj/salamand.sln` (+ build dependency).
4. Exports: `int WINAPI SalamanderPluginGetReqVer() { return LAST_VERSION_OF_SALAMANDER; }` and `SalamanderPluginEntry`:
   - set `SalamanderDebug`, `SalamanderVersion`; `HANDLES_CAN_USE_TRACE()`; reject if `SalamanderVersion < LAST_VERSION_OF_SALAMANDER` (message `REQUIRE_LAST_VERSION_OF_SALAMANDER`);
   - `HLanguage = salamander->LoadLanguageModule(salamander->GetParentWindow(), PluginNameEN)` -> `NULL` => return `NULL`;
   - fetch `SalamanderGeneral`, `SalamanderGUI`; `SetHelpFileName("<name>.chm")`;
   - `InitializeWinLib(PluginNameEN, DLLInstance)` (+ `SetWinLibStrings`, `SetupWinLibHelp`), load accelerators;
   - `SetBasicPluginData(name, FUNCTION_VIEWER | FUNCTION_LOADSAVECONFIGURATION | FUNCTION_CONFIGURATION, version, copyright, description, "<REGKEY>")`;
   - optional `SetPluginHomePageURL`, `SetPluginBugReportInfo`; `return &PluginInterface`.
5. `CPluginInterface : CPluginInterfaceAbstract`: implement all 14 methods; `GetInterfaceForViewer()` returns your viewer object, other getters `NULL`; `Release` closes windows + `ThreadQueue.KillAll` + `ReleaseWinLib` + destroy accelerators and returns TRUE only when everything is gone; `Load/SaveConfiguration` with a `ConfigVersion`.
6. `Connect`: `AddViewer("*.ext", FALSE)`; optionally menu items / icons / `SetThumbnailLoader`. Use `ConfigVersion < N` + `AddViewer(..., TRUE)` for later additions.
7. `CPluginInterfaceForViewer::CanViewFile` (cheap signature check, no UI) and `ViewFile` using the thread pattern from section 4.3 (event handshake, copy any needed `viewerData` by value, lock handling).
8. Window class derived from `CWindow` registered via `CWINDOW_CLASSNAME2`; on `WM_CREATE` register in `CWindowQueue`; on `WM_DESTROY` remove, signal lock, `PostQuitMessage`; handle `WM_ACTIVATE` -> `SkipOneActivateRefresh`; message loop in the thread.
9. If you use host menu/toolbar: `SalamanderGUI->CreateMenuPopup/CreateMenuBar/CreateToolBar`, `LoadFromTemplate(HLanguage, template, enablers, ...)`, forward `IsMenuBarMessage`, handle `WM_USER_INITMENUPOPUP`, `WM_USER_TBDROPDOWN`, `WM_USER_TBGETTOOLTIP`, `WM_USER_SETTINGCHANGE`-style font updates; destroy them in `WM_DESTROY`.
10. Put strings/dialogs/menus in `lang/lang.rc*`; bitmaps/accelerators in `<name>.rc`. Keep `VERSINFO_*` identical in SPL and SLG.
11. Build, place `<name>.spl` + `lang\english.slg` under `plugins\<name>\`; start Salamander (new plugins found by `AutoInstallStdPluginsDir` after a version bump, or add via Plugins Manager); verify the viewer appears in Options -> Viewers.

## 9. Pitfalls / things that look odd

- `CSalamanderGeneral` implementation lives mostly in `src/zip.cpp`; `plugins*.cpp` hold only the plugin-management side.
- `SalamanderPluginEntry` returning `NULL` after `SetBasicPluginData` is fine; not calling `SetBasicPluginData` produces "plugin invalid" and unload.
- Capabilities cannot be removed from an installed plugin (only added); changing `FUNCTION_*` downwards requires the user to remove and re-add the plugin.
- `AddViewer/AddPanelArchiver` with `force == TRUE` on every load resurrects masks the user deleted - use a config version.
- Do not call `ViewFileInPluginViewer` from the entry point or a non-main thread (both rejected with `TRACE_E`).
- All plugin threads must be gone when `Release` returns TRUE (`FreeLibrary` follows immediately); use `CThreadQueue` and avoid `_beginthreadex` (see `auxtools.cpp:313`).
- Thumbnail plugin code runs on the host's icon thread; don't touch the main-thread-only API there.
- Two plugins loaded in the same process must use different `pluginName` for `InitializeWinLib`, or the universal window class names collide.
- x64: only WinSCP is explicitly flagged as unsupported (`IsPluginUnsupportedOnX64`); PictView x64 talks to a 32-bit `salpvenv.exe` helper (`PICTVIEW_DLL_IN_SEPARATE_PROCESS`, `src/plugins/pictview/precomp.h:23`).
