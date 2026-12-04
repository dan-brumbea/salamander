// SPDX-FileCopyrightText: 2023 Open Salamander Authors
// SPDX-License-Identifier: GPL-2.0-or-later

// PictView's own decoding backend: implements the PVW32Cnv.dll interface (CPVW32DLL) on top
// of the Windows Imaging Component (pvwic.cpp) and built-in decoders (pvdecoders.cpp,
// pvsvg.cpp). See pvbackend.h.

#include "precomp.h"

#include "lib/pvw32dll.h"
#include "pictview.h"
#include "pvbackend.h"
#include "pvown.h"

const char* WINAPI GetExtText(int msgID); // pictview.cpp

//****************************************************************************
//
// Handle registry
//

static SRWLOCK RegistryLock = SRWLOCK_INIT;
static std::vector<CPVImage*> Registry;

static BOOL RegisterImage(CPVImage* img)
{
    AcquireSRWLockExclusive(&RegistryLock);
    BOOL ok = TRUE;
    try
    {
        Registry.push_back(img);
    }
    catch (...)
    {
        ok = FALSE;
    }
    ReleaseSRWLockExclusive(&RegistryLock);
    return ok;
}

static void UnregisterImage(CPVImage* img)
{
    AcquireSRWLockExclusive(&RegistryLock);
    std::vector<CPVImage*>::iterator it = std::find(Registry.begin(), Registry.end(), img);
    if (it != Registry.end())
        Registry.erase(it);
    ReleaseSRWLockExclusive(&RegistryLock);
}

BOOL PVOwnIsHandle(LPPVHandle h)
{
    if (h == NULL)
        return FALSE;
    AcquireSRWLockShared(&RegistryLock);
    BOOL found = std::find(Registry.begin(), Registry.end(), (CPVImage*)h) != Registry.end();
    ReleaseSRWLockShared(&RegistryLock);
    return found;
}

static CPVImage* GetImage(LPPVHandle h)
{
    CPVImage* img = (CPVImage*)h;
    return (img != NULL && img->Magic == PVOWN_MAGIC) ? img : NULL;
}

//****************************************************************************
//
// CPVImage
//

CPVImage::CPVImage()
{
    Magic = PVOWN_MAGIC;
    Kind = pvskWicFile;
    OwnCodec = pvocNone;
    FileName = NULL;
    Data = NULL;
    DataSize = 0;
    FileSize = 0;
    Format = PVF_WIC_OTHER;
    FormatName[0] = 0;
    Info2[0] = 0;
    Flags = 0;
    memset(&Container, 0, sizeof(Container));
    memset(&FSI, 0, sizeof(FSI));
    HasFSI = false;
    Sequence = NULL;
    Comment = NULL;
    CommentSize = 0;
    Current = -1;
    memset(&Pix, 0, sizeof(Pix));
    BkColor = RGB(255, 255, 255);
    StretchW = StretchH = 0;
    Version = 1;
    Composite = NULL;
    CompositeVersion = 0;
    Scaled = NULL;
    ScaledW = ScaledH = 0;
    ScaledVersion = 0;
}

CPVImage::~CPVImage()
{
    Magic = 0;
    FreeCaches();
    PVFreePixels(&Pix);
    while (Sequence != NULL)
    {
        LPPVImageSequence next = Sequence->pNext;
        if (Sequence->ImgHandle != NULL)
            DeleteObject(Sequence->ImgHandle);
        if (Sequence->TransparentHandle != NULL)
            DeleteObject(Sequence->TransparentHandle);
        free(Sequence);
        Sequence = next;
    }
    free(Comment);
    free(Data);
    free(FileName);
}

void CPVImage::SetFormat(DWORD format, const char* name)
{
    Format = format;
    PVSetInfoText(FormatName, name);
}

void CPVImage::FreeCaches()
{
    free(Composite);
    Composite = NULL;
    free(Scaled);
    Scaled = NULL;
    ScaledW = ScaledH = 0;
}

void CPVImage::PixelsChanged()
{
    Version++;
    FreeCaches();
}

//****************************************************************************
//
// Helpers
//

bool PVDimensionsOK(unsigned __int64 width, unsigned __int64 height)
{
    if (width == 0 || height == 0 || width > PVOWN_MAX_SIDE || height > PVOWN_MAX_SIDE)
        return false;
    unsigned __int64 bytes = width * height * 4;
    return bytes <= PVOWN_MAX_BYTES && bytes <= (unsigned __int64)(SIZE_MAX / 2);
}

bool PVAllocPixels(CPVPixels* p, DWORD width, DWORD height)
{
    memset(p, 0, sizeof(*p));
    if (!PVDimensionsOK(width, height))
        return false;
    p->Bits = (BYTE*)malloc((size_t)width * height * 4);
    if (p->Bits == NULL)
        return false;
    p->Width = width;
    p->Height = height;
    return true;
}

void PVFreePixels(CPVPixels* p)
{
    free(p->Bits);
    memset(p, 0, sizeof(*p));
}

bool PVApplyOrientation(CPVPixels* p, int orientation)
{
    if (orientation <= 1 || orientation > 8 || p->Bits == NULL)
        return true;
    DWORD w = p->Width, h = p->Height; // stored size
    bool swap = orientation >= 5;
    DWORD dw = swap ? h : w, dh = swap ? w : h; // displayed size
    CPVPixels n;
    if (!PVAllocPixels(&n, dw, dh))
        return false;
    const DWORD* src = (const DWORD*)p->Bits;
    DWORD* dst = (DWORD*)n.Bits;
    for (DWORD dy = 0; dy < dh; dy++)
    {
        DWORD* row = dst + (size_t)dy * dw;
        for (DWORD dx = 0; dx < dw; dx++)
        {
            DWORD sx, sy;
            switch (orientation)
            {
            case 2: // mirror horizontal
                sx = w - 1 - dx;
                sy = dy;
                break;
            case 3: // rotate 180
                sx = w - 1 - dx;
                sy = h - 1 - dy;
                break;
            case 4: // mirror vertical
                sx = dx;
                sy = h - 1 - dy;
                break;
            case 5: // transpose
                sx = dy;
                sy = dx;
                break;
            case 6: // rotate 90 CW
                sx = dy;
                sy = h - 1 - dx;
                break;
            case 7: // transverse
                sx = w - 1 - dy;
                sy = h - 1 - dx;
                break;
            default: // 8: rotate 90 CCW
                sx = w - 1 - dy;
                sy = dx;
                break;
            }
            row[dx] = src[(size_t)sy * w + sx];
        }
    }
    n.HasAlpha = p->HasAlpha;
    PVFreePixels(p);
    *p = n;
    return true;
}

void PVScanAlpha(CPVPixels* p)
{
    p->HasAlpha = false;
    if (p->Bits == NULL)
        return;
    size_t count = (size_t)p->Width * p->Height;
    const BYTE* a = p->Bits + 3;
    for (size_t i = 0; i < count; i++, a += 4)
    {
        if (*a != 255)
        {
            p->HasAlpha = true;
            return;
        }
    }
}

