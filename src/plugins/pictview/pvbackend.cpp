// SPDX-FileCopyrightText: 2023 Open Salamander Authors
// SPDX-License-Identifier: GPL-2.0-or-later

// Selection of PictView's decoding backend (see pvbackend.h): the own backend alone, or
// PVW32Cnv.dll first and the own backend for what the DLL cannot open.

#include "precomp.h"

#include "lib/pvw32dll.h"
#include "pictview.h"
#include "pvbackend.h"
#include "PixelAccess.h"
#ifdef PICTVIEW_DLL_IN_SEPARATE_PROCESS
#include "PVEXEWrapper.h"
#endif

static CPVW32DLL Legacy; // PVW32Cnv.dll (x86) or the stubs of the salpvenv.exe envelope (x64)
static BOOL HasLegacy = FALSE;

BOOL PVBackendHasLegacyDll()
{
    return HasLegacy;
}

//****************************************************************************
//
// Dispatcher used when PVW32Cnv.dll is present
//

#define ROUTE(h) (PVOwnIsHandle(h) ? PVOwn : Legacy)

static PVCODE WINAPI DReadImage2(LPPVHandle Img, HDC PaintDC, RECT* pDRect, TProgressProc Progress, void* AppSpecific, int ImageIndex)
{
    return ROUTE(Img).PVReadImage2(Img, PaintDC, pDRect, Progress, AppSpecific, ImageIndex);
}

static PVCODE WINAPI DCloseImage(LPPVHandle Img)
{
    return ROUTE(Img).PVCloseImage(Img);
}

static PVCODE WINAPI DDrawImage(LPPVHandle Img, HDC PaintDC, int X, int Y, LPRECT rect)
{
    return ROUTE(Img).PVDrawImage(Img, PaintDC, X, Y, rect);
}

static const char* WINAPI DGetErrorText(DWORD ErrorCode)
{
    // the own backend returns the DLL's error codes, except for its own ones
    if (ErrorCode == PVC_NO_WIC_CODEC)
        return PVOwn.PVGetErrorText(ErrorCode);
    return Legacy.PVGetErrorText(ErrorCode);
}

static PVCODE WINAPI DOpenImageEx(LPPVHandle* Img, LPPVOpenImageExInfo pOpenExInfo, LPPVImageInfo pImgInfo, int Size)
{
    PVCODE code = Legacy.PVOpenImageEx(Img, pOpenExInfo, pImgInfo, Size);
    if (code == PVC_OK)
        return code;
    *Img = NULL;
    if (pOpenExInfo != NULL && (pOpenExInfo->Flags & PVOF_USERDEFINED_INPUT) && pOpenExInfo->SeekFunc != NULL)
        pOpenExInfo->SeekFunc(pOpenExInfo->Handle, 0, FILE_BEGIN);
    PVCODE own = PVOwn.PVOpenImageEx(Img, pOpenExInfo, pImgInfo, Size);
    if (own == PVC_OK || own == PVC_NO_WIC_CODEC)
        return own;
    *Img = NULL;
    return code; // the DLL knows more formats: its reason is the better one
}

static PVCODE WINAPI DSetBkHandle(LPPVHandle Img, COLORREF BkColor)
{
    return ROUTE(Img).PVSetBkHandle(Img, BkColor);
}

static DWORD WINAPI DGetDLLVersion(void)
{
    return Legacy.PVGetDLLVersion();
}

static PVCODE WINAPI DSetStretchParameters(LPPVHandle Img, DWORD Width, DWORD Height, DWORD Mode)
{
    return ROUTE(Img).PVSetStretchParameters(Img, Width, Height, Mode);
}

static PVCODE WINAPI DLoadFromClipboard(LPPVHandle* Img, LPPVImageInfo pImgInfo, int Size)
{
    PVCODE code = Legacy.PVLoadFromClipboard(Img, pImgInfo, Size);
    if (code == PVC_OK)
        return code;
    *Img = NULL;
    PVCODE own = PVOwn.PVLoadFromClipboard(Img, pImgInfo, Size);
    if (own == PVC_OK)
        return own;
    *Img = NULL;
    return code;
}

static PVCODE WINAPI DGetImageInfo(LPPVHandle Img, LPPVImageInfo pImgInfo, int Size, int ImageIndex)
{
    return ROUTE(Img).PVGetImageInfo(Img, pImgInfo, Size, ImageIndex);
}

static PVCODE WINAPI DSetParam(LPPVHandle Img)
{
    return Legacy.PVSetParam(Img);
}

static PVCODE WINAPI DGetHandles2(LPPVHandle Img, LPPVImageHandles* pHandles)
{
    return ROUTE(Img).PVGetHandles2(Img, pHandles);
}

