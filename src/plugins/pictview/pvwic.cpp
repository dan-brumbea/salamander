// SPDX-FileCopyrightText: 2023 Open Salamander Authors
// SPDX-License-Identifier: GPL-2.0-or-later

// Windows Imaging Component part of PictView's own backend: opening, decoding, animated
// GIFs and saving. WIC objects never outlive one call: every call opens the source again,
// so no COM object is kept across calls (and threads) and no file stays open.

#include "precomp.h"

// precomp.h defines these as macros for old SDKs; the typedefs of basetsd.h exist anyway and
// the macros break intsafe.h included by wincodec.h
#undef INT32
#undef UINT32

#include <initguid.h> // defines the WIC GUIDs here, no import library is needed
#include <wincodec.h>
#include <shlwapi.h>

#include "lib/pvw32dll.h"
#include "pictview.h"
#include "pvbackend.h"
#include "pvown.h"

#pragma comment(lib, "shlwapi.lib")

const char* WINAPI GetExtText(int msgID); // pictview.cpp

//****************************************************************************
//
// COM helpers
//

class CComScope
{
    HRESULT Hr;

public:
    CComScope() { Hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED); }
    ~CComScope()
    {
        if (SUCCEEDED(Hr))
            CoUninitialize();
    }
};

template <class T>
class CRef
{
    T* P;

    CRef(const CRef&);
    CRef& operator=(const CRef&);

public:
    CRef() : P(NULL) {}
    ~CRef() { Reset(); }
    void Reset()
    {
        if (P != NULL)
        {
            P->Release();
            P = NULL;
        }
    }
    T** operator&()
    {
        Reset();
        return &P;
    }
    T* operator->() const { return P; }
    operator T*() const { return P; }
    void Attach(T* p)
    {
        Reset();
        P = p;
    }
};

static bool ReadMetaUInt(IWICMetadataQueryReader* q, LPCWSTR name, DWORD* value)
{
    if (q == NULL)
        return false;
    PROPVARIANT v;
    PropVariantInit(&v);
    if (FAILED(q->GetMetadataByName(name, &v)))
        return false;
    bool ok = true;
    switch (v.vt)
    {
    case VT_UI1:
        *value = v.bVal;
        break;
    case VT_UI2:
        *value = v.uiVal;
        break;
    case VT_UI4:
        *value = v.ulVal;
        break;
    case VT_I2:
        *value = (DWORD)v.iVal;
        break;
    case VT_I4:
        *value = (DWORD)v.lVal;
        break;
    case VT_UI8:
        *value = v.uhVal.LowPart;
        break;
    default:
        ok = false;
    }
    PropVariantClear(&v);
    return ok;
}

static bool HasMeta(IWICMetadataQueryReader* q, LPCWSTR name)
{
    if (q == NULL)
        return false;
    PROPVARIANT v;
    PropVariantInit(&v);
    if (FAILED(q->GetMetadataByName(name, &v)))
        return false;
    PropVariantClear(&v);
    return true;
}

// Reads a text item; returns a malloc'ed NUL-terminated ANSI string or NULL
static char* ReadMetaText(IWICMetadataQueryReader* q, LPCWSTR name)
{
    if (q == NULL)
        return NULL;
    PROPVARIANT v;
    PropVariantInit(&v);
    if (FAILED(q->GetMetadataByName(name, &v)))
        return NULL;
    char* text = NULL;
    if (v.vt == VT_LPSTR && v.pszVal != NULL)
        text = _strdup(v.pszVal);
    else if (v.vt == VT_LPWSTR && v.pwszVal != NULL)
    {
        int len = WideCharToMultiByte(CP_ACP, 0, v.pwszVal, -1, NULL, 0, NULL, NULL);
        if (len > 0 && (text = (char*)malloc(len)) != NULL)
            WideCharToMultiByte(CP_ACP, 0, v.pwszVal, -1, text, len, NULL, NULL);
    }
    PropVariantClear(&v);
    if (text != NULL && *text == 0)
    {
        free(text);
        text = NULL;
    }
    return text;
}

static PVCODE MapHResult(HRESULT hr)
{
    switch (hr)
    {
    case E_OUTOFMEMORY:
        return PVC_OOM;
    case WINCODEC_ERR_COMPONENTNOTFOUND:
    case WINCODEC_ERR_UNKNOWNIMAGEFORMAT:
        return PVC_UNKNOWN_FILE_STRUCT;
    case WINCODEC_ERR_UNSUPPORTEDPIXELFORMAT:
    case WINCODEC_ERR_UNSUPPORTEDOPERATION:
        return PVC_UNSUP_COLOR_DEPTH;
    case WINCODEC_ERR_IMAGESIZEOUTOFRANGE:
    case WINCODEC_ERR_VALUEOVERFLOW:
        return PVC_IMAGE_TOO_BIG;
    case HRESULT_FROM_WIN32(ERROR_HANDLE_EOF):
    case WINCODEC_ERR_STREAMREAD:
    case WINCODEC_ERR_STREAMNOTAVAILABLE:
        return PVC_UNEXPECTED_EOF;
    case HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND):
    case HRESULT_FROM_WIN32(ERROR_PATH_NOT_FOUND):
    case HRESULT_FROM_WIN32(ERROR_ACCESS_DENIED):
    case HRESULT_FROM_WIN32(ERROR_SHARING_VIOLATION):
    case STG_E_FILENOTFOUND:
    case STG_E_PATHNOTFOUND:
    case STG_E_ACCESSDENIED:
    case STG_E_SHAREVIOLATION:
        return PVC_CANNOT_OPEN_FILE;
    }
    return PVC_READING_ERROR;
}

//****************************************************************************
//
// Missing codecs
//

static char MissingFormat[32];
static char MissingCodec[64];

static PVCODE MissingCodecError(const char* format, const char* codec)
{
    lstrcpynA(MissingFormat, format, sizeof(MissingFormat));
    lstrcpynA(MissingCodec, codec, sizeof(MissingCodec));
    return PVC_NO_WIC_CODEC;
}

const char* WicMissingCodecText()
{
    static char text[512];
    _snprintf_s(text, _TRUNCATE, LoadStr(IDS_WIC_NO_CODEC), MissingFormat, MissingCodec);
    return text;
}

