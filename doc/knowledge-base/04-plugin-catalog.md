# 04 - Plugin catalog

Every folder under `src/plugins` (except `shared/`, the SDK + helper sources; see `03-plugin-system.md`).
Type = what the plugin registers via `SetBasicPluginData` (`FUNCTION_*`) and `Connect` (viewer masks, menu items,
thumbnails). "In sln" = has a project in `src/vcxproj/salamand.sln` (Release|Win32 and Release|x64 both have `Build.0`
entries for the ones I checked). Every plugin except `winscp` also has a `lang_<name>` project (`.slg`).
Output: `$(OPENSAL_BUILD_DIR)salamander\<Cfg>_<x86|x64>\plugins\<name>\<name>.spl`.
Source of "purpose": the plugin's own `IDS_PLUGIN_DESCRIPTION` string in `lang/lang.rc*`; third-party list: `doc/third_party.txt`.

## 1. SDK samples

| Plugin | Type | Purpose | Notes |
|---|---|---|---|
| `demoplug` | archiver (view+edit, custom pack/unpack), file system (`dfs`), viewer (`*.dop;*.dop2`), menu ext (static or dynamic via `ENABLE_DYNAMICMENUEXT`), thumbnail loader (`*.bmp`), config | Kitchen-sink SDK sample exercising every plugin interface; also the reference for `ConfigVersion` upgrades and `SalamanderPluginGetSDKVer` | Only plugin besides `diskmap` to export `GetSDKVer`. In sln |
| `demoview` | viewer (`*.dmv`), menu ext (1 item), thumbnail loader (`*.bmv`), config | Minimal viewer sample: own thread per viewer window, menu bar + toolbar via `SalamanderGUI`, lock handling, next/previous file | Template for new viewers (checklist in `03-plugin-system.md` section 8). In sln |
| `demomenu` | menu ext only (`functions = 0`) | Minimal menu-extension sample | In sln |

## 2. Viewers

| Plugin | Viewer masks | Purpose | Third-party / deps | Notes |
|---|---|---|---|---|
| `dbviewer` | `*.csv;*.dbf` | dBase / FoxPro / CSV table viewer | own `csvlib`, `dbflib` | Uses host GUI (menu/toolbar), conversion tables, search objects; in sln |
| `ieviewer` | `*.htm;*.html;*.xml;*.mht;*.md;*.mdown;*.markdown` | HTML/XML viewer on the Internet Explorer `IWebBrowser2` control; Markdown rendered to HTML | `cmark-gfm` (GitHub fork of cmark), github-markdown-css (see `third_party.txt`); IE/WebBrowser control at runtime | One of the 4 default plugins on a fresh config; in sln |
| `mmviewer` | `*.mp3;*.mp2;*.aac;*.mp4;*.m4a;*.m4b;*.wav;*.wave;*.wma;*.ogg` (+ MOD masks under `_MOD_SUPPORT_`, enabled in `precomp.h`) | Shows tags/info of multimedia files (ID3v1/v2, MPEG header, MP4, OGG, MOD); export to HTML/XML; menu items | Software by Tomas Jelinek (`third_party.txt`) | In sln |
| `peviewer` | `*.cpl;*.dll;*.drv;*.exe;*.ocx;*.spl;*.sys;*.scr` | Portable Executable inspector (headers, imports/exports, resources, debug dirs); config | none | Dumps the analysis to a temp text file and shows it in the built-in text viewer via `ViewFileInPluginViewer(NULL, &CSalamanderPluginInternalViewerData, useCache=TRUE, ...)` (`peviewer.cpp:407`); uses none of `SalamanderGUI`; in sln |
| `pictview` | many raster/vector formats (`*.psp*;*.dtx;*.dds;*.nef;*.crw;*.eps;*.ai;*.raf;*.mov;*.tiff;*.mng;...`) | Image viewer + converter; thumbnail loader for a similar set; scanning (TWAIN x86 / WIA x64); menu items; EXIF | `libexif` + `libjpeg` (`exif/` -> `exif.dll`), closed engine `PVW32Cnv.dll` (Jan Patera); `salpvenv.exe` 32-bit helper | See build notes: engine closed. In sln (`pictview`, `exif`, `salpvenv`) |

## 3. Archivers

