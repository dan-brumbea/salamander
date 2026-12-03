# Open Salamander: core architecture (`salamand.exe`)

Scope: the core executable, i.e. `src/*.cpp` and `src/*.h` (project `src/vcxproj/salamand.vcxproj`).
Plugins (`src/plugins`) and the shared libraries (`src/common`, `src/plugins/shared`) are covered in
[03-plugin-system.md](03-plugin-system.md) and [06-common-libraries.md](06-common-libraries.md).
File references are relative to the repository root. Everything below was checked against the code at
commit `a201fa3`; where I could not verify something I say so.

## 1. Orientation

| Fact | Evidence |
|---|---|
| Pure Win32/C++, ANSI `char` strings, no MFC. Windowing is done with the in-house **WinLib** (`CWindow`, `CDialog`, `CWindowsManager`) from `src/common/winlib.h`. | `src/common/winlib.h` |
| Compiled with `/J` (plain `char` is **unsigned**); the code indexes `LowerCase[]`-style tables with `char` and checks this at start-up. | `src/vcxproj/sal_base.props`; check at top of `WinMainBody()` in `src/salamdr1.cpp` |
| Minimum OS is Windows 7 (`WINVER=0x0601`); startup shows a message box on anything older. | `sal_base.props`; `src/salamdr1.cpp` |
| Every `.cpp` includes `src/precomp.h` (PCH). It pulls in the common libs, the **plugin SDK headers** (`spl_*.h`) and the core headers. `INSIDE_SALAMANDER` is defined for the core build and unlocks core-only parts of the SDK headers. | `src/precomp.h`, `sal_base.props` |
| Large classes are split across numbered files (`fileswn0..b.cpp`, `mainwnd1..5.cpp`, `plugins1..4.cpp`, `salamdr1..7.cpp`, `dialogs*.cpp`, `toolbar1..8.cpp`). The number is not a layer, only a split of one big class or a grab bag of helpers. | file listing |
| Globals are everywhere: `MainWindow`, `Configuration`, `Plugins`, `Associations`, `Shares`, `TaskList`, `DiskCache`, `PackerConfig`... (see `src/salamdr1.cpp` top, `src/cfgdlg.h:1209`, `src/plugins.h:3406`). | |

Executables built next to the core (all under `src/<name>/`, projects in `src/vcxproj/<name>/`):