static PVCODE WINAPI DSaveImage(LPPVHandle Img, const char* OutFName, LPPVSaveImageInfo pSii, TProgressProc Progress, void* AppSpecific, int ImageIndex)
{
    return ROUTE(Img).PVSaveImage(Img, OutFName, pSii, Progress, AppSpecific, ImageIndex);
}

static PVCODE WINAPI DChangeImage(LPPVHandle Img, DWORD Flags)
{
    return ROUTE(Img).PVChangeImage(Img, Flags);
}

static DWORD WINAPI DIsOutCombSupported(int Fmt, int Compr, int Colors, int ColorModel)
{
    // asked before an image is chosen: the DLL writes more formats
    return Legacy.PVIsOutCombSupported(Fmt, Compr, Colors, ColorModel);
}

static PVCODE WINAPI DReadImageSequence(LPPVHandle Img, LPPVImageSequence* ppSeq)
{
    return ROUTE(Img).PVReadImageSequence(Img, ppSeq);
}

static PVCODE WINAPI DCropImage(LPPVHandle Img, int Left, int Top, int Width, int Height)
{
    return ROUTE(Img).PVCropImage(Img, Left, Top, Width, Height);
}

static bool DGetRGBAtCursor(LPPVHandle Img, DWORD Colors, int x, int y, RGBQUAD* pRGB, int* pIndex)
{
    return ROUTE(Img).GetRGBAtCursor(Img, Colors, x, y, pRGB, pIndex);
}

static PVCODE DCalculateHistogram(LPPVHandle Img, const LPPVImageInfo pvii, LPDWORD luminosity, LPDWORD red, LPDWORD green, LPDWORD blue, LPDWORD rgb)
{
    return ROUTE(Img).CalculateHistogram(Img, pvii, luminosity, red, green, blue, rgb);
}

static PVCODE DCreateThumbnail(LPPVHandle Img, LPPVSaveImageInfo pSii, int imageIndex, DWORD imgWidth, DWORD imgHeight,
                               int thumbWidth, int thumbHeight, CSalamanderThumbnailMakerAbstract* thumbMaker, DWORD thumbFlags,
                               TProgressProc progressProc, void* progressProcArg)
{
    return ROUTE(Img).CreateThumbnail(Img, pSii, imageIndex, imgWidth, imgHeight, thumbWidth, thumbHeight, thumbMaker,
                                      thumbFlags, progressProc, progressProcArg);
}

static PVCODE DSimplifyImageSequence(LPPVHandle Img, HDC dc, int ScreenWidth, int ScreenHeight, LPPVImageSequence& pSeq, const COLORREF& bgColor)
{
    return ROUTE(Img).SimplifyImageSequence(Img, dc, ScreenWidth, ScreenHeight, pSeq, bgColor);
}

static const CPVW32DLL Dispatcher = {
    DReadImage2,
    DCloseImage,
    DDrawImage,
    DGetErrorText,
    DOpenImageEx,
    DSetBkHandle,
    DGetDLLVersion,
    DSetStretchParameters,
    DLoadFromClipboard,
    DGetImageInfo,
    DSetParam,
    DGetHandles2,
    DSaveImage,
    DChangeImage,
    DIsOutCombSupported,
    DReadImageSequence,
    DCropImage,
    DGetRGBAtCursor,
    DCalculateHistogram,
    DCreateThumbnail,
    DSimplifyImageSequence,
    NULL,
    ""};

//****************************************************************************
//
// Initialization
//

static BOOL FileExists(LPCTSTR dir, LPCTSTR name, TCHAR* path, int pathSize)
{
    _sntprintf_s(path, pathSize, _TRUNCATE, _T("%s\\%s"), dir, name);
    DWORD attr = GetFileAttributes(path);
    return attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY);
}