| Plugin | Formats | Capabilities | Third-party / deps | Notes |
|---|---|---|---|---|
| `zip` | zip, pk3, pk4, jar | panel view+edit, custom pack+unpack, config; menu items; SFX creation | Own deflate/inflate, zlib portions, AES encryption code; `selfextr` (SFX stub), `sfxmake`, `zip2sfx` helper EXEs | `zip2sfx` in sln; `selfextr` and `sfxmake` are NOT in the sln. Default plugin |
| `7zip` | 7z (+ other formats supported by 7-Zip) | panel view+edit, custom pack+unpack, config; menu items | Patched 7-Zip 16.02 (`7za/`, ALTAP branch, see `7zip/doc/how-to-patch-7za.dll.txt`) built as `7za.dll` + `7zwrapper` | Extra export `AddCallStackObject`; 7za threads call back into the plugin (see `7zip/doc/notes.txt`); in sln (`7zip`, `7za`, `7zwrapper`) |
| `tar` | tar, tgz, taz, tbz, gz, bz, bz2, z, rpm, cpio, deb | panel view, custom unpack, viewer (`*.rpm`), config | bzip2 (Julian Seward), own gzip/compress/lzh/rpm/deb code; host `CSalamanderBZIP2/ZLIB` | Default plugin; in sln |
| `pak` | Quake PAK | panel view+edit, custom pack+unpack; menu item | `pak/dll` -> `PAKLIB.DLL` helper | Default plugin; in sln |
| `unrar` | rar | panel view, custom unpack, config | `unrar.dll` (Alexander Roshal) loaded at runtime from the plugin dir (`unrar.cpp:916`) | `unrar.dll` NOT in repo: plugin builds but fails at runtime (`IDS_ERRLOADLIB`). In sln |
| `unarj` | arj | panel view, custom unpack, config | ARJ Software decompression code | In sln |
| `uncab` | cab | panel view, custom unpack, config | Microsoft decompression library | In sln |
| `unchm` | chm | panel view, custom unpack | CHMLIB (Jed Wing) built as `chmlib.dll` | In sln (`unchm`, `chmlib`) |
| `unlha` | lzh, lha, lzs | panel view, custom unpack | LHA decoder code (`lha.cpp`) | In sln |
| `unfat` | ima (FAT12/16/32 images) | panel view, custom unpack | none | In sln |
| `uniso` | iso, isz, nrg, bin, img, pdi, cdi, cif, ncd, c2d, dmg (+ mdf viewer mask) | panel view, custom unpack, viewer, config | ISZ SDK (EZB Systems) | In sln |
| `unmime` | eml, b64, uue, xxe, hqx, ntx, cnm | panel view, custom unpack, config | none | In sln |
| `unole` | ole (OLE compound docs) | panel view, custom unpack, config | Windows OLE storage APIs | In sln |

## 4. File systems (panel paths `fsname:`)

| Plugin | FS name | Purpose | Third-party / deps | Notes |
|---|---|---|---|---|
| `ftp` | `ftp` | FTP client (+ FTPS), many menu items/submenus, uses Password Manager | OpenSSL: `libeay32.dll` / `ssleay32.dll` loaded at runtime from plugin dir (`ssl.cpp:774-782`); headers in `ftp/openssl/`; `servers/` contains the server auto-detect grammar (`autodetect.grm`) and notes | OpenSSL DLLs NOT in repo: SSL features unavailable at runtime. In sln |
| `winscp` | `winscp` | SFTP/SCP client built on the WinSCP core + PuTTY; uses Password Manager | WinSCP (Martin Prikryl), PuTTY | C++ Builder projects only (`*.bpr`, `*.bpf`, `makefile`), no `.vcxproj`, NOT in sln; `lang/` holds only `empty.txt`; flagged unsupported on x64 (`IsPluginUnsupportedOnX64`) |
| `nethood` | (suggested name) | Network neighborhood: replaces the "Network" item (`SetPluginIsNethood`), config | Windows networking APIs | In sln |
| `portables` | (suggested name) | Windows Portable Devices (phones, cameras) via WPD | bundled WTL (`portables/wtl`), WPD API | Has a second legacy project dir `vcproj2015_manison`; in sln (`vcxproj/`) |
| `wmobile` | `CE` | Windows Mobile / CE device files via RAPI | `wmobile/rapi`; software by Juraj Rojko | Legacy tech (ActiveSync/WMDC); in sln |
| `regedt` | `reg` | Browse/edit Windows Registry as a file system; menu items, config | Windows registry API | In sln |
| `undelete` | `del` | Recover deleted files from FAT/NTFS volumes; menu items, config | own volume/FAT/exFAT parsers (`library/`) | Reads raw volumes; in sln |
| `folders` | `fld` | Special shell folders (Desktop, Control Panel, Recycle Bin...) | Windows shell | In sln |