| Binary | Role | Notes |
|---|---|---|
| `salmon.exe` | Out-of-process crash reporter (minidump, bug report, upload) | started by `salamand.exe` from `utils\` before the CRT starts; see section 7.6 |
| `salextx86.dll` / `salextx64.dll` (`src/shellext`) | Explorer shell extension (copy hook + context menu) that talks to Salamander through shared memory | registered at startup if found in `utils\` (`src/salamdr1.cpp`, `SECRegisterToRegistry`) |
| `salopen.exe` | Small helper that opens a file/association out of process: Salamander writes the file name into shared memory and launches `utils\salopen.exe` (option "Use salopen.exe") | `SalOpenInit/SalOpenExecute`, `src/salamdr4.cpp:~1710-1800` |
| `salspawn.exe` | Launcher for 16-bit DOS archivers | `SPAWN_EXE_NAME`, `src/pack1.cpp:23`, `src/pack3.cpp:375` |
| `tserver` (Trace Server) | Receives `TRACE_I/E` messages from debug builds | `src/tserver` |
| `translator` | Editor for `.slg` language modules | `src/translator`, language resources in `src/lang` |
| `setup`, `sfx7zip` | Installer and self-extractor | out of scope |

## 2. Startup, message loop, shutdown

### 2.1 Entry chain (`src/salamdr1.cpp`)

| Step | Function | What happens |
|---|---|---|
| 1 | `MyEntryPoint()` (line ~92) | Custom linker entry (`/ENTRY:MyEntryPoint`). Calls `SalmonInit()` first, so the crash reporter exists before almost any other code runs. If Salmon fails, shows an error and exits. Then calls the real CRT entry `WinMainCRTStartup()`. |
| 2 | `WinMain()` (line ~4724) | Wraps everything in `__try / __except (CCallStack::HandleException(...))`; on an unhandled exception it ends with `TerminateProcess`. Installs an MSVC runtime-check handler. |
| 3 | `WinMainBody()` (line ~3515) | The real start-up, message loop and shutdown (one 1200-line function that uses `goto EXIT_n` cleanup labels). |

### 2.2 Initialization order in `WinMainBody()`

Approximate order (each step may bail out through the `EXIT_*` ladder):

1. `SetErrorMode(SEM_FAILCRITICALERRORS)`, `MainThreadID`, main thread priority set to `ABOVE_NORMAL`, `SetTraceProcessName("Salamander")`, `OleInitialize`.
2. OS/version flags (`Windows7AndLater` ...), `RunningAsAdmin` (integrity level), `Windows64Bit`.
3. `TaskList.Init()` (shared process list, see 2.4), `InitializeWinLib()`, `LoadSaveToRegistryMutex.Init()`.
4. `GetUpgradeInfo()` (installer left an `AutoImportConfig` hint), then read the language name from the registry. Pick or ask for an `.slg` language module (`CLanguageSelectorDialog`), `LoadLibrary("lang\\<name>.slg")` into `HLanguage`, validate it with `IsSLGFileValid`, tell Salmon the language (`SalmonSetSLG`).
5. `ParseCommandLineParameters()` (`-l -r -a -c -i -t -o -p`, see 2.4), compatibility-mode and beta-expiration checks.
6. Splash screen (`SplashScreenOpen`, `src/logo.cpp`), `InitCommonControlsEx`.
7. `PackerFormatConfig / ArchiverConfig / PackerConfig / UnpackerConfig .InitializeDefaultValues()`.
8. `ImportConfiguration()` of `config.reg` if present, `FindLatestConfiguration()` (migrate from older registry roots), `InitializeShellib()`, `CheckOnlyOneInstance()`.
9. Core subsystems, each with a matching `Release*` in the `EXIT_n` ladder: `InitDefaultDir`, `InitLocales`, `InitPreloadedStrings`, `InitializeCheckThread` + `InitializeFind`, `InitializeDiskCache`, `InitializeConstGraphics`, `InitializeGraphics`, `InitializeMenu` + `BuildSalamanderMenus`, `InitializeThread` (**starts the snooper**), `InitializeViewer`, `InitWorker`, `InitSalShLib`, `InitShellIconOverlays`, `InitFileNamesEnumForViewers`, `Shares.Refresh()`, `Associations.ReadAssociations()`, shell-extension DLL registration.
10. Register window classes (`CFILESBOX_CLASSNAME`, `CMAINWINDOW_CLASSNAME = "SalamanderMainWindowVer25"`, ...), `new CMainWindow`, `MainWindow->Create(...)`. Panels, toolbars, rebar and the edit line are created in `CMainWindow::WindowProc(WM_CREATE)` (`src/mainwnd3.cpp:1000`).
11. `SystemPolicies.LoadFromRegistry()`, **`MainWindow->LoadConfig()`** (`src/mainwnd2.cpp:2519`), show the window, `RefreshDirs()`, focus left panel.
12. `Plugins.ReadPluginsVer()`, `Plugins.AutoInstallStdPluginsDir()` (first run or version bump), `Plugins.HandleLoadOnStartFlag()`, optional `Plugins.LoadAll()`; save the new configuration if needed, `TaskList.SetProcessState(RUNNING)`, `SalmonCheckBugs()`.

### 2.3 Message loop and idle processing

The loop is hand-written in `WinMainBody()` (`src/salamdr1.cpp` ~4363-4640), not a plain `GetMessage` loop:

- `GetMessage` blocks; after each dispatched message `PeekMessage` is used to test whether the queue is empty. When it is, **idle processing** runs: `MainWindow->OnEnterIdle()` (`src/mainwnd1.cpp:3058`) refreshes command-enabled states (`RefreshCommandStates`), the plugin bar / drive bar, and the visible-items arrays used by the icon reader.
- Global `SalamanderBusy` (TRUE while handling any message except a few "connect/shutdown" ones) lets other code (snooper callbacks, the shell extension, the control thread of `TaskList`) learn whether the main thread is idle. Work that must not run while "busy" is deferred to idle via flags: `ChangeLeftPanelToFixedWhenIdle`, `ExecCmdsOrUnloadMarkedPlugins`, `OpenPackOrUnpackDlgForMarkedPlugins`, `CommandLineParams.RequestUID` (activation of an existing instance), etc.
- Keyboard routing: `CMenuBar::IsMenuBarMessage` gets the first chance (so menus need no keyboard hook), then `IsDialogMessage` for dialogs, then `TranslateAccelerator` with `AccelTable1` and (when not in edit mode) `AccelTable2`.
- Commands are `WM_COMMAND` with `CM_*` ids (`src/resource.rh2`), handled in the giant `CMainWindow::WindowProc` (`src/mainwnd3.cpp:995`, `case WM_COMMAND` at ~2026). Private messages are `WM_APP + n` constants in `src/consts.h` (87 `WM_USER_*` defines, e.g. `WM_USER_REFRESH_DIR`, `WM_USER_CLOSE_MAINWND`).

### 2.4 Command line, single instance

`ParseCommandLineParameters()` (`src/salamdr1.cpp:~3355`) fills `CCommandLineParams` (`src/tasklist.h`): `-l/-r/-a` panel paths, `-c` alternative config file, `-i` icon index, `-t` title prefix, `-o` behave as "only one instance", `-p` activate panel. `config.reg` next to the exe (or in `%APPDATA%`) is imported at start-up.

`CTaskList` (`src/tasklist.cpp/.h`) keeps a shared-memory process list (`CProcessList`, max 500 items) plus a control thread (`FControlThread`). It serves "only one instance" activation and the Tasks dialog (break/terminate/highlight another instance); each item also records the PID of that instance's Salmon so a "break in" request can reach the right reporter. `CheckOnlyOneInstance()` is in `src/salamdr2.cpp:1907`. If activation is requested, the running instance stores the params in `CommandLineParams` and wakes the main thread with `WM_USER_WAKEUP_FROM_IDLE`.

### 2.5 Shutdown

- Close is requested through `WM_USER_CLOSE_MAINWND` / `WM_USER_FORCECLOSE_MAINWND` (not plain `WM_CLOSE`) and Windows `WM_QUERYENDSESSION` / `WM_ENDSESSION`. Handler: `src/mainwnd3.cpp:6130`.
- Order inside the handler: (critical shutdown) back up the registry key to `<root>.backup.63A7CD13` -> unload all plugins (`Plugins.UnloadAll`) -> ask both panels to close their paths (`PrepareCloseCurrentPath` / `CloseCurrentPath`, may refuse) -> `SaveConfig()` if `Configuration.AutoSave` -> `DiskCache.PrepareForShutdown()` -> `MainWindowCS.SetClosed()` -> `DestroyWindow`.
- On shutdown/logoff a `CWaitWindow` and `RegistryWorkerThread.StartThread()` are used so the main thread keeps pumping messages while the registry is written (otherwise Windows marks the process "not responding").
- After the loop exits, `WinMainBody()` waits up to ~1 s for windows to close, calls `DestroySafeWaitWindow`, `TerminateAuxThreads`, then releases in roughly reverse init order (`TerminateThread` = stop snooper, `ReleaseViewer`, `ReleaseWorker`, `ReleaseWinLib`, `ReleaseFind`, ...), frees `HLanguage`, `OleUninitialize`.

## 3. Main window and panels

### 3.1 Class map

| Class | Files | Role |
|---|---|---|
| `CMainWindow : CMainWindowAncestor : CWindow` | `src/mainwnd.h`, `mainwnd1..5.cpp` | Top-level frame. Owns `LeftPanel`, `RightPanel` (`CFilesWindow*`), `EditWindow` (command line), rebar `HTopRebar` with `MenuBar`, `TopToolBar`, `PluginsBar`, `UMToolBar` (user menu), `HPToolBar` (hot paths), `DriveBar`, `DriveBar2`, `MiddleToolBar`, `BottomToolBar`, tooltip, histories, `HotPaths`, `ViewTemplates`, `UserMenuItems`, `ViewerMasks`, `EditorMasks`, `HighlightMasks`, `DetachedFSList`. `GetActivePanel()` is in the ancestor. |
| `CFilesWindow : CFilesWindowAncestor : CWindow` | `src/fileswnd.h` (1700+ lines), `fileswn0..b.cpp` | One panel. The ancestor keeps the "current location" state privately (`Path`, `PanelType`, `ArchiveDir`, `ZIPArchive`, `ZIPPath`, `PluginFS`, `PluginFSDir`); the derived class holds everything else (sort, columns, selection, quick search, icon cache, threads). |
| `CFilesBox : CWindow` | `src/filesbox.h`, `filesbx1.cpp` | Custom owner-drawn **virtual list** inside a panel: item layout for the 5 view modes (`vmBrief, vmDetailed, vmIcons, vmThumbnails, vmTiles`), scroll bars, painting. Contains `CHeaderLine` and `CBottomBar` (`filesbx2.cpp`). It only knows item *indexes*; data comes from the owning `CFilesWindow` (`Dirs` first, then `Files`). |
| `CStatusWindow` (x2) | `src/stswnd.h/.cpp` | The directory line (`DirectoryLine`) and the status line (`StatusLine`) of a panel. |
| `CFilesMap` | `src/filesmap.cpp` | Rubber-band selection box. |
| `CQuickRenameWindow`, `CEditWindow` | `fileswnd.h`, `src/editwnd.cpp` | In-place rename, and the command line under the panels. |

Panel type (`CPanelType`, `src/fileswnd.h:32`): `ptDisk` (a normal or UNC path), `ptZIPArchive` (inside an archive, whether handled by a plugin or an external packer), `ptPluginFS` (a plugin file system). `CFilesWindow::Is(type)` tests it. Most panel code has three branches on this.

### 3.2 File-name list data structures

- **`CFileData`** (`src/plugins/shared/spl_com.h:200`) is the per-item record: `Name` (heap allocated, **must be on Salamander's heap**), `Ext` (pointer into `Name`), `Size`, `Attr`, `LastWrite`, `DosName`, `PluginData` (opaque to the core), `NameLen` plus a block of bit flags (`Hidden`, `IsLink`, `IsOffline`, `IconOverlayIndex`, `Selected`, `Shared`, `Archive`, `SizeValid`, `Dirty`, `CutToClip`, `IconOverlayDone`). It has no destructor on purpose.
- `VALID_DATA_*` bits (same header) tell which `CFileData` members are meaningful for the current listing; the panel keeps them in `ValidFileData` and `CFilesWindow::DeleteColumnsWithoutData()` hides columns for which no data exists.
- **`CFilesArray : TDirectArray<CFileData>`** (`src/salamand.h:30`) with a `DeleteData` switch: when FALSE the array is a *shallow copy* and `Destroy`/`Delete` only detach.
- A panel holds **two arrays**: `Dirs` and `Files` (`src/fileswnd.h:503`). `Dirs` is shown first; for disk paths the `..` entry is `Dirs[0]` and is excluded from sorting. List-box index `i` maps to `Dirs[i]` if `i < Dirs->Count`, else `Files[i - Dirs->Count]`.
- Ownership differs per panel type. `ptDisk`: `Files/Dirs` own the data (`SetDeleteData(TRUE)`, filled in `CFilesWindow::ReadDirectory`). `ptZIPArchive` / `ptPluginFS`: `ArchiveDir` / `PluginFSDir` (`CSalamanderDirectory`, `src/zip.h:148`) own a tree of `CFilesArray`s; `Files/Dirs` are shallow copies of the current level (`GetArchiveDirFiles/Dirs`, `GetFSFiles/Dirs`).
- **`CSalamanderDirectory`** (`src/zip.h`, implemented at the end of `src/zip.cpp`) is the in-memory directory tree that plugins fill through `CSalamanderDirectoryAbstract`; `CPluginDataInterfaceAbstract` supplies extra column data via `CFileData::PluginData` (`CFilesWindow::PluginData`).
- Selection is the `Selected` bit in each `CFileData` plus the counter `SelectedCount`, which must be updated everywhere the bit changes.
- **`CIconCache : TDirectArray<CIconData>`** (`src/icncache.h`): per-panel cache of icons/thumbnails keyed by file name; filled by the icon reader thread. `CVisibleItemsArray` (`fileswnd.h:639`) tells the reader which names are currently on screen so those load first.
- Sorting: `CSortType` = `stName, stExtension, stTime, stSize, stAttr` (`src/sort.h`). Comparators and the optional "regional settings"/"detect numbers" string compare live in `src/sort.cpp`; the driver `SortFilesAndDirectories()` is in `src/fileswn3.cpp:1623` and `CFilesWindow::SortDirectory()` at `fileswn3.cpp:1684`. A comment warns that the sort logic must stay in sync with `RefreshDirectory`, `ChangeSortType` and `CompareDirectories`.

### 3.3 Loading, showing and refreshing a listing

1. A path change goes through `CFilesWindow::ChangePathToDisk / ChangePathToArchive / ChangePathToPluginFS` (`src/fileswn2.cpp`). Before leaving a path `PrepareCloseCurrentPath` / `CloseCurrentPath` are called (plugins can veto).
2. Path accessibility is tested through `SalCheckPath` (`src/salamdr5.cpp:251`), which runs the probe in a pool of up to 30 `CheckPath` threads (`NUM_OF_CHECKTHREADS`) so a dead network share cannot freeze the UI; a "safe wait window" (own thread) appears after 2 s.
3. `CFilesWindow::ReadDirectory(parent, isRefresh)` (`src/fileswn3.cpp:53`) clears the arrays, `SleepIconCacheThread()`, resets `IconCache`, then
   - `ptDisk`: `FindFirstFile/FindNextFile` loop filling `CFileData` (honours ESC with a cancel prompt after 2 s), applies hidden/filter rules, notes sharing info from `Shares`, decides `UseSystemIcons`/`UseThumbnails` from drive type, then `WakeupIconCacheThread()`;
   - `ptZIPArchive` / `ptPluginFS`: asks the plugin data interface to set up the view (`PluginData.SetupView`) and takes shallow copies of the current archive/FS directory.
4. `SortDirectory()`, then `RefreshListBox()` hands the item count and top index to `CFilesBox::SetItemsCount()`.
5. Painting is owner-drawn in `fileswn4.cpp` (`DrawBriefDetailedItem`, `DrawTileItem`, `DrawIconThumbnailItem`); the header and column widths are in `fileswn9.cpp` / `filesbx2.cpp`.
6. **Refresh**: the snooper (3.4) posts `WM_USER_REFRESH_DIR` / `WM_USER_S_REFRESH_DIR` to the panel; `CFilesWindow::WindowProc` (`src/fileswnb.cpp:529`) calls `RefreshDirectory()` (`src/fileswn0.cpp:2251`). It keeps focus and top index, re-reads, merges the old listing with the new one (items sorted by name so selection, icons and focus survive) and moves already loaded icons into the new `IconCache`. `BeginStopRefresh()/EndStopRefresh()` (`CStopRefreshStack`, `src/salamdr3.cpp`) suppress refreshes while a nested message loop is running.
7. Changes made by other code (worker, plugins, drag-drop) are broadcast with `CMainWindow::PostChangeOnPathNotification(path, includingSubdirs)`; both panels and open plugin FS decide whether to refresh (`CFilesWindow::AcceptChangeOnPathNotification`, `fileswn7.cpp`).

### 3.4 What the numbered panel files contain

| File | Main content (from method names) |
|---|---|
| `fileswn0.cpp` | keyboard/char handling, list-box adapter methods, `RefreshDirectory`, quick search |
| `fileswn1.cpp` | constructor/destructor (creates the icon reader thread), selection ops, `CommonRefresh`, hot paths, icon-thread sleep/wakeup, icon reader thread body |
| `fileswn2.cpp` | all `ChangePathTo*`, `ChangeSortType`, `Execute`, drive/network connect/disconnect, view templates |
| `fileswn3.cpp` | `ReadDirectory`, `SortDirectory`, `ChangeDir`, `ChangeDrive`, drive icon, filter symbol |
| `fileswn4.cpp` | item drawing |
| `fileswn5.cpp` | view/edit/rename/quick rename/create dir/attributes/convert/find-file commands |
| `fileswn6.cpp` | **operation script builders** (`BuildScriptMain/Main2/Dir/File`), `MoveFiles`, `DropCopyMove`, `CalculateDirSizes`, `MakeFileList` |
| `fileswn7.cpp` | `Pack`, `Unpack`, ZIP-specific helpers, change-notification handling |
| `fileswn8.cpp` | delete (`FilesAction`, Recycle Bin), e-mail files, open in other panel |
| `fileswn9.cpp` | clipboard (copy/cut/paste incl. into archives and FS), columns template, drag image, mouse events |
| `fileswna.cpp`, `fileswnb.cpp`, `filesmap.cpp` | drag-drop to archive/FS, visible items array, `CFilesWindow::WindowProc`, thumbnails size, view-by menus, rubber-band selection |

## 4. Threading model

Almost everything UI-related runs on the **main thread** (`MainThreadID`; priority `ABOVE_NORMAL`, lowered to `NORMAL` while a plugin menu command executes). Other threads are created with `CreateThread` (not `_beginthreadex`) and follow one convention: `ThreadXxx` (creates a `CCallStack` local) -> `ThreadXxxEH` (`__try/__except(CCallStack::HandleException)`, ends with `TerminateProcess`) -> `ThreadXxxBody`. Each names itself with `SetThreadNameInVCAndTrace("...")`. Other threads must not touch `MainWindow` directly; they use `MainWindowCS.LockIfNotClosed()` (`src/mainwnd.h:752`) or `PostMessage`.

| Thread | Started by / where | Purpose | Sync |
|---|---|---|---|
| **Worker** ("Worker") | `StartWorker()` `src/worker.cpp:8226`, called by the progress dialog (`src/dialogs.cpp:673`) | Executes one `COperations` script (copy, move, delete, attributes, convert, count size) | events `WContinue`, `WorkerNotSuspended`, shared `CancelWorker`/progress ints; `COperations::StatusCS` for speed meters |
| **Progress dialog** ("ProgrDlg") | `StartProgressDialog()` `src/dialogs.cpp:348` | Each file operation gets its own thread running a `CProgressDialog` (created with a NULL parent and run with its own dialog loop), so several operations can run at once. Registered in `ProgressDlgArray` (`src/salamdr6.cpp`) | `ContEvent` hand-shake; on exit posts `PostChangeOnPathNotification` for `WorkPath1/2` |
| **Snooper** ("Snooper") | `InitializeThread()` `src/snooper.cpp:429` | Directory change notifications: waits on `FindFirstChangeNotification` handles of both panels, the LanMan "shares" registry key, and control events; posts refresh messages to panels | `DataUsageMutex` + `WantDataEvent`/`ContinueEvent` handshake: the main thread asks the snooper to release the shared `WindowArray`/`ObjectArray` (`AddDirectory/ChangeDirectory/DetachDirectory`); `BeginSuspendMode/EndSuspendMode` pause refreshes during operations and send them at the end |
| **SafeHandleKiller** | `InitializeThread()` | Closes change-notification handles without hanging the main thread (closing can block on dead network paths) | `SafeFindCloseCS`, events |
| **IconsReader** (one per panel, 2 total) | `CFilesWindow` constructor `src/fileswn1.cpp:1342`, body `IconThreadThreadFBody` | Reads icons, overlays and thumbnails for the panel's `IconCache`; thumbnails call plugin thumbnail loaders (`CSalamanderThumbnailMaker`, `src/thumbnl.cpp`) | `ICEventTerminate`/`ICEventWork`, `ICSleep` + `ICSleepSection`: the main thread must call `SleepIconCacheThread()` before touching `Files/Dirs/IconCache/PluginData` and `WakeupIconCacheThread()` after |
| **CheckPath** (pool, up to 30) | `InitializeCheckThread()` `src/salamdr5.cpp:53` | Non-blocking "is this path accessible" test with timeout | `CheckPathCS`, `ThreadCheckState[]` |
| **SafeWaitWindow** | `CreateSafeWaitWindow()` `src/salamdr2.cpp:~480` | Shows a wait/cancel window while the main thread is blocked in slow I/O | `SafeWaitMessage*` globals + critical sections |
| **Viewer** (one per window) | `OpenViewer()` `src/viewer2.cpp:158` | Each internal viewer window runs its own message loop in its own thread; tracked by `ViewerWindowQueue` and `AddAuxThread` | `ViewerContinue` event, `ViewerMasksCS` for the masks the main thread edits |
| **FindDialog** + **Grep** | `src/find.cpp:2199`, `src/finddlg1.cpp:2048` | Find Files dialog in its own thread (`FindDialogQueue`); the search itself in a `GrepThreadF` thread | `FindDialogContinue` event; messages `WM_USER_ADDFILE/ADDLOG` |
| **DiskCache** | `src/cache.cpp:842` (`CCacheHandles`) | Watches "lock" handles of temp files (unpacked from archives/FS) and deletes them when released | cache critical sections |
| **RegistryWorker** | `src/regwork.cpp:342` | Does registry calls off the main thread while the main thread pumps messages (used during shutdown/logoff) | `WorkReady/WorkDone` events |
| **UMIconReader** | `src/salamdr3.cpp:2352` (`CUserMenuIconBkgndReader`) | Loads User Menu icons in the background; result delivered by `WM_USER_USERMENUICONS_READY` | `CS`, thread UIDs |
| **TaskList control** | `src/tasklist.cpp:405` | Serves requests from other Salamander processes | shared memory + mutex |
| **BugReport** | `src/callstk.cpp:243` | Created with the first `CCallStack`; builds the textual bug report | events `TBRData.*` |
| Misc | `NBWNetAC3Thread` (`WNetAddConnection3` with timeout, `src/drivelst.cpp`), `ReadCDVolNameThreadF` (CD volume names), `AutoConfig` (`src/packac.cpp:132`, searches disk for packers), `MapiSendMailThread` (`src/mapi.cpp`), `CAnimate` (`src/gui.cpp`) | | |

`AddAuxThread()` / `TerminateAuxThreads()` (`src/salamdr3.cpp`, array `AuxThreads` at line 632) register worker threads (viewers, safe-wait window, ...) and force-terminate stragglers at exit.

## 5. File operations (copy / move / delete / attrs)

The flow is **build a script in the main thread, execute it in a worker thread**:

1. A command (`CFilesWindow::FilesAction`, `MoveFiles`, `ChangeAttr`, `Convert`, `DropCopyMove`) shows the user dialogs and asks the panel to build a `COperations` script via `BuildScriptMain` -> `BuildScriptDir` / `BuildScriptFile` (`src/fileswn6.cpp`). `COperations : TDirectArray<COperation>` (`src/worker.h:226`) is a flat list of `COperation { Opcode, Size, FileSize, SourceName, TargetName, Attr, OpFlags }`; opcodes (`COperationCode`): `ocCopyFile, ocMoveFile, ocDeleteFile, ocCreateDir, ocMoveDir, ocDeleteDir, ocDeleteDirLink, ocChangeAttrs, ocCountSize, ocConvert, ocLabelForSkipOfCreateDir, ocCopyDirTime`. It also carries sizes for progress, free-space data, flags (`OverwriteOlder`, `CopySecurity`, `PreserveDirTime`, `StartOnIdle`...) and speed-limit state.
2. `StartProgressDialog(script, caption, attrsData, convertData)` (`src/dialogs.cpp:348`) starts the "ProgrDlg" thread; its `CProgressDialog` starts the "Worker" thread through `StartWorker`.
3. `ThreadWorkerBody` (`src/worker.cpp:7798+`) walks the script and does the I/O (`DoCopyFile`, async/overlapped copy with buffer-size adaption, ADS and security copying, Recycle Bin, confirmation dialogs with "skip all"/"overwrite all" state in `CProgressDlgData`). Ask-the-user prompts are shown from the worker thread over the progress dialog.
4. `COperationsQueue` (`worker.h:349`) serializes disk copy/move operations ("start on idle"/queue mode).
5. When done, the dialog thread posts change notifications for `WorkPath1/WorkPath2`, which refresh the panels.

Archive pack/unpack **does not** use this worker; it goes through `pack*.cpp`/plugins (section 7.1), with its own progress dialog (`CZIPUnpackProgress`, `src/zip.cpp`).

## 6. Configuration persistence

| Aspect | Detail |
|---|---|
| Storage | Windows registry, `HKEY_CURRENT_USER\Software\Open Salamander\5.0` (`SalamanderConfigurationRoots[0]`, `src/mainwnd2.cpp:152`). The array continues with every older Altap Salamander key (4.0 ... 1.x) so settings can be **migrated** (`FindLatestConfiguration`, `src/mainwnd2.cpp:1087`; `GetUpgradeInfo`, line 801; `DeleteOldConfigurations`, line 1261). |
| Version | `THIS_CONFIG_VERSION = 104` (`mainwnd2.cpp:142`, "5.00, first Open Salamander release"), stored under subkey `Version` value `Configuration`. Raising it triggers plugin auto-install and `plugins.ver` reprocessing. The long comment block above it is the history of config versions. |
| In-memory model | Global `CConfiguration Configuration` (`src/cfgdlg.h:175`, defined `src/dialogs.cpp:18`) for most settings, plus separate objects: `MainWindow->HotPaths`, `ViewTemplates`, `UserMenuItems`, `ViewerMasks`, `AltViewerMasks`, `EditorMasks`, `HighlightMasks`, `PackerFormatConfig`, `ArchiverConfig`, `PackerConfig`, `UnpackerConfig`, `Plugins`, `SystemPolicies`, colours (`UserColors/CurrentColors`). |
| Save | `CMainWindow::SaveConfig()` (`src/mainwnd2.cpp:1374-2380`, ~1000 lines of `CreateKey/SetValue`). Writes a `Save In Progress` marker first so an interrupted save is detected on next load; plugin settings go through `Plugins.Save` (`plugins2.cpp:1597`) -> `CPluginData::Save` (`plugins1.cpp:2857`) -> the plugin's `SaveConfiguration`. Called on exit (`Configuration.AutoSave`), on `CM_SAVECONFIG` / `CM_EXPORTCONFIG` (`mainwnd3.cpp:~2771`), in the `WM_ENDSESSION` path, and once at start-up after a migration (`salamdr1.cpp:4292`). I did not find a call from the configuration dialog itself. |
| Load | `CMainWindow::LoadConfig()` (`src/mainwnd2.cpp:2519-4046`), per-panel `LoadPanelConfig/SavePanelConfig`. Every key name is a `const char*` constant at the top of `mainwnd2.cpp` (`SALAMANDER_WINDOW_REG = "Window"`, `"Left Panel"`, `"Right Panel"`, `"Configuration"`, `"Hot Paths"`, `"View Templates"`, `"User Menu"`, `"Viewers"`, `"Editors"`, `"Colors"`, `"Plugins"` ...). |
| Registry wrapper | `OpenKey/GetValue/SetValue/...` (`src/salamdr2.cpp:~2100`) forward to the global `RegistryWorkerThread` (`src/regwork.h/.cpp`), which executes the call on a helper thread when started and inline otherwise. `*Aux` variants avoid the "error loading configuration" message boxes. |
| Locking | `LoadSaveToRegistryMutex` (`cfgdlg.h:475`) serializes load/save across **processes** (two instances saving at once corrupted the config). |
| Import/export | `ExportConfiguration` / `ImportConfiguration` (`src/salamdr2.cpp:2663/2702`) read and write `.reg`-style files through `src/reglib` (`REG_SysRegistryFactory`, `REG_MemRegistryFactory`, parser in `regparse.cpp`). `config.reg` next to the exe (or in `%APPDATA%`) is imported at start; the `-c` switch names another file. |
| Policies | `SystemPolicies.LoadFromRegistry()` (`src/salamdr5.cpp`) reads Group Policy restrictions (e.g. `GetNoRun`). |
| UI | The configuration dialog is `CConfigurationDlg` (`cfgdlg.h:1159`) with pages in `dialogs4/5/6.cpp`, `dialogse.cpp`, `dialogsp.cpp` (`CCfgPage*`). |

## 7. Subsystems

### 7.1 Archives and packers

Two mechanisms coexist:

- **Plugin archivers** (ZIP, TAR, RAR, 7z... are plugins) via `CPluginInterfaceForArchiverEncapsulation` (`src/plugins.h:24`). `PackerFormatConfig` (`src/pack.h:631`, `pack3.cpp`) maps file extensions to a viewer/unpacker/packer; `PackIsArchive(name)` decides whether Enter on a file opens it as an archive.
- **External command-line packers** (JAR, RAR, ARJ, LHA, UC2, ACE, ZIP, 16- and 32-bit): `ArchiverConfig` (`pack.h:494`, the table of known archivers and their parse rules), `PackerConfig` / `UnpackerConfig` (`src/zip.h:377/524`, implemented in `src/packers.cpp`; user-defined custom packers).
  - listing: `PackList()` (`src/pack1.cpp:579`) runs the archiver, parses its text output with `PackScanLine` into a `CSalamanderDirectory`;
  - extract: `PackUncompress`, `PackUnpackOneFile` (`pack1.cpp`); pack: `PackCompress`, `PackDelFromArc` (`pack2.cpp`);
  - process launch: `PackExecute` (`pack3.cpp:1706`), 16-bit via `salspawn.exe`;
  - auto-detection of installed packers: `CPackACDialog` (`src/packac.cpp`, thread "AutoConfig").

`CFilesWindow::ChangePathToArchive` (`fileswn2.cpp:1995`) is where an archive is opened (calls `PackList`); `CFilesWindow::Pack/Unpack/UnpackZIPArchive` are in `fileswn7.cpp`. Names are misleading: `src/zip.cpp` (6500 lines) is **not** a ZIP implementation; it holds `CZIPUnpackProgress`, `CSalamanderDirectory`, `CSalamanderForOperations` and the bulk of `CSalamanderGeneral` (the plugin-facing API, 221 methods). Compression helpers exposed to plugins: `salzlib.cpp`, `salbzip2.cpp`, `salinflt.cpp` (own inflate), `md5.cpp`, `src/common/dep/zlib`.

### 7.2 Viewers

- Internal viewer = text/hex only (`enum CViewType { vtText, vtHex }`, `src/viewer.h:110`). `CViewerWindow` is split over `viewer.cpp` (dialogs, init), `viewer2.cpp` (thread, open, regexp messages), `viewer3.cpp` (window proc, painting). Code pages come from `CCodeTables` (`src/codetbl.cpp`, tables in `convert\`). Each viewer = own thread (section 4); "next/prev file" navigation is served through `InitFileNamesEnumForViewers` (the `enumFileNamesSourceUID` / `enumFileNamesLastFileIndex` parameters of `OpenViewer`).
- Dispatch: `CFilesWindow::ViewFile` (`fileswn5.cpp:701`) chooses by masks in `MainWindow->ViewerMasks` / `AltViewerMasks` (configured in `CCfgPageViewers`): a **viewer plugin** (`ViewFileInPluginViewer`, `src/zip.cpp:2429`), the internal viewer (`OpenViewer`), or an external program. Files inside archives/FS are first unpacked/downloaded to the disk cache (`DiskCache`, `src/cache.cpp`) and the viewer holds a lock handle on the temp file.

### 7.3 Find Files

`src/find.cpp` (history, options `CFindOptions`, ignore list, duplicate finder helpers, grep thread), `src/finddlg1.cpp` (`CFindDialog`, `CFoundFilesListView`), `src/finddlg2.cpp` (find log, manage-options dialogs, toolbar header). Filtering uses `CFilterCriteria` (`src/filter.cpp`) and masks `CMaskGroup` (`src/masks.cpp`, `masks.h`). Registry names for the saved options are at the top of `find.cpp`. Search runs in its own thread and can search archives/FS through plugins.

### 7.4 Menus, toolbars, user menu, hot paths, drives

| Area | Files / classes |
|---|---|
| Menus | Owner-drawn: `CMenuPopup` (`menu2.cpp`, `menu.h`), `CMenuBar` (`menubar.cpp`), shared resources (`menu3.cpp`), `CMenuWindowQueue`. **Menus are built from code templates** (`MENU_TEMPLATE_ITEM` arrays such as `MainMenuTemplate` in `src/menu4.cpp`, loaded by `BuildSalamanderMenus()`), with enabling logic in "enabler" functions; strings come from the `.slg`. |
| Toolbars | `CToolBar` base (`toolbar1/2.cpp`, `toolbar.h`), customize dialog `CTBCustomizeDialog` (`toolbar3.cpp`), `CMainToolBar` + `CBottomToolBar` (`toolbar4.cpp`), `CUserMenuBar` (`toolbar5.cpp`), `CDriveBar` (`toolbar6.cpp`), `CHotPathsBar` (`toolbar7.cpp`), `CPluginsBar` (`toolbar8.cpp`). Hosted in a rebar (`HTopRebar`). Icons: `iconlist.cpp`, `svg.cpp`, `bitmap.cpp`. |
| User Menu | `CUserMenuItem(s)` (`salamdr3.cpp:~2497`), `CMainWindow::UserMenu/FillUserMenu` (`mainwnd*.cpp`), argument/variable expansion `$(FullName)` etc. in `src/execute.cpp` (`ExpandUserMenuArguments`, `CExecuteItem` tables), background icon loading `CUserMenuIconBkgndReader`. |
| Hot paths | `CHotPathItems` in `mainwnd.h`, `GotoHotPath` (`fileswn1.cpp`). |
| Drives | `CDrivesList` (`src/drivelst.cpp`, `drivelst.h`) builds the Alt+F1/F2 list and the drive bar contents: fixed/removable/network/CD, cloud storages (Dropbox, Google Drive, OneDrive personal/business), hot paths, plugin FS and FS commands. Changes in drives arrive via `WM_DEVICECHANGE` and `SHChangeNotifyRegister`. |
| Tabs | **Not implemented.** `src/tabwnd.cpp/.h` (`CTabWindow`) is a ~70-line stub with commented-out code and no users. There are exactly two panels. |
| History | `CPathHistory` (`salamdr3.cpp`), `CFileHistory` (viewed/edited files), `DirHistory`. |
| Colours / DPI | `color.cpp`, `CurrentColors`; `GetSystemDPI`; SVG icons with `CSVGSprite` (`svg.cpp`). |

### 7.5 Shell integration

- `src/shellib.cpp/.h`: wrappers over `IShellFolder`/`IContextMenu` for the context menu, drag source/target (`CImpIDropSource`, `CImpDropTarget`), the "New" menu (`CMenuNew`), `OpenSpecFolder`, `GetTargetDirectory`.
- `src/shellsup.cpp`: callbacks used by the drop target/clipboard glue (`DoCopyMove`, `DoDragDropOper`, `GetCurrentDir...`, `DropEnd`, `SetClipCutCopyInfo`) and safe wrappers around `IContextMenu` calls.
- `src/salshlib.cpp/.h` + `src/shexreg.c/.h` + `src/shellext/`: communication with the shell-extension DLL. Because copy/paste or drag from an archive/FS to Explorer needs real files, Salamander puts a **"fake" directory** data object on the clipboard / drag (`CFakeDragDropDataObject`, `CFakeCopyPasteDataObject`); when Explorer pastes into a real folder, the DLL (copy hook) writes target path and operation into the shared memory `CSalShExtSharedMem` and Salamander (`WM_USER_SALSHEXT_PASTE`) performs the unpack/copy itself.
- `src/shiconov.cpp`: shell icon overlay handlers (TortoiseSVN/CVS and similar), optionally via SQLite (`CSQLite3DynLoad`).
- Others: `shares.cpp` (LanMan shares, `CShares`), `pwdmngr.cpp` (password manager with master password, used by FTP/WinSCP plugins), `jumplist.cpp` (taskbar jump list), `mapi.cpp` (e-mail), `geticon.cpp` (own `ExtractIcons`).

### 7.6 Crash handling and tracing

**Crash handling**

- `src/salmoncl.cpp/.h` is Salamander's side of the pact with `salmon.exe` (project `src/salmon`). At `MyEntryPoint` it creates a shared-memory block `CSalmonSharedMem` plus events (`Fire`, `Done`, `SetSLG`, `CheckBugs`) and starts `utils\salmon.exe`. On a crash `SalmonFireAndWait()` copies `EXCEPTION_POINTERS` into the block and Salmon writes the **minidump out-of-process**. On the next start `SalmonCheckBugs()` lets Salmon offer to upload leftover reports.
- `src/callstk.cpp/.h`: `CCallStack` keeps a **text call stack per thread** (5000 bytes, `STACK_CALLS_BUF_SIZE`) filled by the macros `CALL_STACK_MESSAGE1..19(fmt, ...)` placed at the start of nearly every function (`SLOW_CALL_STACK_MESSAGE*`, `CALL_STACK_MESSAGE_NONE` variants exist). They are active in Release too (only `CALLSTK_DISABLE` removes them; nothing defines it). The constructor installs `SetUnhandledExceptionFilter(TopLevelExceptionFilter)` and blocks other code from replacing it.
- `CCallStack::HandleException()` (`callstk.cpp:784`): ask Salmon for a minidump, serialize concurrent exceptions, generate the `.BUG` text file in a helper thread (6 s timeout, then retry on the crashing thread), `TerminateProcess(1)`. The report text (`PrintBugReport`, system info, module list, plugin that was running, thread stacks) is built in `src/bugreprt.cpp`. Plugins use the same machinery (the call stack records the plugin DLL name via `PushPluginDLLName`).
- Every thread entry and every plugin call is wrapped in `__try/__except` that funnels into `HandleException`.

**Tracing** (`src/common/trace.h`, covered in 06-common-libraries.md)

- Macros: `TRACE_I(x)` info, `TRACE_E(x)` error, `TRACE_C(x)` **fatal: sends the message and then deliberately crashes** by writing to NULL so a bug report is generated; `TRACE_W` is an alias of `TRACE_I`; `TRACE_IT/ET/CT` are the TCHAR variants. Usage is stream style: `TRACE_E("failed: " << GetErrorText(err))`.
- They are **compiled in only when `TRACE_ENABLE` is defined, which is only in `sal_debug.props`** (together with `HANDLES_ENABLE`, `MESSAGES_DEBUG`, `MULTITHREADED_*`). In Release builds `TRACE_I/E` compile to nothing, and `TRACE_C` still crashes.
- Transport: shared memory + named events (`TraceServerMappingName`, ...) to the separate **Trace Server** viewer (`src/tserver`); `SetTraceProcessName`, `SetThreadNameInVCAndTrace` label sources.
- Related instrumentation: `HANDLES(CreateFile(...))` / `HANDLES_Q` / `NOHANDLES` wrappers (`src/common/handles.h`) track leaked Win32 handles in debug builds; `src/olespy.cpp` tracks COM/OLE allocation leaks; `_CrtCheckMemory` runs every 3 s in idle in debug builds.

## 8. Plugin hosting (short)

The core is the **host** for plugins (`.spl` DLLs). Details belong in [03-plugin-system.md](03-plugin-system.md); the core side is:

- `CPlugins Plugins` (`src/plugins.h:2783`, `plugins1..4.cpp`) owns an array of `CPluginData` (one per installed plugin: DLL name, version, supported functions, menu items, FS names, thumbnail masks, load state). The list is persisted under the registry key `Plugins`, and `plugins.ver` files (next to `plugins\`) drive install/upgrade (`ReadPluginsVer`, `AutoInstallStdPluginsDir`).
- Plugins are **loaded lazily** (`LoadLibrary` + `SalamanderPluginEntry` handshake via `CSalamanderPluginEntry`, `plugins1.cpp:~1533`) unless flagged load-on-start; they are unloaded when not needed (`UnloadAll`, idle unload through `ExecCmdsOrUnloadMarkedPlugins`).
- Encapsulation classes (`plugins.h`) wrap each plugin interface with exception guards and call-stack bookkeeping: `CPluginInterfaceForArchiverEncapsulation`, `...ForViewer...`, `...ForMenuExt...`, `...ForFS...`, `...ForThumbLoader...`, plus `CPluginFSInterfaceEncapsulation` (an open FS in a panel) and `CPluginDataInterfaceEncapsulation` (extra columns).
- The API handed **to** plugins is implemented in the core: `CSalamanderGeneral` (`plugins.h:1852`, implemented mostly in `zip.cpp`), `CSalamanderGUI` (`plugins3.cpp`), `CSalamanderConnect`, `CSalamanderBuildMenu`, `CSalamanderRegistry` (`plugins1.cpp`), `CSalamanderView`, `CSalamanderPasswordManager`, `CSalamanderSafeFile` (`safefile.cpp`), `CSalamanderBZIP2/ZLIB`.

## 9. Where to look for X

| Feature / question | Start here |
|---|---|
| `WinMain`, init order, message loop | `src/salamdr1.cpp` (`MyEntryPoint`, `WinMainBody`) |
| Main window creation, layout, commands (`WM_COMMAND`) | `src/mainwnd3.cpp` (`WindowProc`), `src/mainwnd1.cpp` (`LayoutWindows`, idle), `src/resource.rh2` (`CM_*`) |
| Close/shutdown/logoff | `src/mainwnd3.cpp:6130` (`WM_USER_CLOSE_MAINWND`) |
| Panel state and class definition | `src/fileswnd.h`, `src/fileswn*.cpp` |
| Read directory, sort, refresh | `fileswn3.cpp` (`ReadDirectory`), `fileswn0.cpp` (`RefreshDirectory`), `sort.cpp` |
| Item painting, view modes, scrolling | `fileswn4.cpp`, `filesbox.h`, `filesbx1.cpp` |
| Change drive / path / archive / FS | `fileswn2.cpp` (`ChangePathTo*`) |
| File-list record (`CFileData`) | `src/plugins/shared/spl_com.h` |
| Copy/move/delete engine | `worker.cpp/.h`, script builders in `fileswn6.cpp`, progress UI in `dialogs.cpp` (`CProgressDialog`) |
| Auto refresh / directory watching | `snooper.cpp/.h` |
| Icons and thumbnails | `fileswn1.cpp` (reader thread), `icncache.cpp`, `thumbnl.cpp`, `geticon.cpp`, `iconlist.cpp` |
| Registry config load/save/migrate | `mainwnd2.cpp`, `regwork.cpp`, `salamdr2.cpp`, `src/reglib` |
| Config struct and dialogs | `cfgdlg.h`, `dialogs4/5/6.cpp` |
| Languages (`.slg`), strings | `src/lang`, `texts.rh2`, `LoadStr`; language choice in `salamdr1.cpp`, `dialogs2.cpp` |
| External archivers | `pack.h`, `pack1/2/3.cpp`, `packers.cpp`, `packac.cpp` |
| Archive panel behavior | `fileswn2.cpp` (`ChangePathToArchive`), `fileswn7.cpp`, `zip.cpp` (`CSalamanderDirectory`) |
| Temp-file cache for viewing | `cache.cpp/.h` (`DiskCache`) |
| Internal viewer | `viewer.cpp`, `viewer2.cpp`, `viewer3.cpp`, `codetbl.cpp` |
| Find Files | `find.cpp`, `finddlg1.cpp`, `finddlg2.cpp`, `filter.cpp`, `masks.cpp` |
| Menus | `menu*.cpp`, `menubar.cpp`, templates in `menu4.cpp` |
| Toolbars, drive bar | `toolbar*.cpp`, `drivelst.cpp` |
| User Menu, command-line variable expansion | `salamdr3.cpp`, `execute.cpp`, `usermenu.h` |
| Explorer context menu, drag-drop, clipboard | `shellib.cpp`, `shellsup.cpp`, `salshlib.cpp`, `src/shellext`, `fileswn9.cpp` |
| Shell icon overlays | `shiconov.cpp` |
| Crash reporter / bug report | `salmoncl.cpp`, `callstk.cpp`, `bugreprt.cpp`, `src/salmon` |
| Tracing | `src/common/trace.h`, `src/tserver` |
| Single instance, process list | `tasklist.cpp/.h`, `CheckOnlyOneInstance` (`salamdr2.cpp:1907`) |
| Plugin hosting | `plugins.h`, `plugins1..4.cpp`, `src/plugins/shared/spl_*.h` |
| Password manager | `pwdmngr.cpp/.h` |
| Window classes, dialogs base classes | `src/common/winlib.h` (`CWindow`, `CDialog`), `dialogs.h` (`CCommonDialog`) |
| Hotkey conflicts | `keyboard.cpp` (`IsSalHotKey`) |

## 10. Things that may surprise you

1. **`CTabWindow` is a stub**: there are no panel tabs in this code base.
2. `src/inflate.cpp/.h` is an unused near-duplicate of `src/salinflt.cpp/.h` (162-line diff, not in `salamand.vcxproj`; only `salinflt.*` is built and included).
3. `src/zip.cpp` is mostly the plugin API implementation, not ZIP code. ZIP packing/unpacking is a plugin (`src/plugins/zip`).
4. `MyEntryPoint` replaces the CRT entry so the crash reporter starts **before** the CRT; a failed Salmon start aborts the app.
5. `TRACE_C` always crashes the process on purpose, even in Release; `TRACE_I/E` exist only in Debug builds.
6. `CALL_STACK_MESSAGE*` is in nearly every function and is compiled into Release builds; it is what makes bug reports useful. Add it to new functions.
7. Each file operation gets **two** threads (progress dialog + worker); the main thread only builds the script. Ask-user dialogs during an operation come from those threads, not from the main thread.
8. Every panel owns a permanent **icon reader thread**; any code that touches `Files/Dirs/IconCache/PluginData` while the panel is loaded must bracket the change with `SleepIconCacheThread()` / `WakeupIconCacheThread()`.
9. `WinMainBody()` is one ~1200-line function with `goto`-based cleanup; read init and shutdown order from it rather than from comments elsewhere.
10. Registry access is routed through a worker thread object even in the common case; shutdown/logoff saving depends on it to keep pumping messages.
11. Configuration root is `Software\Open Salamander\5.0` but the migration chain still reads `Software\Altap\Altap Salamander ...` keys; `THIS_CONFIG_VERSION` is 104.
12. The ANSI/`/J` (`char` is unsigned) requirement is real: code indexes 256-entry tables with `char`, and `WinMainBody` shows an error box if the compiler flag is wrong.