static const WCHAR* const RawExtensions[] = {
    L"3fr", L"arw", L"cr2", L"cr3", L"crw", L"dcr", L"dng", L"erf", L"iiq", L"k25", L"kdc", L"mef",
    L"mos", L"mrw", L"nef", L"nrw", L"orf", L"pef", L"raf", L"rw2", L"rwl", L"sr2", L"srf", L"srw", L"x3f", NULL};

static bool IsRawExtension(const WCHAR* name)
{
    if (name == NULL)
        return false;
    const WCHAR* slash = wcsrchr(name, L'\\');
    const WCHAR* dot = wcsrchr(name, L'.');
    if (dot == NULL || (slash != NULL && dot < slash))
        return false;
    for (int i = 0; RawExtensions[i] != NULL; i++)
    {
        if (_wcsicmp(dot + 1, RawExtensions[i]) == 0)
            return true;
    }
    return false;
}

enum ESniffed
{
    snNone,
    snWebP,
    snHeif,
    snAvif,
    snJxl,
};

static ESniffed Sniff(const BYTE* h, size_t n)
{
    if (n >= 12 && memcmp(h, "RIFF", 4) == 0 && memcmp(h + 8, "WEBP", 4) == 0)
        return snWebP;
    if (n >= 2 && h[0] == 0xFF && h[1] == 0x0A)
        return snJxl;
    if (n >= 12 && memcmp(h, "\0\0\0\x0CJXL \r\n\x87\n", 12) == 0)
        return snJxl;
    if (n >= 12 && memcmp(h + 4, "ftyp", 4) == 0)
    {
        // major brand and the compatible brands of the 'ftyp' box
        DWORD boxSize = ((DWORD)h[0] << 24) | ((DWORD)h[1] << 16) | ((DWORD)h[2] << 8) | h[3];
        size_t end = min((size_t)boxSize, n);
        bool heif = false;
        for (size_t i = 8; i + 4 <= end; i += 4)
        {
            if (i == 12)
                continue; // minor version
            const BYTE* b = h + i;
            if (memcmp(b, "avif", 4) == 0 || memcmp(b, "avis", 4) == 0)
                return snAvif;
            if (memcmp(b, "heic", 4) == 0 || memcmp(b, "heix", 4) == 0 || memcmp(b, "heim", 4) == 0 ||
                memcmp(b, "heis", 4) == 0 || memcmp(b, "hevc", 4) == 0 || memcmp(b, "hevx", 4) == 0 ||
                memcmp(b, "mif1", 4) == 0 || memcmp(b, "msf1", 4) == 0)
                heif = true;
        }
        if (heif)
            return snHeif;
    }
    return snNone;
}

static ESniffed SniffImage(const CPVImage* img)
{
    if (img->Data != NULL)
        return Sniff(img->Data, img->DataSize);
    BYTE head[64];
    DWORD got = 0;
    HANDLE hFile = CreateFileW(img->FileName, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               NULL, OPEN_EXISTING, 0, NULL);
    if (hFile == INVALID_HANDLE_VALUE)
        return snNone;
    BOOL ok = ReadFile(hFile, head, sizeof(head), &got, NULL);
    CloseHandle(hFile);
    return ok ? Sniff(head, got) : snNone;
}

// The error for an image no installed decoder recognized
static PVCODE NoDecoderError(const CPVImage* img)
{
    switch (SniffImage(img))
    {
    case snWebP:
        return MissingCodecError("WebP", "WebP Image Extensions");
    case snHeif:
        return MissingCodecError("HEIF", "HEIF Image Extensions");
    case snAvif:
        return MissingCodecError("AVIF", "AV1 Video Extension");
    case snJxl:
        return MissingCodecError("JPEG XL", "JPEG XL Image Extension");
    }
    if (img->Kind == pvskWicFile && IsRawExtension(img->FileName))
        return MissingCodecError("camera RAW", "Raw Image Extension");
    return PVC_UNKNOWN_FILE_STRUCT;
}

//****************************************************************************
//
// CWicSession: factory, stream and decoder of one call
//

class CWicSession
{
public:
    CComScope Com;
    CRef<IWICImagingFactory> Factory;
    CRef<IStream> Stream;
    CRef<IWICBitmapDecoder> Decoder;

    HRESULT CreateFactory()
    {
        return CoCreateInstance(CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&Factory));
    }

    HRESULT Open(CPVImage* img)
    {
        HRESULT hr = CreateFactory();
        if (FAILED(hr))
            return hr;
        if (img->Kind == pvskWicFile)
        {
            // unlike IWICStream::InitializeFromFilename this lets other programs write the file
            hr = SHCreateStreamOnFileEx(img->FileName, STGM_READ | STGM_SHARE_DENY_NONE, FILE_ATTRIBUTE_NORMAL,
                                        FALSE, NULL, &Stream);
        }
        else
        {
            CRef<IWICStream> ws;
            hr = Factory->CreateStream(&ws);
            if (SUCCEEDED(hr))
                hr = ws->InitializeFromMemory(img->Data, (DWORD)img->DataSize);
            if (SUCCEEDED(hr))
                hr = ws->QueryInterface(IID_PPV_ARGS(&Stream));
        }
        if (FAILED(hr))
            return hr;
        if (img->Kind == pvskWicFile && IsRawExtension(img->FileName))
        {
            // camera RAW files are TIFF-like; ask for the RAW codec first so that the TIFF
            // decoder does not show the small preview stored in them
            if (SUCCEEDED(Factory->CreateDecoder(GUID_ContainerFormatRaw, NULL, &Decoder)) &&
                FAILED(Decoder->Initialize(Stream, WICDecodeMetadataCacheOnDemand)))
                Decoder.Reset();
            if (Decoder == NULL)
            {
                LARGE_INTEGER zero;
                zero.QuadPart = 0;
                Stream->Seek(zero, STREAM_SEEK_SET, NULL);
            }
        }
        if (Decoder == NULL)
            hr = Factory->CreateDecoderFromStream(Stream, NULL, WICDecodeMetadataCacheOnDemand, &Decoder);
        return hr;
    }
};

//****************************************************************************
//
// Image information
//

