// SPDX-FileCopyrightText: 2023 Open Salamander Authors
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

// Image decoding backends of PictView.
//
// PictView talks to its decoder through the PVW32DLL function table (struct CPVW32DLL).
// Historically the only decoder was the closed-source PVW32Cnv.dll (in-process on x86,
// through the 32-bit salpvenv.exe envelope on x64). That DLL is not part of the open-source
// tree, so PictView now has its own backend built on the Windows Imaging Component (WIC)
// plus a few built-in decoders (SVG, PSD, TGA, PNM, QOI, PCX).
//
// InitPVBackend() fills PVW32DLL:
//   - when PVW32Cnv.dll (and on x64 also salpvenv.exe) is not present, PVW32DLL is the own
//     backend alone;
//   - when it is present, PVW32DLL is a dispatcher: images are opened by the DLL first and by
//     the own backend when the DLL cannot open them; calls taking an image handle go to the
//     backend that opened the image.

// Format codes (PVImageInfo.Format) of formats unknown to PVW32Cnv.dll
#define PVF_WEBP 100
#define PVF_HEIF 101
#define PVF_AVIF 102
#define PVF_JXL 103
#define PVF_JXR 104
#define PVF_SVG 105
#define PVF_QOI 106
#define PVF_CAMERA_RAW 107
#define PVF_WIC_OTHER 108

// Error codes of the own backend that PVW32Cnv.dll does not know
#define PVC_NO_WIC_CODEC ((PVCODE) - 60) // Windows has no codec installed for this format

// Loads PVW32Cnv.dll when present and fills PVW32DLL; returns FALSE only when the own
// backend cannot be used either.
BOOL InitPVBackend(HWND hParentWnd, LPCTSTR pluginDir);
void ReleasePVBackend();

// TRUE when PVW32Cnv.dll is in use (images it cannot open go to the own backend)
BOOL PVBackendHasLegacyDll();

// Returns TRUE if the own backend can write 'format' (PVF_xxx) at all.
BOOL PVOwnCanSaveFormat(DWORD format);

// The own backend's function table and a test whether a handle belongs to it
extern CPVW32DLL PVOwn;
BOOL PVOwnIsHandle(LPPVHandle h);
