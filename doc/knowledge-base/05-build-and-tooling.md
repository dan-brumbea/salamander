# 05 - Build System, Tooling and Repo Conventions

Scope: how Open Salamander is built (MSBuild / VS2022), where outputs go, how plugin projects are
structured, and the repo-level conventions and helper tools. All paths are relative to the repo root.
Statements marked "(verified)" were confirmed by actually running MSBuild against this tree.

## 1. Toolchain and prerequisites

- Visual Studio 2022 (toolset `v143`), "Desktop development with C++" workload, Windows 11 SDK
  10.0.26100.x (README.md). Every `.vcxproj` sets `PlatformToolset=v143`, `WindowsTargetPlatformVersion=10.0`.
- C++ standard: `stdcpplatest` for the core and plugins (set per-config in each vcxproj);
  `setup`/`remove` use `stdcpp17` (`src/vcxproj/setup/setup_base.props`).
- Target OS floor is Windows 7: `WINVER=0x0601;_WIN32_WINNT=0x0601;_WIN32_IE=0x0800` everywhere.
- Compiler flags common to core and plugins: `/MP /J` (note `/J` = `char` is unsigned by default),
  warning level 3. x86 additionally uses `/arch:SSE2` (`src/plugins/shared/vcxproj/x86.props`).
- CRT: dynamic (`/MD` Release, `/MDd` Debug) for core, plugins, salmon, sqlite. Small utilities
  (salopen, salspawn, shellext, tserver, translator, sfx7zip) use the static CRT (`/MT`; tserver, translator and
  sfx7zip use `/MTd` in Debug). salopen/salspawn/shellext also link with `IgnoreAllDefaultLibraries` and
  provide their own entry points (`WinMainCRTStartup` in `src/salopen/salopen.cpp`, `mainCRTStartup` in
  `src/salspawn/salspawn.cpp`, `_DllMainCRTStartup` in `src/shellext/shellext.c`).
- Optional: PowerShell 7.4+ (for `normalize.ps1`), HTML Help Workshop 1.3 (for `.chm`), `uv` (tools/ Python).
- No NuGet / vcpkg / CMake. Third-party code is vendored (`src/common/dep`, per-plugin subfolders).
  Some vendored binaries are absent (unrar.dll, OpenSSL for FTP, `src/plugins/shared/libs/<plat>` is
  referenced in props but does not exist in the repo); `winscp` needs Embarcadero C++ Builder and is not in the solution.

## 2. The one environment variable: OPENSAL_BUILD_DIR