static void PixelFormatInfo(IWICImagingFactory* factory, REFWICPixelFormatGUID pf, CPVFrameInfo* f)
{
    struct SKnown
    {
        const GUID* Format;
        DWORD Colors;
        DWORD Model;
    };
    static const SKnown known[] = {
        {&GUID_WICPixelFormatBlackWhite, 2, PVCM_GRAYS},
        {&GUID_WICPixelFormat2bppGray, 16, PVCM_GRAYS},
        {&GUID_WICPixelFormat4bppGray, 16, PVCM_GRAYS},
        {&GUID_WICPixelFormat8bppGray, 256, PVCM_GRAYS},
        {&GUID_WICPixelFormat16bppGray, 256, PVCM_GRAYS},
        {&GUID_WICPixelFormat16bppGrayFixedPoint, 256, PVCM_GRAYS},
        {&GUID_WICPixelFormat16bppGrayHalf, 256, PVCM_GRAYS},
        {&GUID_WICPixelFormat32bppGrayFloat, 256, PVCM_GRAYS},
        {&GUID_WICPixelFormat32bppGrayFixedPoint, 256, PVCM_GRAYS},
        {&GUID_WICPixelFormat1bppIndexed, 2, PVCM_RGB},
        {&GUID_WICPixelFormat2bppIndexed, 16, PVCM_RGB},
        {&GUID_WICPixelFormat4bppIndexed, 16, PVCM_RGB},
        {&GUID_WICPixelFormat8bppIndexed, 256, PVCM_RGB},
        {&GUID_WICPixelFormat16bppBGR555, PV_COLOR_HC15, PVCM_RGB},
        {&GUID_WICPixelFormat16bppBGR565, PV_COLOR_HC16, PVCM_RGB},
        {&GUID_WICPixelFormat32bppCMYK, PV_COLOR_TC24, PVCM_CMYK},
        {&GUID_WICPixelFormat64bppCMYK, PV_COLOR_TC24, PVCM_CMYK},
        {&GUID_WICPixelFormat40bppCMYKAlpha, PV_COLOR_TC32, PVCM_CMYK},
        {&GUID_WICPixelFormat80bppCMYKAlpha, PV_COLOR_TC32, PVCM_CMYK},
    };
    f->Colors = PV_COLOR_TC24;
    f->ColorModel = PVCM_RGB;
    f->BitDepth = 24;
    bool knownFormat = false;
    for (int i = 0; i < _countof(known); i++)
    {
        if (IsEqualGUID(pf, *known[i].Format))
        {
            f->Colors = known[i].Colors;
            f->ColorModel = known[i].Model;
            knownFormat = true;
            break;
        }
    }
    CRef<IWICComponentInfo> ci;
    if (SUCCEEDED(factory->CreateComponentInfo(pf, &ci)))
    {
        CRef<IWICPixelFormatInfo> pfi;
        UINT bpp;
        if (SUCCEEDED(ci->QueryInterface(IID_PPV_ARGS(&pfi))) && SUCCEEDED(pfi->GetBitsPerPixel(&bpp)))
            f->BitDepth = bpp;
        CRef<IWICPixelFormatInfo2> pfi2;
        BOOL transparency;
        if (!knownFormat && SUCCEEDED(ci->QueryInterface(IID_PPV_ARGS(&pfi2))) &&
            SUCCEEDED(pfi2->SupportsTransparency(&transparency)) && transparency)
            f->Colors = PV_COLOR_TC32;
    }
}

static DWORD TiffCompression(IWICMetadataQueryReader* q)
{
    DWORD c;
    if (!ReadMetaUInt(q, L"/ifd/{ushort=259}", &c))
        return PVCS_COMPRESSED;
    switch (c)
    {
    case 1:
        return PVCS_NO_COMPRESSION;
    case 2:
        return PVCS_HUFFMAN;
    case 3:
        return PVCS_CCITT_3;
    case 4:
        return PVCS_CCITT_4;
    case 5:
        return PVCS_LZW;
    case 6:
    case 7:
        return PVCS_JPEG_HUFFMAN;
    case 8:
    case 32946:
        return PVCS_DEFLATE;
    case 32773:
        return PVCS_PACKBITS;
    }
    return PVCS_COMPRESSED;
}

static int ReadOrientation(IWICMetadataQueryReader* q)
{
    static const LPCWSTR names[] = {L"System.Photo.Orientation", L"/app1/ifd/{ushort=274}", L"/ifd/{ushort=274}"};
    for (int i = 0; i < _countof(names); i++)
    {
        DWORD o;
        if (ReadMetaUInt(q, names[i], &o) && o >= 1 && o <= 8)
            return (int)o;
    }
    return 1;
}

static void SetFormatFromContainer(CPVImage* img, IWICBitmapDecoder* decoder)
{
    const GUID& c = img->Container;
    if (IsEqualGUID(c, GUID_ContainerFormatBmp))
        img->SetFormat(PVF_BMP, "Windows Bitmap");
    else if (IsEqualGUID(c, GUID_ContainerFormatPng))
        img->SetFormat(PVF_PNG, "PNG");
    else if (IsEqualGUID(c, GUID_ContainerFormatJpeg))
        img->SetFormat(PVF_JPG, "JPEG");
    else if (IsEqualGUID(c, GUID_ContainerFormatGif))
        img->SetFormat(PVF_GIF, "GIF");
    else if (IsEqualGUID(c, GUID_ContainerFormatTiff))
        img->SetFormat(PVF_TIFF, "TIFF");
    else if (IsEqualGUID(c, GUID_ContainerFormatIco))
        img->SetFormat(PVF_ICO, "Windows Icon");
    else if (IsEqualGUID(c, GUID_ContainerFormatWmp))
        img->SetFormat(PVF_JXR, "JPEG XR");
    else if (IsEqualGUID(c, GUID_ContainerFormatDds))
        img->SetFormat(PVF_DDS, "DirectDraw Surface");
    else if (IsEqualGUID(c, GUID_ContainerFormatWebp))
        img->SetFormat(PVF_WEBP, "WebP");
    else if (IsEqualGUID(c, GUID_ContainerFormatJpegXL))
        img->SetFormat(PVF_JXL, "JPEG XL");
    else if (IsEqualGUID(c, GUID_ContainerFormatHeif))
    {
        if (SniffImage(img) == snAvif)
            img->SetFormat(PVF_AVIF, "AVIF");
        else
            img->SetFormat(PVF_HEIF, "HEIF");
    }
    else if (IsEqualGUID(c, GUID_ContainerFormatRaw))
        img->SetFormat(PVF_CAMERA_RAW, "Camera RAW");
    else if (IsEqualGUID(c, GUID_ContainerFormatAdng))
        img->SetFormat(PVF_CAMERA_RAW, "DNG");
    else
    {
        // a third-party codec: use its name
        char name[PV_MAX_INFO_LEN] = "";
        CRef<IWICBitmapDecoderInfo> info;
        WCHAR wname[64];
        UINT len = 0;
        if (SUCCEEDED(decoder->GetDecoderInfo(&info)) &&
            SUCCEEDED(info->GetFriendlyName(_countof(wname), wname, &len)))
        {
            WCHAR* suffix = wcsstr(wname, L" Decoder");
            if (suffix != NULL)
                *suffix = 0;
            WideCharToMultiByte(CP_ACP, 0, wname, -1, name, sizeof(name), NULL, NULL);
            name[sizeof(name) - 1] = 0;
        }
        img->SetFormat(PVF_WIC_OTHER, name[0] != 0 ? name : "WIC");
    }
}

