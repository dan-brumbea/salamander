# Open Salamander: overview

Open Salamander is a dual-pane file manager for Windows. It was released as freeware in 1997
("Servant Salamander"), then sold commercially by Altap, and open-sourced under
**GPL-2.0-or-later** in 2023 as version 5.0. It is written in **C++ against the raw Win32 API**.
There is no MFC or ATL, and the STL, smart pointers, and RAII are mostly absent. The code predates
those practices (see the project `README.md`).

## Repository layout

| Path | What it is |
|---|---|
| `src/*.cpp, *.h` | The core executable `salamand.exe`: main window, panels, file operations, internal viewer, archivers, configuration. See [02-core-architecture.md](02-core-architecture.md) |
| `src/common/` | Libraries shared by the core and some helpers: arrays, strings, tracing, the WinLib window framework, regex, Boyer-Moore search. See [06-common-libraries.md](06-common-libraries.md) |
| `src/common/dep/` | Vendored third-party code |
| `src/plugins/` | 36 plugin folders (plus `shared/`), each built as its own DLL (`.spl`) plus a language DLL (`.slg`). See [03-plugin-system.md](03-plugin-system.md) and [04-plugin-catalog.md](04-plugin-catalog.md) |
| `src/plugins/shared/` | **The plugin SDK** (`spl_*.h`) and light helper libraries compiled into each plugin |
| `src/lang/` | English resources for the core (`salamand.slg`) |
| `src/salmon`, `salopen`, `salspawn`, `tserver`, `shellext`, `setup`, `sfx7zip`, `reglib`, `translator` | Helper executables and DLLs. See [05-build-and-tooling.md](05-build-and-tooling.md) |
| `src/vcxproj/` | Visual Studio 2022 solution `salamand.sln`, shared `.props`, build scripts |
| `translations/` | `.slt` translation files per language, consumed by the translator tool |
| `help/` | User manual sources (HTML Help) |
| `convert/` | Code-page conversion tables used by the Convert command and by viewers (including DBViewer) |
| `tools/` | Developer utilities: code signing, natvis, normalization helpers |
| `doc/` | License, third-party notices, and this knowledge base |

## Key concepts and glossary

| Term | Meaning |
|---|---|
| **Panel** | One of the two file lists (`CFilesWindow`). Panels can show disk paths, archives (through archiver plugins), or plugin file systems |
| **SPL** | "Salamander PLugin", a DLL with a `.spl` extension that exports `SalamanderPluginEntry` |
| **SLG** | "Salamander LanGuage", a resource-only DLL holding translated strings and dialogs, one per module per language |
| **SLT** | Text translation source for an SLG (`translations/<lang>/*.slt`) |
| **Viewer plugin** | Implements `CPluginInterfaceForViewerAbstract::ViewFile`. It opens its own top-level window, usually on its own thread |
| **Archiver plugin** | Lists, extracts, and packs archives and presents them in a panel |
| **FS plugin** | Provides a virtual file system shown in a panel (FTP, registry, network) |
| **Menu extension** | Adds commands to the Plugins menu |
| **Enablers** | `DWORD` flags that menu and toolbar items point to. When a flag is nonzero the item is enabled. Used by Salamander's custom menu and toolbar controls |
| **Call-stack messages** | `CALL_STACK_MESSAGEn(...)` macros that keep a per-thread breadcrumb stack, included in crash reports by `salmon` |
| **TRACE_I / TRACE_E** | Info and error trace macros sent to the Trace Server (`tserver`) in debug builds |
| **WinLib / winliblt** | The in-house `CWindow` / `CDialog` / `CTransferInfo` framework: full version in `src/common/winlib.*`, plugin "lite" version in `src/plugins/shared/winliblt.*` |

## Conventions
- All sources are **UTF-8 with BOM** and formatted with **clang-format**. `normalize.ps1` enforces
  this.
- Every source file starts with SPDX headers (`GPL-2.0-or-later`).
- Comments were originally Czech and have been machine-translated to English. Some comments read
  awkwardly as a result.
- Memory: raw `new` / `malloc` with explicit `IsGood()` checks on containers. Handles are tracked
  in debug builds through `HANDLES(...)` macros (core) or `mhandles` (plugins).
- Error handling: `BOOL` returns plus message boxes. No exceptions.

## Topic index
See [README.md](README.md).