#ifndef PICTVIEW_DLL_IN_SEPARATE_PROCESS
static BOOL LoadLegacyDll(LPCTSTR path)
{
    HMODULE h = LoadLibrary(path);
    if (h == NULL)
    {
        TRACE_E("LoadLibrary(PVW32Cnv.dll) failed");
        return FALSE;
    }
    memset(&Legacy, 0, sizeof(Legacy));
    Legacy.PVReadImage2 = (TPVReadImage2)GetProcAddress(h, "PVReadImage2");
    Legacy.PVCloseImage = (TPVCloseImage)GetProcAddress(h, "PVCloseImage");
    Legacy.PVDrawImage = (TPVDrawImage)GetProcAddress(h, "PVDrawImage");
    Legacy.PVGetErrorText = (TPVGetErrorText)GetProcAddress(h, "PVGetErrorText");
    Legacy.PVOpenImageEx = (TPVOpenImageEx)GetProcAddress(h, "PVOpenImageEx");
    Legacy.PVSetBkHandle = (TPVSetBkHandle)GetProcAddress(h, "PVSetBkHandle");
    Legacy.PVGetDLLVersion = (TPVGetDLLVersion)GetProcAddress(h, "PVGetDLLVersion");
    Legacy.PVSetStretchParameters = (TPVSetStretchParameters)GetProcAddress(h, "PVSetStretchParameters");
    Legacy.PVLoadFromClipboard = (TPVLoadFromClipboard)GetProcAddress(h, "PVLoadFromClipboard");
    Legacy.PVGetImageInfo = (TPVGetImageInfo)GetProcAddress(h, "PVGetImageInfo");
    Legacy.PVSetParam = (TPVSetParam)GetProcAddress(h, "PVSetParam");
    Legacy.PVGetHandles2 = (TPVGetHandles2)GetProcAddress(h, "PVGetHandles2");
    Legacy.PVSaveImage = (TPVSaveImage)GetProcAddress(h, "PVSaveImage");
    Legacy.PVChangeImage = (TPVChangeImage)GetProcAddress(h, "PVChangeImage");
    Legacy.PVIsOutCombSupported = (TPVIsOutCombSupported)GetProcAddress(h, "PVIsOutCombSupported");
    Legacy.PVReadImageSequence = (TPVReadImageSequence)GetProcAddress(h, "PVReadImageSequence");
    Legacy.PVCropImage = (TPVCropImage)GetProcAddress(h, "PVCropImage");
    Legacy.GetRGBAtCursor = GetRGBAtCursor;
    Legacy.CalculateHistogram = CalculateHistogram;
    Legacy.CreateThumbnail = CreateThumbnail;
    Legacy.SimplifyImageSequence = SimplifyImageSequence;
    Legacy.Handle = h;
    // the functions PictView needs from a DLL built for Salamander
    if (!Legacy.PVReadImage2 || !Legacy.PVCloseImage || !Legacy.PVDrawImage || !Legacy.PVGetErrorText ||
        !Legacy.PVOpenImageEx || !Legacy.PVSetBkHandle || !Legacy.PVGetDLLVersion || !Legacy.PVSetStretchParameters ||
        !Legacy.PVLoadFromClipboard || !Legacy.PVGetImageInfo || !Legacy.PVSetParam || !Legacy.PVGetHandles2 ||
        !Legacy.PVSaveImage || !Legacy.PVChangeImage || !Legacy.PVIsOutCombSupported || !Legacy.PVReadImageSequence ||
        !Legacy.PVCropImage)
    {
        TRACE_E("PVW32Cnv was not compiled for Salamander or an old version was found; using the own backend");
        FreeLibrary(h);
        memset(&Legacy, 0, sizeof(Legacy));
        return FALSE;
    }
    return TRUE;
}
#endif // PICTVIEW_DLL_IN_SEPARATE_PROCESS

BOOL InitPVBackend(HWND hParentWnd, LPCTSTR pluginDir)
{
    PVW32DLL = PVOwn;
    HasLegacy = FALSE;
    TCHAR path[MAX_PATH];
    if (FileExists(pluginDir, _T("PVW32Cnv.dll"), path, _countof(path)))
    {
#ifndef PICTVIEW_DLL_IN_SEPARATE_PROCESS
        HasLegacy = LoadLegacyDll(path);
#else   // PICTVIEW_DLL_IN_SEPARATE_PROCESS
        // the 32-bit DLL runs in the salpvenv.exe envelope process
        if (FileExists(pluginDir, _T("SalPVEnv.exe"), path, _countof(path)) && InitPVEXEWrapper(hParentWnd, pluginDir))
        {
            Legacy = PVW32DLL; // InitPVEXEWrapper filled PVW32DLL with its stubs
            HasLegacy = TRUE;
        }
#endif  // PICTVIEW_DLL_IN_SEPARATE_PROCESS
    }
    if (HasLegacy)
    {
        PVW32DLL = Dispatcher;
        PVW32DLL.Handle = Legacy.Handle;
        DWORD v = Legacy.PVGetDLLVersion();
        sprintf_s(PVW32DLL.Version, "PVW32Cnv.dll %d.%02d + WIC", (int)(v >> 16), (int)(v & 255));
    }
    else
    {
        PVW32DLL = PVOwn;
        strcpy_s(PVW32DLL.Version, "Windows Imaging Component");
    }
    return TRUE;
}

void ReleasePVBackend()
{
#ifdef PICTVIEW_DLL_IN_SEPARATE_PROCESS
    if (HasLegacy)
        ReleasePVEXEWrapper();
#endif
}