- Every output/intermediate path is rooted at `$(OPENSAL_BUILD_DIR)` (e.g. `src/vcxproj/sal_base.props`).
  **It must end with a backslash** (props concatenate `$(OPENSAL_BUILD_DIR)salamander\...`), e.g. `D:\Build\OpenSal\`.
- `build.cmd`, `rebuild.cmd`, `!populate_build_dir.cmd`, `!clean_all_interm.cmd`, `signslgs.cmd`,
  `help/src/compileall.bat`, `src/plugins/zip/vcxproj/selfextr/makeall.bat` all refuse to run without it.
- The CI workflow (`.github/workflows/pr-msbuild.yml`) does not set it; outputs then resolve relative to each
  project directory (inference from the props; not verified in CI).

## 3. Solution layout

`src/vcxproj/salamand.sln` - 90 projects (+ a "Solution Items" folder holding only `.editorconfig`).
No solution folders and no explicit solution-level dependencies: ordering comes from `<ProjectReference>`s.

| Group | Projects |
|---|---|
| Core | `salamand` (`src/vcxproj/salamand.vcxproj`, exe), `lang` (`src/vcxproj/lang.vcxproj`, English resources DLL) |
| Plugins (35) | `7zip automation checksum checkver dbviewer demomenu demoplug demoview diskmap filecomp folders ftp ieviewer mmviewer nethood pak peviewer pictview portables regedt renamer splitcbn tar unarj uncab unchm undelete unfat uniso unlha unmime unole unrar wmobile zip`, each in `src/plugins/<name>/vcxproj/<name>.vcxproj` |
| Plugin language DLLs | `lang_<plugin>` for each plugin (`src/plugins/<name>/vcxproj/lang_<name>.vcxproj`) |
| Plugin helper projects | `7za`, `7zwrapper` (7zip), `fcremote` (filecomp), `exif`, `salpvenv` (pictview), `chmlib` (unchm), `zip2sfx` (zip) |
| Auxiliary tools | `salmon`, `salopen`, `salspawn`, `salextx86`, `salextx64`, `sqlite`, `tserver`, `translator`, `setup`, `remove`, `sfx7zip` (see section 13) |

Project-to-project references that exist: `salamand -> lang`; every plugin `-> lang_<plugin>`;
`7zip -> 7za.dll, 7zwrapper`; `filecomp -> fcremote`; `pictview -> exif, salpvenv`; `unchm -> chmlib`.
All reference props: `ReferenceOutputAssembly=false`, `LinkLibraryDependencies=false` (build-order only).

### Solution configurations (verified from the .sln)

Configurations: `Debug`, `Release`, `Utils (Release)`, each with platform `Win32` or `x64`.
**MSBuild platform name is `Win32`, not `x86`**; the output folder uses the short name `x86`.

- `Debug|*` and `Release|*` build 79 projects (everything except the 10 "utils" projects and `salpvenv`,
  which is never built from the solution). This includes `salmon` and `sqlite`.
- `Utils (Release)|*` builds only: `remove salextx64 salextx86 salopen salspawn setup sfx7zip translator tserver zip2sfx`.
- Several projects are Win32-only and map x64 solution platforms onto their `Win32` config
  (`tserver`, `translator`, `sfx7zip`, `zip2sfx`, `salextx86`, `salpvenv`). `salextx64` is the reverse (x64 only).
- Practical consequence: `build.cmd` (default Debug/x64) does NOT build salopen/salspawn/shellext/setup/etc.
  `rebuild.cmd` options 5/6/8/9 include the `Utils (Release)` pass; the release-built utilities then copy
  themselves into every `utils` folder (section 5).

## 4. Property sheets (the build "framework")

Core (`src/vcxproj/`): each core project imports, in order,
`..\plugins\shared\vcxproj\x86.props|x64.props` -> `sal_base.props` -> `sal_debug.props|sal_release.props`.

| File | Contents |
|---|---|
| `src/plugins/shared/vcxproj/root.props` | `ShortVSVer=vc2022` |
| `.../x86.props`, `.../x64.props` | `ShortPlatform` = `x86`/`x64`; `SalPath` (path to `salamand.exe` of that config); `TargetMachine`; x64 adds `_WIN64`; x86 adds SSE2 |
| `src/vcxproj/sal_base.props` | `OutDir=$(OPENSAL_BUILD_DIR)salamander\$(Configuration)_$(ShortPlatform)\`, `IntDir=$(OutDir)Intermediate\`, include dirs `..\common;..\common\dep;..\plugins\shared`, defines `SAFE_ALLOC;_MT;WIN32;_WINDOWS;INSIDE_SALAMANDER;...`, PCH `Use precomp.h`, link libs `htmlhelp comctl32 mpr wsock32 netapi32 msimg32 shlwapi`, 3 MB stack reserve, no embedded manifest |
| `src/vcxproj/sal_debug.props` | `_DEBUG;__DEBUG_WINLIB;TRACE_ENABLE;HANDLES_ENABLE;MESSAGES_DEBUG;MULTITHREADED_TRACE_ENABLE;MULTITHREADED_MESSAGES_ENABLE;MULTITHREADED_HANDLES_ENABLE;_CRTDBG_MAP_ALLOC;_ALLOW_RTCc_IN_STL`, `/Od`, `/MDd`, incremental link, fixed base address (see 7) |
| `src/vcxproj/sal_release.props` | `NDEBUG;MESSAGES_DISABLE`, `/O2`-class (`MaxSpeed`), WPO + LTCG, COMDAT folding, ASLR on, **post-build `tools\codesign\sign_with_retry.cmd`** |
| `src/vcxproj/lang_base.props`, `lang_debug.props`, `lang_release.props` | resource-only DLL for the core: `OutDir=...\<cfg>_<plat>\lang\`, `TargetName=english`, `TargetExt=.slg`, `NoEntryPoint`, rc defines `_LANG;_LANG_SALAMANDER`, culture 0x0409 |

Plugins (`src/plugins/shared/vcxproj/`): imports, in order,
`x86.props|x64.props` -> `plugin_base.props` -> `plugin_debug.props|plugin_release.props` -> `<plugin>.props`.

| File | Contents |
|---|---|
| `plugin_base.props` | `OutDir=...\<cfg>_<plat>\plugins\$(ProjectName)\`, `TargetExt=.spl`, `ModuleDefinitionFile=..\$(ProjectName).def`, include `..\..\shared`, defines `_MT;WIN32;_WINDOWS;_USRDLL`, PCH `Use precomp.h`, links `comctl32.lib` |
| `plugin_debug.props` | `_DEBUG;TRACE_ENABLE;MHANDLES_ENABLE;_CRTDBG_MAP_ALLOC;_ALLOW_RTCc_IN_STL`, `/Od`, `/MDd`, fixed base address via `baseaddr_*.txt` |
| `plugin_release.props` | `NDEBUG`, `MaxSpeed`, WPO/LTCG, ASLR, post-build `..\..\..\..\tools\codesign\sign_with_retry.cmd` |
| `<plugin>.props` (e.g. `src/plugins/dbviewer/vcxproj/dbviewer.props`) | plugin-specific: `WINVER/_WIN32_WINNT/_WIN32_IE/_CRT_SECURE_*` defines, feature macros (e.g. `ENABLE_PROPERTYDIALOG` for winliblt), extra libs |
| `lang_base.props`, `lang_debug.props`, `lang_release.props` | plugin language DLL: `OutDir=...\plugins\$(ShortProjectName)\lang\`, `english.slg`, rc define `_LANG` |
| `lang_<plugin>.props` | only defines `ShortProjectName` (imported FIRST in `lang_<plugin>.vcxproj`, before x86/x64 props) |

Differences worth knowing: the core defines `SAFE_ALLOC` (skips NULL checks because `common/allochan` guarantees
non-NULL), `INSIDE_SALAMANDER`, and the full-featured debug macros; plugins define only `TRACE_ENABLE` and
`MHANDLES_ENABLE` in Debug and get everything else through `src/plugins/shared/*` (see doc 06).
Release core defines `MESSAGES_DISABLE`; plugin release has no extra feature macros.

## 5. Output layout (verified by building `dbviewer` into a scratch dir)

```
%OPENSAL_BUILD_DIR%
  salamander\
    Debug_x86\  Debug_x64\  Release_x86\  Release_x64\     <- one tree per config+platform
      salamand.exe (+ .pdb)                                 <- core
      Intermediate\                                         <- core obj/pch
      lang\english.slg                                      <- core language resources
      plugins\<name>\<name>.spl                             <- plugin DLL (ProjectName == dir name)
      plugins\<name>\lang\english.slg                       <- plugin English resources
      plugins\<name>\Intermediate\                          <- plugin obj/pch
      plugins\Intermediate\<util>\                          <- scratch dirs for salopen/salspawn/shellext/salmon/sqlite
      utils\salmon.exe  sqlite.dll  salopen.exe  salspawn.exe  salextx86.dll  salextx64.dll
      toolbars\  convert\  help\english\salamand.chm        <- populated by scripts, not by the build
  setup\<cfg>_<plat>\setup.exe     remove\<cfg>_<plat>\remove.exe
  tserver\{Debug|Release}\tserver.exe   translator\{Debug|Release}\translator.exe   sfx7zip\{Debug|Release}\sfx7zip.exe
```

- Runtime lookups in the core confirm the layout: `utils\salmon.exe` (`src/salmoncl.cpp`), `utils\salspawn.exe`
  (`src/pack3.cpp`), `utils\salopen.exe` (`src/salamdr4.cpp`), `utils\salextx86.dll|salextx64.dll`
  (`src/salamdr1.cpp`), `utils\sqlite.dll` (`src/shiconov.cpp`), `lang\<SLGName>` (`src/salamdr1.cpp`).
- Release-built salopen/salspawn/shellext write to `plugins\Intermediate\<name>\` and a post-build step runs
  `tools/copytopluginsdir.cmd` (misleading name: it copies the binary + .pdb into the `utils` folders of both
  Debug and Release of that platform; shellext uses `all` = all four trees). Their Debug props write straight to `utils`.
- Other languages' `.slg` files are not produced by this solution; they come from the Translator tool (section 11).

## 6. Precompiled headers

- Convention: every C++ project has `precomp.h` + `precomp.cpp`. Props set `PrecompiledHeader=Use`,
  `PrecompiledHeaderFile=precomp.h`; `precomp.cpp` has `Create` on all four configs
  (e.g. `src/precomp.cpp`, `src/plugins/dbviewer/precomp.cpp`).
- Third-party `.c` files and a few foreign sources override `PrecompiledHeader` to empty (not using PCH) - this is
  why the vcxprojs contain long per-config blocks.
- Core `precomp.h` (`src/precomp.h`) pulls in `trace.h messages.h handles.h heap.h array.h winlib.h multimon.h
  sheets.h strutils.h` and the `spl_*.h` plugin SDK headers; in `_DEBUG` it redefines `new` to
  `new(_NORMAL_BLOCK, __FILE__, __LINE__)` for leak reports.
- Plugin `precomp.h` (e.g. `src/plugins/dbviewer/precomp.h`) includes `versinfo.rh2`, the needed `spl_*.h`, `dbg.h`,
  `arraylt.h`, `winliblt.h` (+ `mhandles.h`, `auxtools.h` where used), then the plugin's own headers. Layouts vary: `diskmap` keeps its sources
  in `DiskMapPlugin/` and `automation` pulls `dbg.h` in indirectly via its own `salamander.h`.
- The core's `common/*.cpp` are compiled with the core PCH (they `#include "precomp.h"`), so the core's
  `precomp.h` must resolve for them; other projects supply their own `precomp.h` for the same files.

## 7. Debug base addresses

- `src/plugins/shared/baseaddr_x86.txt` and `baseaddr_x64.txt` (105 lines each): `<module>  <hex base>` pairs.
  Debug props disable ASLR and link with `/BASE:@..\..\shared\baseaddr_$(ShortPlatform).txt,$(ProjectName)`
  (`BaseAddress` property), so the key is the **vcxproj ProjectName**.
- Reason (file header): leak reports after unload map to the right `.cpp` names because modules reload at the same
  address (see `common/heap.cpp`). Release builds use ASLR and ignore this file.
- Pattern in the file: `salamand 0x04000000`, `lang 0x30000000`, plugin `X` at `0x20N00000`, `lang_X` at `0x30N00000`
  (x64 equivalents are `0x0000010020N00000` etc.). A new plugin needs lines for `<name>` and `lang_<name>` in BOTH files.
- Helper/utility modules (`salmon`, `salopen`, `salspawn`, `sqlite`, `zip2sfx`, `fcremote`, `salextx64`...) also have entries.

## 8. Code signing

- Release post-build steps call `tools/codesign/sign_with_retry.cmd`. In this repo it is a 16-byte stub
  (`@rem placeholder`), so signing is a no-op unless you supply your own script there.
- `src/vcxproj/signslgs.cmd <config_dir>` signs every `.slg` below `%OPENSAL_BUILD_DIR%salamander\<config_dir>`
  (calls `sign_with_retry.cmd`); `signslgs_release_x86.cmd` / `signslgs_release_x64.cmd` are one-line wrappers.

## 9. Build scripts

| Script | Purpose |
|---|---|
| `src/vcxproj/build.cmd [config] [arch]` | single MSBuild `/t:build` of `salamand.sln`; defaults `Debug` `x64`; passes arch straight to `/p:Platform`, so use `Win32` for 32-bit; looks for VS2022 Community MSBuild, else `msbuild` on PATH; `/m:%NUMBER_OF_PROCESSORS%` |
| `src/vcxproj/rebuild.cmd` | interactive menu, `/t:rebuild`: 3=all, 5=Utils+Debug x86/x64 (default), 6=Utils+Debug+Release, 8=Utils+Release, 9=Utils only; writes `rebuild_<cfg>_<plat>.log` plus `.log.err`/`.log.wrn`, `rebuild_times.log` (uses `tools/duration.cmd`) |
| `src/vcxproj/!populate_build_dir.cmd` | one-time set-up of `%OPENSAL_BUILD_DIR%salamander\<cfg>_<plat>\`: copies CRT redistributables (MSVC 14.38.33130 and UCRT 10.0.22621.0 paths are **hard-coded - edit them**), `res\toolbars`, `convert\*` tables, automation sample scripts, ieviewer css, zip2sfx files; creates `salamander.lnk` pointing to the sln; optionally builds SFX packages and compiles all help |
| `!clean_all_interm.cmd`, `!clean_src_interm.cmd` (repo root) | delete VS/intermediate junk (`*.ncb *.aps *.sdf .vs\...`, `Intermediate`/`Debug`/`Release` subdirs, `*.lib *.ilk *.exp` under the build dir). `_src_` cleans only the source tree. Close VS first |
| `src/vcxproj/signslgs*.cmd` | see 8 |
| `tools/copytopluginsdir.cmd`, `tools/duration.cmd` | internal helpers (post-build copy; elapsed time) |
| `help/src/compileall.bat`, `help/src/copy_to_salbin.bat` | compile all `.hhp` help projects, copy `.chm` into every config's `help\english` |
| `src/plugins/zip/vcxproj/selfextr/makeall.bat` | builds all-language SFX packages for the ZIP plugin |
| `translations/!update_langs_from_translator.bat` | outdated (prints a warning and exits; still Mercurial-era) |
| `tools/salbreak/!clear.bat`, `src/reglib/!clear.bat`, `src/plugins/winscp/clear.bat` | per-folder cleanup |

CI: `.github/workflows/pr-msbuild.yml` runs on pull requests, `windows-2022`, matrix `Win32` and `x64`,
`Debug`, `msbuild salamand.sln /t:Rebuild /warnaserror /p:PreferredToolArchitecture=x64`. **Debug builds must be
warning-free** (the `Utils (Release)` and Release configs are not exercised by CI).

## 10. Repo conventions

- **Encoding / EOL**: all source is UTF-8 **with BOM**; `.editorconfig` sets CRLF, 4-space indent, ruler at 110,
  final newline for `.cpp/.c/.h`; `.sh`/`.po`/`.svg` are LF (`.gitattributes`: `* text=auto`, plus a list of binary types).
  Resource files use `#pragma code_page(65001)`.
- **Formatting**: `.clang-format` (LLVM base, Allman braces, 4 spaces, `ColumnLimit: 0`, no include sorting,
  no comment reflow, left pointer alignment). Third-party folders carry their own `.clang-format` with
  `DisableFormat: true` (`src/common/dep`, `src/plugins/7zip/7za/c`, `.../cpp`, `ftp/openssl`, `pictview/exif/*`, `winscp/*`, ...).
- **`normalize.ps1`** (PowerShell 7.4+, repo root; rules in `normalize_config.json`): runs clang-format on
  `*.cpp *.h *.c` and normalizes a long list of text types (`.rc .rh .rc2 .htm .sln .vcxproj .props .filters .ps1 ...`)
  to UTF-8+BOM and platform EOL, skipping vendored directories. Flags: `-DryRun` (exit code 2 = changes needed),
  `-Staged` (check only staged files; implies dry run), `-Sequential`, `-ThrottleLimit N`, `-ClangFormatPath`,
  `-DebugMode`, `-LogPath`. `.cmd/.bat` are not normalized.
- **License header**: `// SPDX-FileCopyrightText: 2023 Open Salamander Authors` / `// SPDX-License-Identifier: GPL-2.0-or-later`.
  Third-party notices: `doc/third_party.txt`, `doc/license/`.
- **`.gitignore`**: `.vs/`, `*.aps`, `*.vcxproj.user`, generated automation IDL outputs, Python egg-info.
- **Naming**: `__`-prefixed names (`__Trace`, `__Handles`, `C__Trace`) mark common-library internals;
  `FIXME_X64` comments mark known x64 follow-ups; comments are being translated from Czech to English
  (hence `tools/comments`).
- No git hooks are installed; `normalize.ps1 -Staged` is intended for a pre-commit hook.

## 11. tools/, translations/, help/, convert/

**`tools/`** (`tools/README.md`)
- `tools/pyproject.toml` + `uv.lock`: `uv sync` then `uv run <script>` (Python >= 3.13; deps wordfreq, Unidecode,
  plotly, tree-sitter). Entry points: `comment-translation-status`, `comment-find-czech-words`,
  `comment-word-counter`, `comment-code-guard` (all in `tools/comments/`; code_guard runs the Clang preprocessor on
  two repos and diffs to prove a comment-only change did not alter code; stubs in `tools/comments/code_guard_stubs`).
- `tools/codesign/sign_with_retry.cmd`: signing hook stub (section 8).
- `tools/natvis/opensal.natvis`: copy to `%USERPROFILE%\Documents\Visual Studio 2022\Visualizers` to get readable
  `TDirectArray`/`TIndirectArray` in the debugger.
- `tools/salbreak/` (own `.sln`): hotkey Ctrl+Alt+Shift+F12 breaks into all running Salamander instances (debug aid).
- `tools/utfnames/` (own `.vcxproj`): demo utility that creates/lists files with ill-formed UTF-16 names via
  `NtSetInformationFile`, to study ANSI-vs-wide API discrepancies.
- `tools/copytopluginsdir.cmd`, `tools/duration.cmd`: build helpers.

**`translations/`**: one folder per language (`chinesesimplified czech dutch french german hungarian romanian russian
slovak spanish`) containing `<module>.slt` text archives (`salamand.slt` for the core, one per plugin). `.slt` format:
`[EXPORTINFO]` (project, version), `[TRANSLATION]` (LANGID, AUTHOR, ...), then `[DIALOG id]`/string/menu sections.
`translations/readme.txt` describes the (historical, forum-based) translator workflow: translators work on the last
published version, not the current build.

**`src/translator/`** (project `translator`, Win32-only): GUI tool that opens translation projects (`project.atp`),
edits dialog layouts/strings, validates, imports/exports `.slt`, and produces localized `.slg` modules. Command-line
automation switches (see usage text in `src/translator/translator.cpp`): `-quiet-validate-all`, `-quiet-validate-layout`,
`-quiet-import`, `-quiet-import-slt`, `-quiet-export-slt`, `-quiet-export-slt-for-diff`, `-quiet-translate`,
`-quiet-export-spellcheck`, `-quiet-export-sizes`, `-open-layout-editor`.

**`help/`**: `help/src/salamand.hhp|.hhc|.hhk` + `help/src/hh/` (HTML topics incl. `hh/salamand/*.htm`, CSS) compile
with `hhc.exe` (hard-coded `C:\Program Files (x86)\HTML Help Workshop`) into `salamand.chm`. Each plugin has its own
`src/plugins/<name>/help/` (`compile.bat`, `.hhp`, `hh\`); `help/src/compileall.bat` iterates a hard-coded plugin list
(`zip filecomp demoplug ... automation`), and `copy_to_salbin.bat` copies each `.chm` to
`<cfg>_<plat>\help\english\` for all four trees. Shared stop list: `src/plugins/shared/help/en/stop.stp`.

**`convert/`**: code-page conversion tables for the Convert command / internal viewer: `centeuro`, `cyrillic`,
`westeuro`, each with `convert.cfg` (documented menu format: `name=file1|file2`, `WINDOWS_CODE_PAGE=`) and
256-byte `*.tab` files. `!populate_build_dir.cmd` copies them to `<cfg>_<plat>\convert\<set>\`.

## 12. Plugin SDK and shared plugin code

`src/plugins/shared/` is the plugin SDK ("part of the Open Salamander SDK library"): interface headers
`spl_base.h spl_com.h spl_gen.h spl_gui.h spl_fs.h spl_arc.h spl_view.h spl_menu.h spl_thum.h spl_file.h spl_vers.h
spl_zlib.h spl_bzip2.h spl_crypt.h` plus lightweight runtime (`dbg`, `mhandles`, `arraylt`, `winliblt`, `auxtools`,
`lukas/`), `versinfo.rc2`, `baseaddr_*.txt`, `vcxproj/*.props`, `sqlite/sqlite3.h`. `spl_vers.h` holds the global
version (currently 5.0.0) consumed by every `versinfo.rh2`. Details in doc 06.

## 13. Auxiliary executables

| Project / folder | Output | Purpose |
|---|---|---|
| `src/lang/` (`lang.vcxproj`) | `lang\english.slg` | English resource DLL of the core (`lang.rc`, `texts.rc2`, `..\resource.rh2`); Salamander loads `lang\<SLGName>` at startup |
| `src/salmon/` | `utils\salmon.exe` | "Open Salamander Bug Reporter": crash detection/reporting. Core talks to it through shared memory (`src/salmoncl.cpp`); it builds minidumps (`minidump.cpp`), compresses reports (`compress.cpp`) and uploads them (`upload.cpp`). Built in Debug and Release; uses common `trace/handles/array/winlib/str`. |
| `src/salopen/` | `utils\salopen.exe` | tiny no-CRT helper that opens a file association out-of-process (command line: Salamander PID, file-mapping handle, position; the file name is passed via shared memory, `SalOpenExecute` in `src/consts.h`); used only when config `UseSalOpen` is set, otherwise the association runs directly |
| `src/salspawn/` | `utils\salspawn.exe` | console helper that launches external archivers and returns structured error codes (see header comment in `salspawn.cpp`; error base in `src/pack.h`); ignores Ctrl+C/Break so the archiver finishes first |
| `src/shellext/` (`salextx86`, `salextx64`) | `utils\salextx86.dll`, `salextx64.dll` | Explorer shell extension: context-menu handler + copy hook (`ctxmenu.c`, `copyhook.c`, `shellext.def`); pure C, static CRT |
| `src/reglib/` | (compiled into core; `REGLIBA.vcxproj` is standalone/not in the sln) | offline Windows Registry hive file access (`regparse.cpp`, `reginmem.cpp`, `regcopy.cpp`) |
| `src/tserver/` | `tserver\<cfg>\tserver.exe` | **Trace Server** (v2.03): the viewer for `TRACE_I/E/C` output from Salamander and plugins; built with `__TRACESERVER`; uses `common/` trace, handles, messages, winlib, dib, sheets |
| `src/vcxproj/sqlite/` + `src/common/dep/sqlite` | `utils\sqlite.dll` | SQLite 3.28.0 as a DLL; the core loads it dynamically (`src/shiconov.cpp`, header `src/plugins/shared/sqlite/sqlite3.h`) |
| `src/setup/` (`setup`, `remove`) | `setup.exe`, `remove.exe` | installer / uninstaller (INF-driven: `doinst.c`, `infinst.c`, `instwiz.c`; remove has en/cz/de resource variants); C with `lstrfix.c` |
| `src/sfx7zip/` | `sfx7zip\<cfg>\sfx7zip.exe` | self-extractor stub based on 7-Zip/LZMA sources (`FOR_SALAMANDER_SETUP` when `OPEN_VERSION`); built standalone and no in-tree project references it (consumer not found in this repo) |
| `src/translator/` | `translator.exe` | see section 11 |
| `src/res/` | (resources) | shared icons, bitmaps, `toolbars\` (copied by populate script), SVGs |

## 14. How to build and run from scratch

1. Install VS2022 + C++ workload + Windows 11 SDK; optionally PowerShell 7.4, HTML Help Workshop.
2. Pick an output directory and set the variable **with trailing backslash**:
   `setx OPENSAL_BUILD_DIR D:\Build\OpenSal\` (new shell afterwards).
3. Open a VS 2022 Developer prompt (or rely on `build.cmd`'s default MSBuild path) and run, from `src\vcxproj`:
   `build.cmd Debug x64` (add `build.cmd Debug Win32` for 32-bit), or `rebuild.cmd` (menu option 5 also builds
   the utilities), or open `salamand.sln` in VS and pick a configuration.
4. To also get salopen/salspawn/shellext/setup/tserver/translator build the `Utils (Release)` configuration:
   `msbuild salamand.sln /p:Configuration="Utils (Release)" /p:Platform=x64` (and `Win32`).
5. Run `src\vcxproj\!populate_build_dir.cmd`: first edit the hard-coded `MSVC_REDIST_PATH`, `UCRT_REDIST_PATH`,
   `UCRTD_REDIST_PATH` to the versions installed on your machine; answer `Y` to compile help if HTML Help Workshop is installed.
6. Run `%OPENSAL_BUILD_DIR%salamander\Debug_x64\salamand.exe`. English UI comes from `lang\english.slg`; on first run
   (or config-version upgrade) the core auto-installs plugins found in the standard `plugins\` subfolder
   (`Plugins.AutoInstallStdPluginsDir`, `src/salamdr1.cpp`).
7. Optional: `pwsh -File .\normalize.ps1 -DryRun` before committing.

### Build a single plugin from the command line (verified)

Plugin project directly (builds the plugin and its `lang_<name>` reference; ~5 s for dbviewer):

```
set OPENSAL_BUILD_DIR=D:\Build\OpenSal\
msbuild src\plugins\dbviewer\vcxproj\dbviewer.vcxproj /p:Configuration=Debug /p:Platform=x64 /m
```

Via the solution (target name = project name): 

```
msbuild src\vcxproj\salamand.sln /t:dbviewer /p:Configuration=Debug /p:Platform=Win32 /m
```

Both produce `%OPENSAL_BUILD_DIR%salamander\Debug_<x64|x86>\plugins\dbviewer\dbviewer.spl` and `...\lang\english.slg`.
`msbuild` must come from a VS2022 Developer prompt (or `...\2022\Community\MSBuild\Current\Bin` on PATH).

## 15. How to add a new plugin project to the solution

Derived from `src/plugins/dbviewer` and `src/plugins/demoplug` (the latter is the sample/template plugin):

1. **Sources** in `src/plugins/<name>/`: `<name>.cpp/.h`, `precomp.h` + `precomp.cpp`, `<name>.def`
   (`LIBRARY <NAME>.SPL` + `EXPORTS SalamanderPluginEntry` and `SalamanderPluginGetReqVer`), `<name>.rc/.rh/.rh2`,
   `versinfo.rh2` (copy dbviewer's; set `VERSINFO_*`, includes `spl_vers.h`), `res/`, and `lang/` with `lang.rc`,
   `lang.rc2`, `lang.rh` (translatable resources; all UI text lives here, not in the `.spl`).
2. **`src/plugins/<name>/vcxproj/`**: copy `dbviewer.vcxproj`, `dbviewer.props`, `lang_dbviewer.vcxproj`,
   `lang_dbviewer.props`, `.filters`; rename; give each vcxproj a **new `<ProjectGuid>`**; make the plugin's
   `<ProjectReference Include="lang_<name>.vcxproj">` carry the lang project's GUID; set `ShortProjectName`
   in `lang_<name>.props`. Keep the import order (x86/x64 -> plugin_base -> plugin_debug|release -> `<name>.props`;
   for lang: `lang_<name>.props` first). `ProjectName` must equal the `.def` file basename and the base-address key.
3. **Add both projects to `src/vcxproj/salamand.sln`** (VS: Add -> Existing Project, or hand-edit): two `Project(...)`
   entries with type GUID `{8BC9CEB8-8B4A-11D0-8D11-00A0C91BC942}`, and the `ProjectConfigurationPlatforms` lines
   (copy dbviewer's 10 lines each: `Debug|Win32/x64`, `Release|Win32/x64` with `ActiveCfg`+`Build.0`, and
   `Utils (Release)|*` `ActiveCfg` only) using the new GUIDs.
4. **Base addresses**: append `<name>` and `lang_<name>` lines to `src/plugins/shared/baseaddr_x86.txt` and
   `baseaddr_x64.txt` with unused, non-overlapping addresses (follow the `0x20N00000`/`0x30N00000` pattern).
5. **Code**: include `dbg.h`, `arraylt.h`, `winliblt.h` (and optionally `mhandles.h`, `auxtools.h`) from
   `src/plugins/shared`; call `SalamanderDebug = salamander->GetSalamanderDebug()` and `InitializeWinLib(...)` in
   `SalamanderPluginEntry` (see doc 06).
6. **Optional**: `help/` folder (copy dbviewer's `compile.bat`/`.hhp`) and add the name to `PLUGIN_LIST` in
   `help/src/compileall.bat`; `translations/<lang>/<name>.slt` per language; sample/doc entries.
7. **Verify** with the single-plugin command above, then a Release build, then `normalize.ps1 -DryRun`.

## 16. Gotchas

- `Platform` is `Win32`, not `x86` (MSBuild); folders say `x86`.
- `OPENSAL_BUILD_DIR` without a trailing backslash breaks all paths silently.
- Release builds call a stub signer, so "signed" binaries are an operator concern.
- `Debug|*` solution builds skip the "utils" projects; run the `Utils (Release)` pass once (or use `rebuild.cmd`).
- `!populate_build_dir.cmd` redistributable versions are hard-coded.
- `src/plugins/shared/libs\<plat>` is on the linker path but absent from the repo; unrar/FTP/WinSCP need extra third-party pieces (README).
- Third-party directories are excluded from formatting/normalization; do not "fix" them.