void PVComposite(const BYTE* src, BYTE* dst, size_t count, COLORREF bk)
{
    // not GetRValue & co.: they cast the whole COLORREF to BYTE, which /RTCc reports
    unsigned bkR = bk & 0xFF, bkG = (bk >> 8) & 0xFF, bkB = (bk >> 16) & 0xFF;
    for (size_t i = 0; i < count; i++, src += 4, dst += 4)
    {
        unsigned a = src[3];
        if (a == 255)
        {
            dst[0] = src[0];
            dst[1] = src[1];
            dst[2] = src[2];
        }
        else if (a == 0)
        {
            dst[0] = (BYTE)bkB;
            dst[1] = (BYTE)bkG;
            dst[2] = (BYTE)bkR;
        }
        else
        {
            unsigned na = 255 - a;
            dst[0] = (BYTE)((src[0] * a + bkB * na + 127) / 255);
            dst[1] = (BYTE)((src[1] * a + bkG * na + 127) / 255);
            dst[2] = (BYTE)((src[2] * a + bkR * na + 127) / 255);
        }
        dst[3] = 255;
    }
}

// One source pixel's share of a destination pixel
struct CResampleTap
{
    DWORD Index;
    DWORD Weight;
};

// For every destination pixel the source pixels it covers and by how much: destination pixel
// d covers [d*S, (d+1)*S) and source pixel i covers [i*D, (i+1)*D) in units of 1/D source
// pixel, so the weights of one destination pixel add up to S.
static bool BuildTaps(DWORD S, DWORD D, std::vector<DWORD>& first, std::vector<CResampleTap>& taps)
{
    try
    {
        first.resize(D + 1);
        taps.clear();
        taps.reserve((size_t)S + D + 1);
        for (DWORD d = 0; d < D; d++)
        {
            first[d] = (DWORD)taps.size();
            unsigned __int64 start = (unsigned __int64)d * S;
            unsigned __int64 end = start + S;
            DWORD i = (DWORD)(start / D);
            DWORD last = (DWORD)((end - 1) / D);
            for (; i <= last && i < S; i++)
            {
                unsigned __int64 lo = max(start, (unsigned __int64)i * D);
                unsigned __int64 hi = min(end, (unsigned __int64)(i + 1) * D);
                CResampleTap t;
                t.Index = i;
                t.Weight = (DWORD)(hi - lo);
                taps.push_back(t);
            }
        }
        first[D] = (DWORD)taps.size();
    }
    catch (...)
    {
        return false;
    }
    return true;
}

bool PVResample(const BYTE* src, DWORD sw, DWORD sh, BYTE* dst, DWORD dw, DWORD dh)
{
    if (sw == 0 || sh == 0 || dw == 0 || dh == 0)
        return false;
    std::vector<DWORD> xFirst, yFirst;
    std::vector<CResampleTap> xTaps, yTaps;
    if (!BuildTaps(sw, dw, xFirst, xTaps) || !BuildTaps(sh, dh, yFirst, yTaps))
        return false;

    // two horizontally resampled source rows are cached (enough for both directions)
    float* rows = (float*)malloc(sizeof(float) * 4 * dw * 3);
    if (rows == NULL)
        return false;
    float* cache[2] = {rows, rows + 4 * dw};
    float* acc = rows + 8 * dw;
    DWORD cachedRow[2] = {0xFFFFFFFF, 0xFFFFFFFF};
    int nextSlot = 0;
    const float norm = 1.0f / ((float)sw * (float)sh);

    for (DWORD y = 0; y < dh; y++)
    {
        memset(acc, 0, sizeof(float) * 4 * dw);
        for (DWORD t = yFirst[y]; t < yFirst[y + 1]; t++)
        {
            DWORD j = yTaps[t].Index;
            float wy = (float)yTaps[t].Weight;
            float* h;
            if (cachedRow[0] == j)
                h = cache[0];
            else if (cachedRow[1] == j)
                h = cache[1];
            else
            {
                int slot = nextSlot;
                nextSlot ^= 1;
                h = cache[slot];
                cachedRow[slot] = j;
                const BYTE* s = src + (size_t)j * sw * 4;
                for (DWORD x = 0; x < dw; x++)
                {
                    float b = 0, g = 0, r = 0, a = 0;
                    for (DWORD k = xFirst[x]; k < xFirst[x + 1]; k++)
                    {
                        const BYTE* p = s + (size_t)xTaps[k].Index * 4;
                        float wx = (float)xTaps[k].Weight;
                        b += p[0] * wx;
                        g += p[1] * wx;
                        r += p[2] * wx;
                        a += p[3] * wx;
                    }
                    h[x * 4] = b;
                    h[x * 4 + 1] = g;
                    h[x * 4 + 2] = r;
                    h[x * 4 + 3] = a;
                }
            }
            for (DWORD x = 0; x < 4 * dw; x++)
                acc[x] += h[x] * wy;
        }
        BYTE* d = dst + (size_t)y * dw * 4;
        for (DWORD x = 0; x < 4 * dw; x++)
        {
            float v = acc[x] * norm + 0.5f;
            d[x] = (BYTE)(v >= 255.0f ? 255 : (v <= 0.0f ? 0 : (int)v));
        }
    }
    free(rows);
    return true;
}

void PVSetInfoText(char* dst, const char* src)
{
    lstrcpynA(dst, src != NULL ? src : "", PV_MAX_INFO_LEN);
}

WCHAR* PVDupWide(const char* s)
{
    if (s == NULL)
        return NULL;
    int len = MultiByteToWideChar(CP_ACP, 0, s, -1, NULL, 0);
    if (len <= 0)
        return NULL;
    WCHAR* w = (WCHAR*)malloc(sizeof(WCHAR) * len);
    if (w != NULL && MultiByteToWideChar(CP_ACP, 0, s, -1, w, len) <= 0)
    {
        free(w);
        w = NULL;
    }
    return w;
}