static DWORD FormatCompression(CPVImage* img, IWICMetadataQueryReader* q)
{
    switch (img->Format)
    {
    case PVF_JPG:
        return PVCS_JPEG_HUFFMAN;
    case PVF_PNG:
        return PVCS_DEFLATE;
    case PVF_GIF:
        return PVCS_LZW;
    case PVF_BMP:
    case PVF_ICO:
    case PVF_CUR:
        return PVCS_NO_COMPRESSION;
    case PVF_TIFF:
        return TiffCompression(q);
    }
    return PVCS_COMPRESSED;
}

static PVCODE LoadFrameInfo(CWicSession& s, CPVImage* img, int index, bool wantThumbnail)
{
    CRef<IWICBitmapFrameDecode> frame;
    HRESULT hr = s.Decoder->GetFrame((UINT)index, &frame);
    if (FAILED(hr))
        return MapHResult(hr);
    CPVFrameInfo f;
    memset(&f, 0, sizeof(f));
    UINT w, h;
    hr = frame->GetSize(&w, &h);
    if (FAILED(hr))
        return MapHResult(hr);
    WICPixelFormatGUID pf;
    if (SUCCEEDED(frame->GetPixelFormat(&pf)))
        PixelFormatInfo(s.Factory, pf, &f);
    double dx, dy;
    if (SUCCEEDED(frame->GetResolution(&dx, &dy)) && dx > 0 && dy > 0 && dx < 100000 && dy < 100000)
    {
        f.HorDPI = (DWORD)(dx + 0.5);
        f.VerDPI = (DWORD)(dy + 0.5);
    }
    CRef<IWICMetadataQueryReader> q;
    frame->GetMetadataQueryReader(&q);
    f.Compression = FormatCompression(img, q);
    int orientation = ReadOrientation(q);

    if (wantThumbnail && index == 0)
    {
        CRef<IWICBitmapSource> thumb;
        UINT tw, th;
        if (SUCCEEDED(frame->GetThumbnail(&thumb)) && SUCCEEDED(thumb->GetSize(&tw, &th)) && tw >= 32 && th >= 32)
        {
            f.UseThumbnail = true;
            w = tw;
            h = th;
            img->Flags |= PVFF_THUMBNAIL;
        }
    }
    if (img->Format == PVF_JPG)
    {
        if (HasMeta(q, L"/app1/ifd"))
        {
            img->Flags |= PVFF_EXIF;
            PVSetInfoText(img->Info2, GetExtText(418)); // "Contains EXIF info"
        }
        // PictView rotates JPEG images by their EXIF orientation itself (and only
        // embedded thumbnails are expected to come rotated)
        if (!f.UseThumbnail)
            orientation = 1;
    }
    f.Orientation = orientation;
    if (orientation >= 5)
    {
        UINT t = w;
        w = h;
        h = t;
        DWORD d = f.HorDPI;
        f.HorDPI = f.VerDPI;
        f.VerDPI = d;
    }
    if (!PVDimensionsOK(w, h))
        return PVC_IMAGE_TOO_BIG;
    f.Width = w;
    f.Height = h;
    f.Loaded = true;
    img->Frames[index] = f;

    if (index == 0 && img->Comment == NULL)
    {
        static const LPCWSTR names[] = {L"/com/TextEntry", L"/commentext/TextEntry", L"/tEXt/{str=Comment}",
                                        L"/iTXt/TextEntry", L"/ifd/{ushort=270}"};
        for (int i = 0; i < _countof(names) && img->Comment == NULL; i++)
            img->Comment = ReadMetaText(q, names[i]);
        if (img->Comment != NULL)
            img->CommentSize = (DWORD)strlen(img->Comment);
    }
    return PVC_OK;
}

PVCODE WicOpen(CPVImage* img, bool wantThumbnail)
{
    CWicSession s;
    HRESULT hr = s.Open(img);
    if (FAILED(hr))
    {
        if (hr == WINCODEC_ERR_COMPONENTNOTFOUND || hr == WINCODEC_ERR_UNKNOWNIMAGEFORMAT || hr == WINCODEC_ERR_BADHEADER)
            return NoDecoderError(img);
        return MapHResult(hr);
    }
    UINT count = 0;
    if (FAILED(s.Decoder->GetContainerFormat(&img->Container)) || FAILED(s.Decoder->GetFrameCount(&count)) || count == 0)
        return PVC_UNKNOWN_FILE_STRUCT;
    SetFormatFromContainer(img, s.Decoder);
    CPVFrameInfo empty;
    memset(&empty, 0, sizeof(empty));
    img->Frames.assign(count, empty);

    if (img->Format == PVF_GIF)
    {
        CRef<IWICMetadataQueryReader> q;
        DWORD sw, sh;
        if (SUCCEEDED(s.Decoder->GetMetadataQueryReader(&q)) &&
            ReadMetaUInt(q, L"/logscrdesc/Width", &sw) && ReadMetaUInt(q, L"/logscrdesc/Height", &sh) && PVDimensionsOK(sw, sh))
        {
            img->FSI.cbSize = sizeof(img->FSI);
            img->FSI.GIF.ScreenWidth = sw;
            img->FSI.GIF.ScreenHeight = sh;
            img->HasFSI = true;
            if (count > 1)
                img->Flags |= PVFF_IMAGESEQUENCE;
        }
    }
    else if (img->Format == PVF_WEBP && count > 1)
        img->Flags |= PVFF_IMAGESEQUENCE; // an animation: WIC returns its frames composed
    PVCODE code = LoadFrameInfo(s, img, 0, wantThumbnail);
    if (code == PVC_OK && (img->Flags & PVFF_IMAGESEQUENCE) && img->HasFSI)
    {
        // the animation is shown on the GIF's logical screen
        img->Frames[0].Width = img->FSI.GIF.ScreenWidth;
        img->Frames[0].Height = img->FSI.GIF.ScreenHeight;
    }
    return code;
}