## 5. Menu extensions / tools (no viewer, archiver or FS)

| Plugin | Function | Purpose | Third-party / deps | Notes |
|---|---|---|---|---|
| `automation` | config + load/save + dynamic menu ext | Run scripts (Active Scripting engines: JScript, VBScript, ActivePython registered in `knownengines.cpp`) that drive Salamander via COM automation objects (panel, items, progress, GUI forms) | Windows Script Host / Active Scripting; MIDL type library (`salamander.idl`, `generated/`) | `sample-scripts/`, `scripts/` shipped; in sln |
| `checksum` | config + menu items | SFV / MD5 / SHA-1 / SHA-256 / SHA-512 calculator + verifier | LibTomCrypt (`tomcrypt/`, public domain) | In sln |
| `checkver` | config + menu items, **load on start** | Check for new Salamander/plugin versions over the internet | WinINet (`internet.cpp`) | In sln |
| `diskmap` | load/save + menu (1 item, Ctrl+Shift+D, disk paths only) | Treemap visualization of disk usage (cushion treemap) | none (own GUI classes under `DiskMap/`) | Also exports `GetSDKVer`; uses `SetIconListForGUI`; in sln |
| `filecomp` | config + menu items | Visual comparison of text/binary files | `fcremote.exe` helper (lets other applications launch a comparison, see `filecomp/help` `using_cmpfilesfromotherapps`); `lukas/diff.h` | In sln (`filecomp`, `fcremote`) |
| `renamer` | config + menu items | Batch renamer with live preview and regular expressions | own `regexp.cpp`; `lukas/str.*` | In sln |
| `splitcbn` | config + menu items | Split and combine files | none | In sln |

## 6. Build and runtime caveats (from `README.md` + code)

- Whole tree: VS2022 (toolset v143), `OPENSAL_BUILD_DIR` env var (with trailing backslash), open `src/vcxproj/salamand.sln`
  or run `src/vcxproj/rebuild.cmd`; `!populate_build_dir.cmd` copies redistributables / third-party files into the build dir.
- PictView: the engine `PVW32Cnv.dll` and `PVW32Cnv.lib` were removed (closed source, GPL conflict; `pictview/lib/readme.txt`, 11/2023; goal: move to WIC or another library).
  `pictview.spl` loads `PVW32Cnv.dll` at runtime; `salpvenv.vcxproj` lists `..\lib\PVW32Cnv.lib` as a `Library` input, so the sln cannot link `salpvenv.exe` without it. x64 PictView uses the 32-bit engine
  through `salpvenv.exe` (`PICTVIEW_DLL_IN_SEPARATE_PROCESS`).
- Encrypt plugin: deprecated (incompatible with modern SSDs per README); there is no `encrypt` folder in `src/plugins`.
- UnRAR: compiles; needs `unrar.dll` next to the plugin at runtime (not in repo; download from rarlab, README link).
- FTP: compiles (OpenSSL headers are in `ftp/openssl`); needs OpenSSL DLLs (named `libeay32.dll`/`ssleay32.dll` in code) at runtime for TLS.
- WinSCP: requires Embarcadero C++ Builder; not part of the Visual Studio solution; not loadable in x64 builds.
- Plugins not in the Visual Studio solution: `winscp` only (plus the ZIP SFX stub projects `selfextr`, `sfxmake`).
- Legacy-tech plugins (kept, but low value on modern systems): `wmobile` (RAPI), `unfat`, `unarj`, `unlha`, `unmime`, `unole`.
- Default configuration (no registry): ZIP, TAR, PAK, IEViewer installed (`CPlugins::Load`, `src/plugins2.cpp:1541`).
- `lang_*` projects: each builds `english.slg` (`TargetName english`); the SLG `VERSIONINFO` must equal the SPL's or the host refuses it (`IsSLGFileValid`). A `translator` project also exists in the sln.