PVCODE PVReadWholeFile(const WCHAR* name, BYTE** data, size_t* size)
{
    *data = NULL;
    *size = 0;
    HANDLE hFile = CreateFileW(name, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               NULL, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    if (hFile == INVALID_HANDLE_VALUE)
        return PVC_CANNOT_OPEN_FILE;
    LARGE_INTEGER li;
    PVCODE code = PVC_OK;
    if (!GetFileSizeEx(hFile, &li))
        code = PVC_READING_ERROR;
    else if ((unsigned __int64)li.QuadPart > PVOWN_MAX_FILE)
        code = PVC_IMAGE_TOO_BIG;
    else
    {
        size_t n = (size_t)li.QuadPart;
        BYTE* buf = (BYTE*)malloc(n + 1); // +1: room for a terminating NUL for text formats
        if (buf == NULL)
            code = PVC_OOM;
        else
        {
            size_t done = 0;
            while (done < n)
            {
                DWORD chunk = (DWORD)min(n - done, (size_t)(16 << 20));
                DWORD got = 0;
                if (!ReadFile(hFile, buf + done, chunk, &got, NULL) || got == 0)
                    break;
                done += got;
            }
            if (done != n)
            {
                free(buf);
                code = PVC_READING_ERROR;
            }
            else
            {
                buf[n] = 0;
                *data = buf;
                *size = n;
            }
        }
    }
    CloseHandle(hFile);
    return code;
}

BOOL PVProgress(TProgressProc progress, void* app, unsigned __int64 done, unsigned __int64 total)
{
    if (progress == NULL)
        return FALSE;
    int percent = total != 0 ? (int)(done * 100 / total) : 0;
    return progress(percent, app);
}

//****************************************************************************
//
// Opening
//

static const WCHAR* FindExtension(const WCHAR* name)
{
    if (name == NULL)
        return NULL;
    const WCHAR* slash = wcsrchr(name, L'\\');
    const WCHAR* dot = wcsrchr(name, L'.');
    return (dot != NULL && (slash == NULL || dot > slash)) ? dot + 1 : NULL;
}

static bool IsCursorFile(const BYTE* head, size_t len)
{
    // ICONDIR with type 2; WIC's ICO decoder accepts only type 1
    return len >= 6 && head[0] == 0 && head[1] == 0 && head[2] == 2 && head[3] == 0 &&
           (head[4] | head[5]) != 0;
}

// Opens an image whose file is in img->Data
static PVCODE OpenFromMemory(CPVImage* img, bool wantThumbnail, const WCHAR* ext)
{
    if (img->FileSize == 0)
        img->FileSize = (DWORD)min(img->DataSize, (size_t)0xFFFFFFFF);
    EPVOwnCodec codec = OwnDetect(img->Data, img->DataSize, ext);
    if (codec != pvocNone)
    {
        img->Kind = pvskOwn;
        img->OwnCodec = codec;
        return OwnProbe(codec, img->Data, img->DataSize, img);
    }
    bool cursor = IsCursorFile(img->Data, img->DataSize);
    if (cursor)
        img->Data[2] = 1; // the rest of the format is the same as ICO
    img->Kind = pvskWicMemory;
    PVCODE code = WicOpen(img, wantThumbnail);
    if (code == PVC_OK && cursor)
        img->SetFormat(PVF_CUR, "Windows Cursor");
    return code;
}

static PVCODE OpenFromFile(CPVImage* img, const char* name, bool wantThumbnail)
{
    if (name == NULL || *name == 0)
        return PVC_CANNOT_OPEN_FILE;
    img->FileName = PVDupWide(name);
    if (img->FileName == NULL)
        return PVC_OOM;

    HANDLE hFile = CreateFileW(img->FileName, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               NULL, OPEN_EXISTING, 0, NULL);
    if (hFile == INVALID_HANDLE_VALUE)
        return PVC_CANNOT_OPEN_FILE;
    BYTE head[4096];
    DWORD headLen = 0;
    LARGE_INTEGER li;
    BOOL ok = GetFileSizeEx(hFile, &li) && ReadFile(hFile, head, sizeof(head), &headLen, NULL);
    CloseHandle(hFile);
    if (!ok)
        return PVC_READING_ERROR;
    if (li.QuadPart == 0)
        return PVC_UNEXPECTED_EOF;
    img->FileSize = (DWORD)min((unsigned __int64)li.QuadPart, (unsigned __int64)0xFFFFFFFF);

    const WCHAR* ext = FindExtension(img->FileName);
    if (OwnDetect(head, headLen, ext) != pvocNone || IsCursorFile(head, headLen))
    {
        PVCODE code = PVReadWholeFile(img->FileName, &img->Data, &img->DataSize);
        if (code != PVC_OK)
            return code;
        return OpenFromMemory(img, wantThumbnail, ext);
    }
    img->Kind = pvskWicFile;
    return WicOpen(img, wantThumbnail);
}

static PVCODE OpenFromCallbacks(CPVImage* img, const PVOpenImageExInfo* info)
{
    if (info->ReadFunc == NULL)
        return PVC_INCORRECT_PARAMETER;
    if (info->SeekFunc != NULL)
        info->SeekFunc(info->Handle, 0, FILE_BEGIN);
    size_t size = info->DataSize;
    size_t cap = size != 0 ? size : (size_t)1 << 20;
    if (cap > PVOWN_MAX_FILE)
        return PVC_IMAGE_TOO_BIG;
    BYTE* buf = (BYTE*)malloc(cap + 1);
    if (buf == NULL)
        return PVC_OOM;
    size_t done = 0;
    for (;;)
    {
        if (done == cap)
        {
            if (size != 0 || cap >= PVOWN_MAX_FILE)
                break;
            size_t newCap = min(cap * 2, (size_t)PVOWN_MAX_FILE);
            BYTE* nb = (BYTE*)realloc(buf, newCap + 1);
            if (nb == NULL)
            {
                free(buf);
                return PVC_OOM;
            }
            buf = nb;
            cap = newCap;
        }
        DWORD want = (DWORD)min(cap - done, (size_t)(16 << 20));
        DWORD got = info->ReadFunc(info->Handle, buf + done, want);
        if (got == 0 || got > want)
            break;
        done += got;
    }
    if (done == 0)
    {
        free(buf);
        return PVC_UNEXPECTED_EOF;
    }
    buf[done] = 0;
    img->Data = buf;
    img->DataSize = done;
    WCHAR* wname = PVDupWide(info->FileName);
    PVCODE code = OpenFromMemory(img, (info->Flags & PVOF_THUMBNAIL) != 0, FindExtension(wname));
    free(wname);
    return code;
}

static void SetPixelsFrame(CPVImage* img)
{
    CPVFrameInfo f;
    memset(&f, 0, sizeof(f));
    f.Loaded = true;
    f.Width = img->Pix.Width;
    f.Height = img->Pix.Height;
    f.Colors = img->Pix.HasAlpha ? PV_COLOR_TC32 : PV_COLOR_TC24;
    f.ColorModel = PVCM_RGB;
    f.BitDepth = img->Pix.HasAlpha ? 32 : 24;
    f.Compression = PVCS_NO_COMPRESSION;
    f.Orientation = 1;
    img->Frames.assign(1, f);
    img->Current = 0;
    img->Kind = pvskPixels;
    img->SetFormat(PVF_BMP, GetExtText(3)); // "Imported bitmap"
}

static PVCODE OpenFromPixels(CPVImage* img, CPVPixels* pix)
{
    img->Pix = *pix;
    memset(pix, 0, sizeof(*pix));
    try
    {
        SetPixelsFrame(img);
    }
    catch (...)
    {
        return PVC_OOM;
    }
    return PVC_OK;
}

PVCODE PVPixelsFromBitmap(HBITMAP hBmp, CPVPixels* out)
{
    memset(out, 0, sizeof(*out));
    BITMAP bm;
    if (hBmp == NULL || GetObject(hBmp, sizeof(bm), &bm) == 0 || bm.bmWidth <= 0 || bm.bmHeight == 0)
        return PVC_INVALID_HANDLE;
    DWORD w = (DWORD)bm.bmWidth, h = (DWORD)abs(bm.bmHeight);
    if (!PVAllocPixels(out, w, h))
        return PVDimensionsOK(w, h) ? PVC_OOM : PVC_IMAGE_TOO_BIG;
    BITMAPINFO bi;
    memset(&bi, 0, sizeof(bi));
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = (LONG)w;
    bi.bmiHeader.biHeight = -(LONG)h; // top-down
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    HDC dc = GetDC(NULL);
    int lines = GetDIBits(dc, hBmp, 0, h, out->Bits, &bi, DIB_RGB_COLORS);
    ReleaseDC(NULL, dc);
    if (lines != (int)h)
    {
        PVFreePixels(out);
        return PVC_GDI_ERROR;
    }
    // the alpha byte of GDI bitmaps carries no information
    size_t count = (size_t)w * h;
    for (size_t i = 0; i < count; i++)
        out->Bits[i * 4 + 3] = 255;
    out->HasAlpha = false;
    return PVC_OK;
}

//****************************************************************************
//
// Image information
//

static void EnsureFrameInfo(CPVImage* img, int index)
{
    if (index < 0 || index >= (int)img->Frames.size() || img->Frames[index].Loaded)
        return;
    if ((img->Kind == pvskWicFile || img->Kind == pvskWicMemory) && WicLoadFrameInfo(img, index) == PVC_OK)
        return;
    // fall back to the first frame's information
    CPVFrameInfo f = img->Frames[0];
    img->Frames[index] = f;
}

static void FillImageInfo(CPVImage* img, int index, LPPVImageInfo pImgInfo, int cbSize)
{
    if (pImgInfo == NULL || cbSize <= 0)
        return;
    EnsureFrameInfo(img, index);
    const CPVFrameInfo& f = img->Frames[index];
    PVImageInfo ii;
    memset(&ii, 0, sizeof(ii));
    ii.cbSize = (DWORD)min((size_t)cbSize, sizeof(ii));
    ii.Width = f.Width;
    ii.Height = f.Height;
    if (index == img->Current && img->Pix.Bits != NULL)
    {
        ii.Width = img->Pix.Width;
        ii.Height = img->Pix.Height;
    }
    ii.BytesPerLine = ii.Width * 4; // what the backend keeps in memory
    ii.FileSize = img->FileSize;
    ii.Colors = f.Colors;
    ii.Format = img->Format;
    ii.Flags = img->Flags;
    ii.ColorModel = f.ColorModel;
    ii.NumOfImages = (img->Flags & PVFF_IMAGESEQUENCE) ? 1 : (DWORD)img->Frames.size();
    ii.CurrentImage = (DWORD)index;
    PVSetInfoText(ii.Info1, img->FormatName);
    PVSetInfoText(ii.Info2, img->Info2);
    ii.StretchedWidth = img->StretchW != 0 ? (DWORD)abs(img->StretchW) : ii.Width;
    ii.StretchedHeight = img->StretchH != 0 ? (DWORD)abs(img->StretchH) : ii.Height;
    ii.StretchMode = COLORONCOLOR;
    ii.HorDPI = f.HorDPI;
    ii.VerDPI = f.VerDPI;
    ii.FSI = img->HasFSI ? &img->FSI : NULL;
    ii.Compression = f.Compression;
    ii.CommentSize = img->CommentSize;
    ii.Comment = img->Comment;
    ii.TotalBitDepth = f.BitDepth;
    memcpy(pImgInfo, &ii, ii.cbSize);
}

//****************************************************************************
//
// Decoding
//

// Decodes frame 'index' into img->Pix unless it is there already
static PVCODE EnsureDecoded(CPVImage* img, int index, TProgressProc progress, void* app)
{
    if (index < 0 || index >= (int)img->Frames.size())
        return PVC_NO_MORE_IMAGES;
    if (img->Current == index && img->Pix.Bits != NULL)
        return PVC_OK;
    if (img->Kind == pvskPixels)
        return img->Pix.Bits != NULL ? PVC_OK : PVC_INVALID_HANDLE;

    CPVPixels pix;
    memset(&pix, 0, sizeof(pix));
    PVCODE code;
    if (img->Kind == pvskOwn)
    {
        if (img->Data == NULL && img->FileName != NULL)
        {
            code = PVReadWholeFile(img->FileName, &img->Data, &img->DataSize);
            if (code != PVC_OK)
                return code;
        }
        code = OwnDecode(img->OwnCodec, img->Data, img->DataSize, &pix, progress, app);
        if (code == PVC_OK)
            PVScanAlpha(&pix);
        if (img->FileName != NULL)
        {
            // the file can be read again if needed; do not keep two copies in memory
            free(img->Data);
            img->Data = NULL;
            img->DataSize = 0;
        }
    }
    else
    {
        code = WicDecode(img, index, 0, 0, progress, app, &pix);
        if (code == PVC_OK)
            PVScanAlpha(&pix);
    }
    if (code != PVC_OK && code != PVC_CANCELED)
    {
        PVFreePixels(&pix);
        return code;
    }
    PVFreePixels(&img->Pix);
    img->Pix = pix;
    // a canceled read is shown as far as it got, but read again next time
    img->Current = code == PVC_OK ? index : -1;
    img->PixelsChanged();
    if (code == PVC_OK)
    {
        CPVFrameInfo& f = img->Frames[index];
        f.Width = pix.Width;
        f.Height = pix.Height;
    }
    return code;
}

//****************************************************************************
//
// Drawing
//

// Pixels to draw: Pix, or Pix over BkColor when it has transparent areas
static const BYTE* DisplayPixels(CPVImage* img)
{
    if (!img->Pix.HasAlpha)
        return img->Pix.Bits;
    if (img->Composite == NULL || img->CompositeVersion != img->Version)
    {
        size_t count = (size_t)img->Pix.Width * img->Pix.Height;
        if (img->Composite == NULL)
            img->Composite = (BYTE*)malloc(count * 4);
        if (img->Composite == NULL)
            return img->Pix.Bits; // out of memory: draw without blending
        PVComposite(img->Pix.Bits, img->Composite, count, img->BkColor);
        img->CompositeVersion = img->Version;
    }
    return img->Composite;
}

// For each device coordinate of the clip interval [c0, c1), the source pixel shown there when
// 'S' source pixels are stretched to 'L' device pixels starting at 'O' (mirrored when
// 'mirror'): pixel i of the stretched image shows source pixel i * S / L. The mapping is the
// same for every clip rectangle, so partial repaints match whole ones pixel for pixel.
// Returns false when the clip interval misses the image.
static bool MapAxis(int O, DWORD L, bool mirror, DWORD S, int c0, int c1, int* d0, std::vector<DWORD>& map)
{
    __int64 lo = max((__int64)c0, (__int64)O), hi = min((__int64)c1, (__int64)O + L);
    if (lo >= hi)
        return false;
    *d0 = (int)lo;
    map.resize((size_t)(hi - lo));
    for (__int64 d = lo; d < hi; d++)
    {
        unsigned __int64 i = (unsigned __int64)(d - O);
        if (mirror)
            i = L - 1 - i;
        map[(size_t)(d - lo)] = (DWORD)(i * S / L);
    }
    return true;
}

// Draws 'src' (sw x sh, 32-bit top-down) stretched to the rectangle at X, Y of size w x h
// (negative = mirrored), only the part inside 'clip'. The visible pixels are sampled here
// and passed to GDI unscaled, a band of rows at a time (printer pages are large).
static void BlitPixels(HDC dc, const BYTE* src, DWORD sw, DWORD sh, int X, int Y, int w, int h, const RECT* clip)
{
    std::vector<DWORD> xs, ys;
    int dx, dy;
    try
    {
        if (!MapAxis(X, (DWORD)abs(w), w < 0, sw, clip->left, clip->right, &dx, xs) ||
            !MapAxis(Y, (DWORD)abs(h), h < 0, sh, clip->top, clip->bottom, &dy, ys))
            return;
    }
    catch (...)
    {
        return; // out of memory: nothing to draw
    }
    DWORD cw = (DWORD)xs.size(), ch = (DWORD)ys.size();
    DWORD band = max(1u, min(ch, (DWORD)((4u << 20) / (cw * 4))));
    DWORD* buf = (DWORD*)malloc((size_t)cw * band * 4);
    if (buf == NULL)
        return;
    BITMAPINFO bi;
    memset(&bi, 0, sizeof(bi));
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = (LONG)cw;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    const DWORD* s = (const DWORD*)src;
    for (DWORD y0 = 0; y0 < ch; y0 += band)
    {
        DWORD rows = min(band, ch - y0);
        for (DWORD r = 0; r < rows; r++)
        {
            const DWORD* line = s + (size_t)ys[y0 + r] * sw;
            DWORD* d = buf + (size_t)r * cw;
            for (DWORD x = 0; x < cw; x++)
                d[x] = line[xs[x]];
        }
        bi.bmiHeader.biHeight = -(LONG)rows; // top-down
        StretchDIBits(dc, dx, dy + (int)y0, (int)cw, (int)rows, 0, 0, (int)cw, (int)rows, buf, &bi, DIB_RGB_COLORS, SRCCOPY);
    }
    free(buf);
}

static PVCODE WINAPI OwnDrawImage(LPPVHandle Img, HDC PaintDC, int X, int Y, LPRECT rect)
{
    CPVImage* img = GetImage(Img);
    if (img == NULL)
        return PVC_INVALID_HANDLE;
    if (img->Pix.Bits == NULL || PaintDC == NULL)
        return PVC_OK;
    DWORD sw = img->Pix.Width, sh = img->Pix.Height;
    int w = img->StretchW != 0 ? img->StretchW : (int)sw;
    int h = img->StretchH != 0 ? img->StretchH : (int)sh;
    DWORD aw = (DWORD)abs(w), ah = (DWORD)abs(h);
    if (aw == 0 || ah == 0)
        return PVC_OK;

    RECT clip;
    if (rect != NULL)
        clip = *rect;
    else
    {
        clip.left = X;
        clip.top = Y;
        clip.right = X + (int)aw;
        clip.bottom = Y + (int)ah;
    }
    if (clip.left >= clip.right || clip.top >= clip.bottom)
        return PVC_OK;

    const BYTE* src = DisplayPixels(img);
    if (aw <= sw && ah <= sh && (aw < sw || ah < sh))
    {
        // shrinking: draw an area-averaged copy (sampling would drop pixels)
        if (img->Scaled == NULL || img->ScaledW != aw || img->ScaledH != ah || img->ScaledVersion != img->Version)
        {
            free(img->Scaled);
            img->Scaled = NULL;
            if (PVDimensionsOK(aw, ah))
            {
                img->Scaled = (BYTE*)malloc((size_t)aw * ah * 4);
                if (img->Scaled != NULL && !PVResample(src, sw, sh, img->Scaled, aw, ah))
                {
                    free(img->Scaled);
                    img->Scaled = NULL;
                }
            }
            img->ScaledW = aw;
            img->ScaledH = ah;
            img->ScaledVersion = img->Version;
        }
        if (img->Scaled != NULL)
        {
            BlitPixels(PaintDC, img->Scaled, aw, ah, X, Y, w, h, &clip);
            return PVC_OK;
        }
        // out of memory for the copy: sample the image itself
    }
    // enlarging (pixels stay sharp), a mixed stretch (DPI aspect correction) or 1:1
    BlitPixels(PaintDC, src, sw, sh, X, Y, w, h, &clip);
    return PVC_OK;
}

//****************************************************************************
//
// PVW32Cnv.dll interface
//

static PVCODE WINAPI OwnOpenImageEx(LPPVHandle* Img, LPPVOpenImageExInfo pOpenExInfo, LPPVImageInfo pImgInfo, int Size)
{
    if (Img == NULL || pOpenExInfo == NULL)
        return PVC_INCORRECT_PARAMETER;
    *Img = NULL;
    CPVImage* img;
    try
    {
        img = new CPVImage;
    }
    catch (...)
    {
        return PVC_OOM;
    }
    PVCODE code;
    try
    {
        if (pOpenExInfo->Flags & PVOF_ATTACH_TO_HANDLE)
        {
            CPVPixels pix;
            code = PVPixelsFromBitmap((HBITMAP)pOpenExInfo->Handle, &pix);
            if (code == PVC_OK)
                code = OpenFromPixels(img, &pix);
        }
        else if (pOpenExInfo->Flags & PVOF_USERDEFINED_INPUT)
            code = OpenFromCallbacks(img, pOpenExInfo);
        else
            code = OpenFromFile(img, pOpenExInfo->FileName, (pOpenExInfo->Flags & PVOF_THUMBNAIL) != 0);
        if (code == PVC_OK && img->Frames.empty())
            code = PVC_UNKNOWN_FILE_STRUCT;
    }
    catch (...)
    {
        code = PVC_OOM;
    }
    if (code != PVC_OK || !RegisterImage(img))
    {
        delete img;
        return code != PVC_OK ? code : PVC_OOM;
    }
    *Img = img;
    FillImageInfo(img, 0, pImgInfo, Size);
    return PVC_OK;
}

static PVCODE WINAPI OwnCloseImage(LPPVHandle Img)
{
    CPVImage* img = GetImage(Img);
    if (img == NULL)
        return Img == NULL ? PVC_OK : PVC_INVALID_HANDLE;
    UnregisterImage(img);
    delete img;
    return PVC_OK;
}

static PVCODE WINAPI OwnGetImageInfo(LPPVHandle Img, LPPVImageInfo pImgInfo, int Size, int ImageIndex)
{
    CPVImage* img = GetImage(Img);
    if (img == NULL)
        return PVC_INVALID_HANDLE;
    if (ImageIndex < 0 || ImageIndex >= (int)img->Frames.size())
        return PVC_NO_MORE_IMAGES;
    FillImageInfo(img, ImageIndex, pImgInfo, Size);
    return PVC_OK;
}

static PVCODE WINAPI OwnReadImage2(LPPVHandle Img, HDC PaintDC, RECT* pDRect, TProgressProc Progress, void* AppSpecific, int ImageIndex)
{
    CPVImage* img = GetImage(Img);
    if (img == NULL)
        return PVC_INVALID_HANDLE;
    PVCODE code;
    try
    {
        code = EnsureDecoded(img, ImageIndex, Progress, AppSpecific);
    }
    catch (...)
    {
        code = PVC_OOM;
    }
    if ((code == PVC_OK || code == PVC_CANCELED) && PaintDC != NULL && pDRect != NULL)
        OwnDrawImage(Img, PaintDC, pDRect->left, pDRect->top, pDRect);
    return code;
}

static const char* WINAPI OwnGetErrorText(DWORD ErrorCode)
{
    int code = (int)ErrorCode;
    switch (code)
    {
    case (int)PVC_NO_WIC_CODEC:
        return WicMissingCodecText();
    case (int)PVC_OOM:
        code = PVC_OUT_OF_MEMORY;
        break;
    case (int)PVC_INVALID_HANDLE:
    case (int)PVC_SYNC_ERROR:
    case (int)PVC_EXCEPTION:
    case (int)PVC_GDI_ERROR:
        code = PVC_UNKNOWN_FILE_STRUCT;
        break;
    case (int)PVC_NO_MORE_IMAGES:
        code = PVC_INCORRECT_PARAMETER;
        break;
    }
    if (code < 0)
        return "";
    const char* text = GetExtText(code);
    return (text != NULL && *text != 0) ? text : GetExtText(PVC_UNKNOWN_FILE_STRUCT);
}

static PVCODE WINAPI OwnSetBkHandle(LPPVHandle Img, COLORREF BkColor)
{
    CPVImage* img = GetImage(Img);
    if (img == NULL)
        return PVC_INVALID_HANDLE;
    if (img->BkColor != BkColor)
    {
        img->BkColor = BkColor;
        img->PixelsChanged();
    }
    return PVC_OK;
}

static DWORD WINAPI OwnGetDLLVersion(void)
{
    return PV_VERSION_156;
}

static PVCODE WINAPI OwnSetStretchParameters(LPPVHandle Img, DWORD Width, DWORD Height, DWORD Mode)
{
    CPVImage* img = GetImage(Img);
    if (img == NULL)
        return PVC_INVALID_HANDLE;
    img->StretchW = (int)Width; // negative values (mirroring) come cast to DWORD
    img->StretchH = (int)Height;
    return PVC_OK;
}

static PVCODE WINAPI OwnLoadFromClipboard(LPPVHandle* Img, LPPVImageInfo pImgInfo, int Size)
{
    if (Img == NULL)
        return PVC_INCORRECT_PARAMETER;
    *Img = NULL;
    if (!OpenClipboard(NULL))
        return PVC_READING_ERROR;
    PVCODE code = PVC_UNSUP_FILE_TYPE;
    CPVPixels pix;
    memset(&pix, 0, sizeof(pix));
    HBITMAP hBmp = (HBITMAP)GetClipboardData(CF_BITMAP); // also synthesized from CF_DIB
    if (hBmp != NULL)
        code = PVPixelsFromBitmap(hBmp, &pix);
    CloseClipboard();
    if (code != PVC_OK)
        return code;
    CPVImage* img;
    try
    {
        img = new CPVImage;
    }
    catch (...)
    {
        PVFreePixels(&pix);
        return PVC_OOM;
    }
    code = OpenFromPixels(img, &pix);
    if (code != PVC_OK || !RegisterImage(img))
    {
        delete img;
        return code != PVC_OK ? code : PVC_OOM;
    }
    *Img = img;
    FillImageInfo(img, 0, pImgInfo, Size);
    return PVC_OK;
}

static PVCODE WINAPI OwnSetParam(LPPVHandle Img)
{
    return PVC_OK; // texts are taken from the language module directly
}

static PVCODE WINAPI OwnGetHandles2(LPPVHandle Img, LPPVImageHandles* pHandles)
{
    // the pixel helpers below replace the DLL's internal bitmaps
    return PVC_UNSUP_OUT_PARAMS;
}

static PVCODE WINAPI OwnChangeImage(LPPVHandle Img, DWORD Flags)
{
    CPVImage* img = GetImage(Img);
    if (img == NULL)
        return PVC_INVALID_HANDLE;
    if (img->Pix.Bits == NULL)
        return PVC_INCORRECT_PARAMETER;
    int orientation;
    if (Flags & PVCF_ROTATE90CW)
        orientation = 6;
    else if (Flags & PVCF_ROTATE90CCW)
        orientation = 8;
    else
        return PVC_INCORRECT_PARAMETER;
    if (!PVApplyOrientation(&img->Pix, orientation))
        return PVC_OOM;
    if (img->Current >= 0)
    {
        CPVFrameInfo& f = img->Frames[img->Current];
        f.Width = img->Pix.Width;
        f.Height = img->Pix.Height;
        DWORD t = f.HorDPI;
        f.HorDPI = f.VerDPI;
        f.VerDPI = t;
    }
    img->PixelsChanged();
    return PVC_OK;
}

static PVCODE WINAPI OwnCropImage(LPPVHandle Img, int Left, int Top, int Width, int Height)
{
    CPVImage* img = GetImage(Img);
    if (img == NULL)
        return PVC_INVALID_HANDLE;
    if (img->Pix.Bits == NULL)
        return PVC_INCORRECT_PARAMETER;
    if (Left < 0)
    {
        Width += Left;
        Left = 0;
    }
    if (Top < 0)
    {
        Height += Top;
        Top = 0;
    }
    if (Width <= 0 || Height <= 0 || (DWORD)Left >= img->Pix.Width || (DWORD)Top >= img->Pix.Height)
        return PVC_INCORRECT_PARAMETER;
    DWORD w = min((DWORD)Width, img->Pix.Width - (DWORD)Left);
    DWORD h = min((DWORD)Height, img->Pix.Height - (DWORD)Top);
    CPVPixels n;
    if (!PVAllocPixels(&n, w, h))
        return PVC_OOM;
    for (DWORD y = 0; y < h; y++)
        memcpy(n.Bits + (size_t)y * w * 4, img->Pix.Bits + ((size_t)(Top + y) * img->Pix.Width + Left) * 4, (size_t)w * 4);
    PVScanAlpha(&n);
    PVFreePixels(&img->Pix);
    img->Pix = n;
    if (img->Current >= 0)
    {
        img->Frames[img->Current].Width = w;
        img->Frames[img->Current].Height = h;
    }
    img->PixelsChanged();
    return PVC_OK;
}

// Applies the geometric part of PVSaveImageInfo (flip, crop, rotation, scaling) and blends
// transparent areas over the background unless 'keepAlpha'. 'out' gets a new copy.
static PVCODE PrepareOutput(CPVImage* img, const PVSaveImageInfo* sii, bool keepAlpha, CPVPixels* out)
{
    memset(out, 0, sizeof(*out));
    CPVPixels w;
    if (!PVAllocPixels(&w, img->Pix.Width, img->Pix.Height))
        return PVC_OOM;
    size_t count = (size_t)w.Width * w.Height;
    if (img->Pix.HasAlpha && !keepAlpha)
        PVComposite(img->Pix.Bits, w.Bits, count, img->BkColor);
    else
    {
        memcpy(w.Bits, img->Pix.Bits, count * 4);
        w.HasAlpha = img->Pix.HasAlpha;
    }

    int flip = sii->Flags & (PVSF_FLIP_HOR | PVSF_FLIP_VERT);
    if (flip != 0 && !PVApplyOrientation(&w, flip == PVSF_FLIP_HOR ? 2 : flip == PVSF_FLIP_VERT ? 4
                                                                                                : 3))
    {
        PVFreePixels(&w);
        return PVC_OOM;
    }
    if (sii->cbSize >= offsetof(PVSaveImageInfo, Transp) && sii->CropWidth != 0 && sii->CropHeight != 0 &&
        sii->CropLeft < w.Width && sii->CropTop < w.Height)
    {
        DWORD cw = min(sii->CropWidth, w.Width - sii->CropLeft);
        DWORD ch = min(sii->CropHeight, w.Height - sii->CropTop);
        if (cw != w.Width || ch != w.Height)
        {
            CPVPixels c;
            if (!PVAllocPixels(&c, cw, ch))
            {
                PVFreePixels(&w);
                return PVC_OOM;
            }
            for (DWORD y = 0; y < ch; y++)
                memcpy(c.Bits + (size_t)y * cw * 4, w.Bits + ((size_t)(sii->CropTop + y) * w.Width + sii->CropLeft) * 4, (size_t)cw * 4);
            c.HasAlpha = w.HasAlpha;
            PVFreePixels(&w);
            w = c;
        }
    }
    if ((sii->Flags & PVSF_ROTATE90) && !PVApplyOrientation(&w, 6))
    {
        PVFreePixels(&w);
        return PVC_OOM;
    }
    if (sii->Width != 0 && sii->Height != 0 && (sii->Width != w.Width || sii->Height != w.Height))
    {
        CPVPixels s;
        if (!PVAllocPixels(&s, sii->Width, sii->Height) || !PVResample(w.Bits, w.Width, w.Height, s.Bits, s.Width, s.Height))
        {
            PVFreePixels(&s);
            PVFreePixels(&w);
            return PVC_OOM;
        }
        s.HasAlpha = w.HasAlpha;
        PVFreePixels(&w);
        w = s;
    }
    if ((sii->Flags & PVSF_INVERT) && sii->Colors == 2)
    {
        size_t n = (size_t)w.Width * w.Height;
        for (size_t i = 0; i < n; i++)
        {
            w.Bits[i * 4] = (BYTE)~w.Bits[i * 4];
            w.Bits[i * 4 + 1] = (BYTE)~w.Bits[i * 4 + 1];
            w.Bits[i * 4 + 2] = (BYTE)~w.Bits[i * 4 + 2];
        }
    }
    *out = w;
    return PVC_OK;
}

// Writes raw rows (PVF_RAW): 32-bit BGRx or 24-bit BGR, top-down unless flipped above
static PVCODE WriteRaw(const CPVPixels* pix, const char* fileName, const PVSaveImageInfo* sii,
                       TProgressProc progress, void* app)
{
    bool tc24 = sii->Colors == PV_COLOR_TC24;
    size_t lineBytes = (size_t)pix->Width * (tc24 ? 3 : 4);
    const DWORD rowsPerChunk = 32;
    BYTE* buf = (BYTE*)malloc(lineBytes * rowsPerChunk);
    if (buf == NULL)
        return PVC_OOM;
    HANDLE hFile = INVALID_HANDLE_VALUE;
    bool userOutput = (sii->Flags & PVSF_USERDEFINED_OUTPUT) != 0;
    if (!userOutput)
    {
        hFile = CreateFileA(fileName, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
        if (hFile == INVALID_HANDLE_VALUE)
        {
            free(buf);
            return PVC_ERROR_CREATING_FILE;
        }
    }
    PVCODE code = PVC_OK;
    for (DWORD y = 0; y < pix->Height; y += rowsPerChunk)
    {
        DWORD rows = min(rowsPerChunk, pix->Height - y);
        for (DWORD r = 0; r < rows; r++)
        {
            const BYTE* s = pix->Bits + (size_t)(y + r) * pix->Width * 4;
            BYTE* d = buf + r * lineBytes;
            if (tc24)
            {
                for (DWORD x = 0; x < pix->Width; x++, s += 4, d += 3)
                {
                    d[0] = s[0];
                    d[1] = s[1];
                    d[2] = s[2];
                }
            }
            else
                memcpy(d, s, lineBytes);
        }
        DWORD size = (DWORD)(rows * lineBytes);
        DWORD written = 0;
        if (userOutput)
            written = sii->WriteFunc(app, buf, size);
        else if (!WriteFile(hFile, buf, size, &written, NULL))
            written = 0;
        if (written != size)
        {
            // the receiver of user-defined output may stop taking data once it has enough
            if (!userOutput)
                code = PVC_WRITING_ERROR;
            else if (y + rows < pix->Height)
                code = PVC_CANCELED;
            break;
        }
        if (PVProgress(progress, app, y + rows, pix->Height))
        {
            code = PVC_CANCELED;
            break;
        }
    }
    if (hFile != INVALID_HANDLE_VALUE)
    {
        CloseHandle(hFile);
        if (code != PVC_OK)
            DeleteFileA(fileName);
    }
    free(buf);
    return code;
}

static PVCODE WINAPI OwnSaveImage(LPPVHandle Img, const char* OutFName, LPPVSaveImageInfo pSii, TProgressProc Progress, void* AppSpecific, int ImageIndex)
{
    CPVImage* img = GetImage(Img);
    if (img == NULL)
        return PVC_INVALID_HANDLE;
    if (pSii == NULL || ((pSii->Flags & PVSF_USERDEFINED_OUTPUT) ? pSii->WriteFunc == NULL : OutFName == NULL))
        return PVC_INCORRECT_PARAMETER;
    bool raw = pSii->Format == PVF_RAW;
    if (raw ? (pSii->Colors != PV_COLOR_TC24 && pSii->Colors != PV_COLOR_TC32)
            : !WicCanSave(pSii->Format, pSii->Compression, pSii->Colors, pSii->ColorModel))
        return PVC_UNSUP_OUT_PARAMS;
    PVCODE code;
    CPVPixels out;
    memset(&out, 0, sizeof(out));
    try
    {
        code = EnsureDecoded(img, ImageIndex, NULL, NULL);
        if (code == PVC_OK)
        {
            // keep transparency where the target can store it
            bool keepAlpha = false;
            if (!raw)
            {
                if (pSii->Colors == PV_COLOR_TC32)
                    keepAlpha = pSii->Format == PVF_PNG || pSii->Format == PVF_TIFF || pSii->Format == PVF_BMP;
                else if (pSii->Colors > 2 && pSii->Colors <= 256 && pSii->ColorModel != PVCM_GRAYS)
                    // (2 colors use the fixed black and white palette: no transparent entry)
                    keepAlpha = (pSii->Format == PVF_PNG || pSii->Format == PVF_GIF) &&
                                pSii->cbSize >= sizeof(PVSaveImageInfo) && pSii->Transp.Flags == PVTF_ORIGINAL;
            }
            code = PrepareOutput(img, pSii, keepAlpha, &out);
        }
        if (code == PVC_OK)
        {
            if (raw)
                code = WriteRaw(&out, OutFName, pSii, Progress, AppSpecific);
            else
            {
                if (PVProgress(Progress, AppSpecific, 0, 100))
                    code = PVC_CANCELED;
                else
                    code = WicSave(&out, OutFName, pSii, AppSpecific);
                if (code == PVC_OK)
                    PVProgress(Progress, AppSpecific, 100, 100);
            }
        }
    }
    catch (...)
    {
        code = PVC_OOM;
    }
    PVFreePixels(&out);
    return code;
}

static DWORD WINAPI OwnIsOutCombSupported(int Fmt, int Compr, int Colors, int ColorModel)
{
    if (Fmt == PVF_RAW)
        return (Colors == (int)PV_COLOR_TC24 || Colors == (int)PV_COLOR_TC32) ? 0 : (DWORD)-1;
    return WicCanSave((DWORD)Fmt, (DWORD)Compr, (DWORD)Colors, (DWORD)ColorModel) ? 0 : (DWORD)-1;
}

static PVCODE WINAPI OwnReadImageSequence(LPPVHandle Img, LPPVImageSequence* ppSeq)
{
    CPVImage* img = GetImage(Img);
    if (img == NULL || ppSeq == NULL)
        return PVC_INVALID_HANDLE;
    *ppSeq = NULL;
    if (!(img->Flags & PVFF_IMAGESEQUENCE))
        return PVC_INCORRECT_PARAMETER;
    if (img->Sequence == NULL)
    {
        PVCODE code;
        try
        {
            code = WicReadSequence(img, &img->Sequence);
        }
        catch (...)
        {
            code = PVC_OOM;
        }
        if (code != PVC_OK)
            return code;
    }
    *ppSeq = img->Sequence;
    return PVC_OK;
}

static bool OwnGetRGBAtCursor(LPPVHandle Img, DWORD Colors, int x, int y, RGBQUAD* pRGB, int* pIndex)
{
    CPVImage* img = GetImage(Img);
    if (img == NULL || img->Pix.Bits == NULL || x < 0 || y < 0 || (DWORD)x >= img->Pix.Width || (DWORD)y >= img->Pix.Height)
        return false;
    const BYTE* p = img->Pix.Bits + ((size_t)y * img->Pix.Width + x) * 4;
    pRGB->rgbBlue = p[0];
    pRGB->rgbGreen = p[1];
    pRGB->rgbRed = p[2];
    pRGB->rgbReserved = 0;
    *pIndex = 0;
    return true;
}

static PVCODE OwnCalculateHistogram(LPPVHandle Img, const LPPVImageInfo pvii, LPDWORD luminosity, LPDWORD red, LPDWORD green, LPDWORD blue, LPDWORD rgb)
{
    CPVImage* img = GetImage(Img);
    if (img == NULL)
        return PVC_INVALID_HANDLE;
    memset(luminosity, 0, sizeof(DWORD) * 256);
    memset(red, 0, sizeof(DWORD) * 256);
    memset(green, 0, sizeof(DWORD) * 256);
    memset(blue, 0, sizeof(DWORD) * 256);
    memset(rgb, 0, sizeof(DWORD) * 256);
    if (img->Pix.Bits == NULL)
        return PVC_INCORRECT_PARAMETER;
    size_t count = (size_t)img->Pix.Width * img->Pix.Height;
    const BYTE* p = img->Pix.Bits;
    for (size_t i = 0; i < count; i++, p += 4)
    {
        int b = p[0], g = p[1], r = p[2];
        red[r]++;
        green[g]++;
        blue[b]++;
        luminosity[(299 * r + 587 * g + 114 * b) / 1000]++;
        rgb[r]++; // "RGB" levels as in Photoshop
        rgb[g]++;
        rgb[b]++;
    }
    for (int i = 0; i < 256; i++)
        rgb[i] /= 3;
    return PVC_OK;
}

static PVCODE OwnCreateThumbnail(LPPVHandle Img, LPPVSaveImageInfo pSii, int imageIndex, DWORD imgWidth, DWORD imgHeight,
                                 int thumbWidth, int thumbHeight, CSalamanderThumbnailMakerAbstract* thumbMaker, DWORD thumbFlags,
                                 TProgressProc progressProc, void* progressProcArg)
{
    CPVImage* img = GetImage(Img);
    if (img == NULL)
        return PVC_INVALID_HANDLE;
    CPVPixels own; // pixels decoded just for the thumbnail
    memset(&own, 0, sizeof(own));
    const CPVPixels* src = NULL;
    PVCODE code = PVC_OK;
    try
    {
        if (img->Current == imageIndex && img->Pix.Bits != NULL)
            src = &img->Pix;
        else if (img->Kind == pvskWicFile || img->Kind == pvskWicMemory)
        {
            // let WIC downscale while decoding (JPEG decodes at 1/2, 1/4, 1/8 of the size)
            code = WicDecode(img, imageIndex, (DWORD)max(thumbWidth, 1) * 2, (DWORD)max(thumbHeight, 1) * 2,
                             progressProc, progressProcArg, &own);
            if (code == PVC_OK)
            {
                PVScanAlpha(&own);
                src = &own;
            }
        }
        else
        {
            code = EnsureDecoded(img, imageIndex, progressProc, progressProcArg);
            if (code == PVC_OK)
                src = &img->Pix;
        }
        if (code == PVC_OK && src->HasAlpha)
        {
            // blend over the panel background set by PVSetBkHandle
            CPVPixels c;
            if (!PVAllocPixels(&c, src->Width, src->Height))
                code = PVC_OOM;
            else
            {
                PVComposite(src->Bits, c.Bits, (size_t)c.Width * c.Height, img->BkColor);
                PVFreePixels(&own);
                own = c;
                src = &own;
            }
        }
    }
    catch (...)
    {
        code = PVC_OOM;
    }
    if (code == PVC_OK)
    {
        if (!thumbMaker->SetParameters((int)src->Width, (int)src->Height, thumbFlags))
            code = PVC_OOM;
        else
        {
            const DWORD band = 64;
            for (DWORD y = 0; y < src->Height; y += band)
            {
                DWORD rows = min(band, src->Height - y);
                // FALSE means "done" after the last rows, otherwise "stop"
                if (!thumbMaker->ProcessBuffer(src->Bits + (size_t)y * src->Width * 4, (int)rows))
                {
                    if (y + rows < src->Height)
                        code = PVC_CANCELED;
                    break;
                }
            }
        }
    }
    PVFreePixels(&own);
    return code;
}

static PVCODE OwnSimplifyImageSequence(LPPVHandle Img, HDC dc, int ScreenWidth, int ScreenHeight, LPPVImageSequence& pSeq, const COLORREF& bgColor)
{
    // WicReadSequence returns whole composed frames as 32-bit DIB sections with straight
    // alpha; blend them over the background in place
    GdiFlush();
    for (LPPVImageSequence s = pSeq; s != NULL; s = s->pNext)
    {
        DIBSECTION ds;
        if (s->ImgHandle == NULL || GetObject(s->ImgHandle, sizeof(ds), &ds) != sizeof(ds) ||
            ds.dsBm.bmBits == NULL || ds.dsBm.bmBitsPixel != 32)
            continue;
        size_t count = (size_t)ds.dsBm.bmWidth * abs(ds.dsBm.bmHeight);
        PVComposite((BYTE*)ds.dsBm.bmBits, (BYTE*)ds.dsBm.bmBits, count, bgColor);
    }
    return PVC_OK;
}

CPVW32DLL PVOwn = {
    OwnReadImage2,
    OwnCloseImage,
    OwnDrawImage,
    OwnGetErrorText,
    OwnOpenImageEx,
    OwnSetBkHandle,
    OwnGetDLLVersion,
    OwnSetStretchParameters,
    OwnLoadFromClipboard,
    OwnGetImageInfo,
    OwnSetParam,
    OwnGetHandles2,
    OwnSaveImage,
    OwnChangeImage,
    OwnIsOutCombSupported,
    OwnReadImageSequence,
    OwnCropImage,
    OwnGetRGBAtCursor,
    OwnCalculateHistogram,
    OwnCreateThumbnail,
    OwnSimplifyImageSequence,
    NULL,
    ""};

BOOL PVOwnCanSaveFormat(DWORD format)
{
    static const DWORD depths[] = {2, 16, 256, PV_COLOR_TC24, PV_COLOR_TC32};
    for (int i = 0; i < _countof(depths); i++)
    {
        if (WicCanSave(format, PVCS_DEFAULT, depths[i], PVCM_RGB))
            return TRUE;
    }
    return FALSE;
}