PVCODE WicLoadFrameInfo(CPVImage* img, int index)
{
    CWicSession s;
    HRESULT hr = s.Open(img);
    if (FAILED(hr))
        return MapHResult(hr);
    return LoadFrameInfo(s, img, index, false);
}

//****************************************************************************
//
// Decoding
//

// Copies a 32-bit BGRA source into 'out' in bands, calling 'progress'
static PVCODE CopyPixels(IWICBitmapSource* src, CPVPixels* out, TProgressProc progress, void* app)
{
    UINT w, h;
    HRESULT hr = src->GetSize(&w, &h);
    if (FAILED(hr))
        return MapHResult(hr);
    if (!PVDimensionsOK(w, h))
        return PVC_IMAGE_TOO_BIG;
    if (!PVAllocPixels(out, w, h))
        return PVC_OOM;
    UINT stride = w * 4;
    UINT band = max(1u, min(h, (UINT)((4u << 20) / stride)));
    for (UINT y = 0; y < h; y += band)
    {
        UINT rows = min(band, h - y);
        WICRect r = {0, (INT)y, (INT)w, (INT)rows};
        hr = src->CopyPixels(&r, stride, stride * rows, out->Bits + (size_t)y * stride);
        if (FAILED(hr))
        {
            PVFreePixels(out);
            return MapHResult(hr);
        }
        if (PVProgress(progress, app, y + rows, h))
        {
            // keep what was read, the rest is transparent
            memset(out->Bits + (size_t)(y + rows) * stride, 0, (size_t)(h - y - rows) * stride);
            return PVC_CANCELED;
        }
    }
    return PVC_OK;
}

PVCODE WicDecode(CPVImage* img, int index, DWORD fitW, DWORD fitH, TProgressProc progress, void* app, CPVPixels* out)
{
    memset(out, 0, sizeof(*out));
    CWicSession s;
    HRESULT hr = s.Open(img);
    if (FAILED(hr))
        return MapHResult(hr);
    if (index < 0 || index >= (int)img->Frames.size())
        return PVC_NO_MORE_IMAGES;
    if (!img->Frames[index].Loaded)
    {
        PVCODE code = LoadFrameInfo(s, img, index, false);
        if (code != PVC_OK)
            return code;
    }
    const CPVFrameInfo& f = img->Frames[index];

    CRef<IWICBitmapFrameDecode> frame;
    hr = s.Decoder->GetFrame((UINT)index, &frame);
    if (FAILED(hr))
        return MapHResult(hr);
    CRef<IWICBitmapSource> source;
    if (!f.UseThumbnail || FAILED(frame->GetThumbnail(&source)))
    {
        frame->AddRef();
        source.Attach(frame);
    }

    CRef<IWICBitmapScaler> scaler;
    if (fitW != 0 && fitH != 0)
    {
        UINT w, h;
        if (f.Orientation >= 5)
        {
            DWORD t = fitW;
            fitW = fitH;
            fitH = t;
        }
        if (SUCCEEDED(source->GetSize(&w, &h)) && w > fitW && h > fitH)
        {
            // the largest downscale keeping both sides at least the fit size
            double scale = max((double)fitW / w, (double)fitH / h);
            UINT sw = max(1u, (UINT)(w * scale + 0.5));
            UINT sh = max(1u, (UINT)(h * scale + 0.5));
            if (SUCCEEDED(s.Factory->CreateBitmapScaler(&scaler)) &&
                SUCCEEDED(scaler->Initialize(source, sw, sh, WICBitmapInterpolationModeFant)))
            {
                scaler->AddRef();
                source.Attach(scaler);
            }
        }
    }

    CRef<IWICFormatConverter> conv;
    hr = s.Factory->CreateFormatConverter(&conv);
    if (SUCCEEDED(hr))
        hr = conv->Initialize(source, GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, NULL, 0.0, WICBitmapPaletteTypeCustom);
    PVCODE code = SUCCEEDED(hr) ? CopyPixels(conv, out, progress, app) : MapHResult(hr);
    if (code != PVC_OK && code != PVC_CANCELED)
    {
        // HEIF and AVIF images are decoded by video codecs installed separately
        if (img->Format == PVF_HEIF && code != PVC_OOM)
            return MissingCodecError("HEIF", "HEVC Video Extensions");
        if (img->Format == PVF_AVIF && code != PVC_OOM)
            return MissingCodecError("AVIF", "AV1 Video Extension");
        return code;
    }
    if (!PVApplyOrientation(out, f.Orientation))
    {
        PVFreePixels(out);
        return PVC_OOM;
    }
    return code;
}

//****************************************************************************
//
// Animated GIF
//

#ifdef _WIN64
#define PVOWN_MAX_SEQUENCE_BYTES ((unsigned __int64)1 << 30)
#else
#define PVOWN_MAX_SEQUENCE_BYTES ((unsigned __int64)256 << 20)
#endif
#define PVOWN_MAX_SEQUENCE_FRAMES 1000 // each frame is a GDI object

PVCODE WicReadSequence(CPVImage* img, LPPVImageSequence* seq)
{
    *seq = NULL;
    // GIF frames are painted onto the logical screen here; WebP frames come composed
    bool gif = img->Format == PVF_GIF;
    if (gif ? !img->HasFSI : img->Frames.empty())
        return PVC_INCORRECT_PARAMETER;
    CWicSession s;
    HRESULT hr = s.Open(img);
    if (FAILED(hr))
        return MapHResult(hr);
    UINT count = 0;
    s.Decoder->GetFrameCount(&count);
    DWORD sw = gif ? img->FSI.GIF.ScreenWidth : img->Frames[0].Width;
    DWORD sh = gif ? img->FSI.GIF.ScreenHeight : img->Frames[0].Height;
    size_t frameBytes = (size_t)sw * sh * 4;

    CPVPixels canvas, saved;
    memset(&saved, 0, sizeof(saved));
    if (!PVAllocPixels(&canvas, sw, sh))
        return PVC_OOM;
    memset(canvas.Bits, 0, frameBytes);

    BITMAPINFO bi;
    memset(&bi, 0, sizeof(bi));
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = (LONG)sw;
    bi.bmiHeader.biHeight = -(LONG)sh;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;

    LPPVImageSequence head = NULL;
    LPPVImageSequence* tail = &head;
    unsigned __int64 total = 0;
    PVCODE code = PVC_OK;
    for (UINT i = 0; i < count && i < PVOWN_MAX_SEQUENCE_FRAMES; i++)
    {
        if (total + frameBytes > PVOWN_MAX_SEQUENCE_BYTES)
            break; // too big: show the frames read so far
        CRef<IWICBitmapFrameDecode> frame;
        CRef<IWICMetadataQueryReader> q;
        CRef<IWICFormatConverter> conv;
        CPVPixels part;
        memset(&part, 0, sizeof(part));
        DWORD left = 0, top = 0, delay = 0, disposal = 0;
        hr = s.Decoder->GetFrame(i, &frame);
        if (SUCCEEDED(hr))
        {
            if (SUCCEEDED(frame->GetMetadataQueryReader(&q)))
            {
                ReadMetaUInt(q, L"/imgdesc/Left", &left);
                ReadMetaUInt(q, L"/imgdesc/Top", &top);
                ReadMetaUInt(q, L"/grctlext/Delay", &delay);
                ReadMetaUInt(q, L"/grctlext/Disposal", &disposal);
                if (!gif && ReadMetaUInt(q, L"/ANMF/FrameDuration", &delay)) // milliseconds
                    delay = (delay + 9) / 10;
            }
            hr = s.Factory->CreateFormatConverter(&conv);
        }
        if (SUCCEEDED(hr))
            hr = conv->Initialize(frame, GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, NULL, 0.0, WICBitmapPaletteTypeCustom);
        code = SUCCEEDED(hr) ? CopyPixels(conv, &part, NULL, NULL) : MapHResult(hr);
        if (code != PVC_OK)
            break;

        if (!gif)
        {
            // a composed frame replaces the previous one, transparent areas included
            memset(canvas.Bits, 0, frameBytes);
            left = top = 0;
            disposal = 0;
        }
        if (disposal == 3 && saved.Bits == NULL && !PVAllocPixels(&saved, sw, sh))
            disposal = 2; // out of memory: restore to background instead
        if (disposal == 3)
            memcpy(saved.Bits, canvas.Bits, frameBytes);

        // paint the frame onto the logical screen; GIF transparency is all or nothing (a
        // cleared WebP canvas takes every pixel but the fully transparent ones, which stay 0)
        DWORD x0 = min(left, sw), y0 = min(top, sh);
        DWORD x1 = (DWORD)min((unsigned __int64)left + part.Width, (unsigned __int64)sw);
        DWORD y1 = (DWORD)min((unsigned __int64)top + part.Height, (unsigned __int64)sh);
        for (DWORD y = y0; y < y1; y++)
        {
            const DWORD* s1 = (const DWORD*)(part.Bits + ((size_t)(y - top) * part.Width + (x0 - left)) * 4);
            DWORD* d = (DWORD*)(canvas.Bits + ((size_t)y * sw + x0) * 4);
            for (DWORD x = x0; x < x1; x++, s1++, d++)
            {
                if ((*s1 >> 24) != 0)
                    *d = *s1;
            }
        }
        PVFreePixels(&part);

        void* bits = NULL;
        HBITMAP hBmp = CreateDIBSection(NULL, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
        LPPVImageSequence node = hBmp != NULL ? (LPPVImageSequence)calloc(1, sizeof(PVImageSequence)) : NULL;
        if (node == NULL)
        {
            if (hBmp != NULL)
                DeleteObject(hBmp);
            if (head == NULL)
                code = PVC_OOM;
            break;
        }
        memcpy(bits, canvas.Bits, frameBytes);
        node->ImgHandle = hBmp;
        node->Rect.right = (LONG)sw;
        node->Rect.bottom = (LONG)sh;
        // GIF delays are in 1/100 s; browsers show "as fast as possible" as 0.1 s
        node->Delay = delay <= 1 ? 100 : delay * 10;
        node->DisposalMethod = PVDM_UNMODIFIED; // frames are already composed
        *tail = node;
        tail = &node->pNext;
        total += frameBytes;

        if (disposal == 2)
        {
            for (DWORD y = y0; y < y1; y++)
                memset(canvas.Bits + ((size_t)y * sw + x0) * 4, 0, (size_t)(x1 - x0) * 4);
        }
        else if (disposal == 3)
            memcpy(canvas.Bits, saved.Bits, frameBytes);
    }
    PVFreePixels(&canvas);
    PVFreePixels(&saved);
    if (head == NULL)
        return code != PVC_OK ? code : PVC_UNKNOWN_FILE_STRUCT;
    *seq = head;
    return PVC_OK;
}

//****************************************************************************
//
// Saving
//

static bool IsIn(DWORD v, const DWORD* list, int count)
{
    for (int i = 0; i < count; i++)
    {
        if (list[i] == v)
            return true;
    }
    return false;
}

BOOL WicCanSave(DWORD format, DWORD compression, DWORD colors, DWORD colorModel)
{
    static const DWORD palette[] = {2, 16, 256};
    static const DWORD common[] = {2, 16, 256, PV_COLOR_TC24, PV_COLOR_TC32};
    static const DWORD bmp[] = {2, 16, 256, PV_COLOR_HC15, PV_COLOR_HC16, PV_COLOR_TC24, PV_COLOR_TC32};
    switch (format)
    {
    case PVF_BMP:
        return (compression == PVCS_DEFAULT || compression == PVCS_NO_COMPRESSION) && IsIn(colors, bmp, _countof(bmp));
    case PVF_PNG:
        return (compression == PVCS_DEFAULT || compression == PVCS_DEFLATE) && IsIn(colors, common, _countof(common));
    case PVF_JPG:
        return (compression == PVCS_DEFAULT || compression == PVCS_JPEG_HUFFMAN) &&
               (colors == PV_COLOR_TC24 || (colors == 256 && colorModel == PVCM_GRAYS));
    case PVF_GIF:
        return (compression == PVCS_DEFAULT || compression == PVCS_LZW) && IsIn(colors, palette, _countof(palette));
    case PVF_TIFF:
        if (compression == PVCS_CCITT_3 || compression == PVCS_CCITT_4)
            return colors == 2;
        return (compression == PVCS_DEFAULT || compression == PVCS_NO_COMPRESSION || compression == PVCS_LZW ||
                compression == PVCS_DEFLATE || compression == PVCS_PACKBITS) &&
               IsIn(colors, common, _countof(common));
    }
    return FALSE;
}

static void WriteOption(IPropertyBag2* props, LPCWSTR name, VARTYPE vt, VARIANT& value)
{
    PROPBAG2 opt;
    memset(&opt, 0, sizeof(opt));
    opt.pstrName = (LPOLESTR)name;
    value.vt = vt;
    props->Write(1, &opt, &value); // unknown options are ignored
}

static void WriteComment(IWICBitmapFrameEncode* fe, DWORD format, const PVSaveImageInfo* sii)
{
    if (sii->Comment == NULL || sii->CommentSize == 0)
        return;
    LPCWSTR path;
    switch (format)
    {
    case PVF_JPG:
        path = L"/com/TextEntry";
        break;
    case PVF_PNG:
        path = L"/tEXt/{str=Comment}";
        break;
    case PVF_GIF:
        path = L"/commentext/TextEntry";
        break;
    case PVF_TIFF:
        path = L"/ifd/{ushort=270}";
        break;
    default:
        return;
    }
    CRef<IWICMetadataQueryWriter> qw;
    if (FAILED(fe->GetMetadataQueryWriter(&qw)))
        return;
    char* text = (char*)malloc((size_t)sii->CommentSize + 1);
    if (text == NULL)
        return;
    memcpy(text, sii->Comment, sii->CommentSize);
    text[sii->CommentSize] = 0;
    PROPVARIANT v;
    PropVariantInit(&v);
    v.vt = VT_LPSTR;
    v.pszVal = text;
    qw->SetMetadataByName(path, &v);
    free(text);
}

PVCODE WicSave(const CPVPixels* pix, const char* fileName, const PVSaveImageInfo* sii, void* app)
{
    const GUID* container;
    switch (sii->Format)
    {
    case PVF_BMP:
        container = &GUID_ContainerFormatBmp;
        break;
    case PVF_PNG:
        container = &GUID_ContainerFormatPng;
        break;
    case PVF_JPG:
        container = &GUID_ContainerFormatJpeg;
        break;
    case PVF_GIF:
        container = &GUID_ContainerFormatGif;
        break;
    case PVF_TIFF:
        container = &GUID_ContainerFormatTiff;
        break;
    default:
        return PVC_UNSUP_OUT_PARAMS;
    }
    bool userOutput = (sii->Flags & PVSF_USERDEFINED_OUTPUT) != 0;
    CWicSession s;
    HRESULT hr = s.CreateFactory();
    if (FAILED(hr))
        return MapHResult(hr);

    WCHAR* wname = NULL;
    CRef<IStream> stream;
    if (userOutput)
        hr = CreateStreamOnHGlobal(NULL, TRUE, &stream);
    else
    {
        wname = PVDupWide(fileName);
        if (wname == NULL)
            return PVC_OOM;
        CRef<IWICStream> ws;
        hr = s.Factory->CreateStream(&ws);
        if (SUCCEEDED(hr))
            hr = ws->InitializeFromFilename(wname, GENERIC_WRITE);
        if (SUCCEEDED(hr))
            hr = ws->QueryInterface(IID_PPV_ARGS(&stream));
        if (FAILED(hr))
        {
            free(wname);
            return PVC_ERROR_CREATING_FILE;
        }
    }

    // target pixel format and palette
    DWORD colors = sii->Colors;
    bool gray = sii->ColorModel == PVCM_GRAYS && colors == 256;
    WICPixelFormatGUID pf = GUID_WICPixelFormat24bppBGR;
    UINT paletteColors = 0; // 0 = no palette
    WICBitmapPaletteType fixedPalette = WICBitmapPaletteTypeCustom;
    if (colors == PV_COLOR_TC32)
        pf = GUID_WICPixelFormat32bppBGRA;
    else if (colors == PV_COLOR_HC15)
        pf = GUID_WICPixelFormat16bppBGR555;
    else if (colors == PV_COLOR_HC16)
        pf = GUID_WICPixelFormat16bppBGR565;
    else if (gray && sii->Format != PVF_BMP && sii->Format != PVF_GIF)
        pf = GUID_WICPixelFormat8bppGray;
    else if (colors == 2 && sii->Format == PVF_TIFF)
    {
        pf = GUID_WICPixelFormatBlackWhite; // required by the CCITT compressions
        fixedPalette = WICBitmapPaletteTypeFixedBW;
    }
    else if (colors <= 256)
    {
        paletteColors = colors;
        if (sii->Format == PVF_GIF)
            pf = GUID_WICPixelFormat8bppIndexed; // the only format the GIF encoder takes
        else
            pf = colors == 2 ? GUID_WICPixelFormat1bppIndexed : colors == 16 ? GUID_WICPixelFormat4bppIndexed
                                                                             : GUID_WICPixelFormat8bppIndexed;
        if (gray)
            fixedPalette = WICBitmapPaletteTypeFixedGray256;
        else if (colors == 2)
            fixedPalette = WICBitmapPaletteTypeFixedBW;
    }

    CRef<IWICBitmapEncoder> enc;
    CRef<IWICBitmapFrameEncode> fe;
    CRef<IPropertyBag2> props;
    CRef<IWICBitmap> bmp;
    CRef<IWICPalette> palette;
    CRef<IWICFormatConverter> conv;
    if (SUCCEEDED(hr))
        hr = s.Factory->CreateEncoder(*container, NULL, &enc);
    if (SUCCEEDED(hr))
        hr = enc->Initialize(stream, WICBitmapEncoderNoCache);
    if (SUCCEEDED(hr))
        hr = enc->CreateNewFrame(&fe, &props);
    if (SUCCEEDED(hr) && props != NULL)
    {
        VARIANT v;
        VariantInit(&v);
        if (sii->Format == PVF_JPG)
        {
            DWORD q = sii->Misc.JPEG.Quality;
            v.fltVal = (q == 0 || q > 100 ? 75 : q) / 100.0f;
            WriteOption(props, L"ImageQuality", VT_R4, v);
            // PVW32Cnv.dll: 0 = chroma subsampled 2x1, otherwise not subsampled
            v.bVal = (BYTE)(sii->Misc.JPEG.SubSampling == 0 ? WICJpegYCrCbSubsampling422 : WICJpegYCrCbSubsampling444);
            WriteOption(props, L"JpegYCrCbSubsampling", VT_UI1, v);
        }
        else if (sii->Format == PVF_TIFF)
        {
            BYTE method = WICTiffCompressionDontCare;
            switch (sii->Compression)
            {
            case PVCS_NO_COMPRESSION:
                method = WICTiffCompressionNone;
                break;
            case PVCS_LZW:
                method = WICTiffCompressionLZW;
                break;
            case PVCS_DEFLATE:
                method = WICTiffCompressionZIP;
                break;
            case PVCS_PACKBITS:
                method = WICTiffCompressionRLE;
                break;
            case PVCS_CCITT_3:
                method = WICTiffCompressionCCITT3;
                break;
            case PVCS_CCITT_4:
                method = WICTiffCompressionCCITT4;
                break;
            }
            v.bVal = method;
            WriteOption(props, L"TiffCompressionMethod", VT_UI1, v);
        }
        else if (sii->Format == PVF_BMP && colors == PV_COLOR_TC32)
        {
            v.boolVal = VARIANT_TRUE;
            WriteOption(props, L"EnableV5Header32bppBGRA", VT_BOOL, v);
        }
    }
    if (SUCCEEDED(hr))
        hr = fe->Initialize(props);
    if (SUCCEEDED(hr))
        hr = fe->SetSize(pix->Width, pix->Height);
    if (SUCCEEDED(hr))
    {
        double dx = sii->HorDPI != 0 ? sii->HorDPI : 96.0, dy = sii->VerDPI != 0 ? sii->VerDPI : 96.0;
        fe->SetResolution(dx, dy);
    }
    if (SUCCEEDED(hr))
    {
        WICPixelFormatGUID wanted = pf;
        hr = fe->SetPixelFormat(&pf); // the encoder may pick the closest format it supports
        if (SUCCEEDED(hr) && !IsEqualGUID(wanted, pf))
        {
            paletteColors = 0;
            if (IsEqualGUID(pf, GUID_WICPixelFormat8bppIndexed) || IsEqualGUID(pf, GUID_WICPixelFormat4bppIndexed) ||
                IsEqualGUID(pf, GUID_WICPixelFormat1bppIndexed))
                paletteColors = min(colors, 256u);
        }
    }
    if (SUCCEEDED(hr))
        hr = s.Factory->CreateBitmapFromMemory(pix->Width, pix->Height, GUID_WICPixelFormat32bppBGRA, pix->Width * 4,
                                               pix->Width * pix->Height * 4, pix->Bits, &bmp);
    if (SUCCEEDED(hr) && (paletteColors != 0 || fixedPalette != WICBitmapPaletteTypeCustom))
    {
        hr = s.Factory->CreatePalette(&palette);
        if (SUCCEEDED(hr))
        {
            if (fixedPalette != WICBitmapPaletteTypeCustom)
                hr = palette->InitializePredefined(fixedPalette, FALSE);
            else
                hr = palette->InitializeFromBitmap(bmp, max(paletteColors, 2u), pix->HasAlpha ? TRUE : FALSE);
        }
        if (SUCCEEDED(hr) && paletteColors != 0)
            hr = fe->SetPalette(palette);
    }
    if (SUCCEEDED(hr))
        hr = s.Factory->CreateFormatConverter(&conv);
    if (SUCCEEDED(hr))
        hr = conv->Initialize(bmp, pf, palette != NULL ? WICBitmapDitherTypeErrorDiffusion : WICBitmapDitherTypeNone,
                              palette, 50.0, palette != NULL ? fixedPalette : WICBitmapPaletteTypeCustom);
    if (SUCCEEDED(hr))
        WriteComment(fe, sii->Format, sii);
    if (SUCCEEDED(hr))
        hr = fe->WriteSource(conv, NULL);
    if (SUCCEEDED(hr))
        hr = fe->Commit();
    if (SUCCEEDED(hr))
        hr = enc->Commit();

    PVCODE code = SUCCEEDED(hr) ? PVC_OK : (hr == E_OUTOFMEMORY ? PVC_OOM : PVC_WRITING_ERROR);
    if (code == PVC_OK && userOutput)
    {
        HGLOBAL hg = NULL;
        STATSTG st;
        if (FAILED(GetHGlobalFromStream(stream, &hg)) || FAILED(stream->Stat(&st, STATFLAG_NONAME)) ||
            st.cbSize.QuadPart > 0xFFFFFFFF)
            code = PVC_WRITING_ERROR;
        else
        {
            DWORD size = (DWORD)st.cbSize.QuadPart;
            void* p = GlobalLock(hg);
            if (p == NULL || sii->WriteFunc(app, p, size) != size)
                code = PVC_WRITING_ERROR;
            if (p != NULL)
                GlobalUnlock(hg);
        }
    }
    // release the file before deleting it
    conv.Reset();
    palette.Reset();
    bmp.Reset();
    props.Reset();
    fe.Reset();
    enc.Reset();
    stream.Reset();
    if (code != PVC_OK && wname != NULL)
        DeleteFileW(wname);
    free(wname);
    return code;
}
