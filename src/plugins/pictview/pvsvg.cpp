// SPDX-FileCopyrightText: 2023 Open Salamander Authors
// SPDX-License-Identifier: GPL-2.0-or-later

// SVG and SVGZ images for PictView's own backend, rendered by nanosvg (the same copy
// Salamander uses for its own icons).

#include "precomp.h"

#include "lib/pvw32dll.h"
#include "pictview.h"
#include "pvbackend.h"
#include "pvown.h"
#include "spl_zlib.h"

#pragma runtime_checks("", off) // nanosvg narrows values on purpose
#define NANOSVG_IMPLEMENTATION
#include "../../common/dep/nanosvg/nanosvg.h"
#define NANOSVGRAST_IMPLEMENTATION
#include "../../common/dep/nanosvg/nanosvgrast.h"
#pragma runtime_checks("", restore)

#define SVG_MAX_TEXT (64 << 20)   // larger SVG documents (after unpacking) are refused
#define SVG_MAX_SIDE 16384        // the rendered image is scaled down to fit
#define SVG_MAX_PIXELS (64 << 20) //
#define SVG_DEFAULT_SIDE 512      // size of documents that do not give one

// Unpacks gzip data (SVGZ); returns a malloc'ed NUL-terminated buffer
static char* Gunzip(const BYTE* data, size_t size)
{
    CSalamanderZLIBAbstract* zlib = SalamanderGeneral->GetSalamanderZLIB();
    if (zlib == NULL || size > 0xFFFFFFFF)
        return NULL;
    CSalZLIB z;
    memset(&z, 0, sizeof(z));
    z.next_in = (BYTE*)data;
    z.avail_in = (UINT)size;
    if (zlib->InflateInit2(&z, 31) != SAL_Z_OK) // 31 = gzip header
        return NULL;
    size_t cap = max(size * 4, (size_t)65536);
    if (cap > SVG_MAX_TEXT)
        cap = SVG_MAX_TEXT;
    char* buf = (char*)malloc(cap + 1);
    size_t len = 0;
    bool ok = false;
    while (buf != NULL)
    {
        z.next_out = (BYTE*)buf + len;
        z.avail_out = (UINT)(cap - len);
        int ret = zlib->Inflate(&z, SAL_Z_NO_FLUSH);
        len = cap - z.avail_out;
        if (ret == SAL_Z_STREAM_END)
        {
            ok = true;
            break;
        }
        if (ret != SAL_Z_OK && ret != SAL_Z_BUF_ERROR)
            break;
        if (z.avail_out == 0)
        {
            if (cap >= SVG_MAX_TEXT)
                break;
            size_t newCap = min(cap * 2, (size_t)SVG_MAX_TEXT);
            char* nb = (char*)realloc(buf, newCap + 1);
            if (nb == NULL)
                break;
            buf = nb;
            cap = newCap;
        }
        else if (z.avail_in == 0)
            break; // truncated
    }
    zlib->InflateEnd(&z);
    if (!ok)
    {
        free(buf);
        return NULL;
    }
    buf[len] = 0;
    return buf;
}

// A NUL-terminated, modifiable copy of the document (nanosvg parses in place)
static char* GetText(const BYTE* data, size_t size)
{
    if (size >= 2 && data[0] == 0x1F && data[1] == 0x8B)
        return Gunzip(data, size);
    if (size > SVG_MAX_TEXT)
        return NULL;
    char* text = (char*)malloc(size + 1);
    if (text != NULL)
    {
        memcpy(text, data, size);
        text[size] = 0;
    }
    return text;
}

// nanosvg is not written for hostile input: contain a crash in it to this image. A C runtime
// function called with an invalid parameter would end the whole process; while nanosvg runs
// it raises an exception caught here instead.
#define SVG_INVALID_PARAMETER 0xE0535647

static void __cdecl SvgInvalidParameter(const wchar_t*, const wchar_t*, const wchar_t*, unsigned int, uintptr_t)
{
    RaiseException(SVG_INVALID_PARAMETER, EXCEPTION_NONCONTINUABLE, 0, NULL);
}

static NSVGimage* SafeParse(char* text)
{
    _invalid_parameter_handler old = _set_thread_local_invalid_parameter_handler(SvgInvalidParameter);
    NSVGimage* image;
    __try
    {
        image = nsvgParse(text, "px", 96.0f);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        image = NULL;
    }
    _set_thread_local_invalid_parameter_handler(old);
    return image;
}

static bool SafeRasterize(NSVGrasterizer* r, NSVGimage* image, float scale, BYTE* dst, int w, int h)
{
    _invalid_parameter_handler old = _set_thread_local_invalid_parameter_handler(SvgInvalidParameter);
    bool ok;
    __try
    {
        nsvgRasterize(r, image, 0, 0, scale, dst, w, h, w * 4);
        ok = true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        ok = false;
    }
    _set_thread_local_invalid_parameter_handler(old);
    return ok;
}

// Size of the rendered image and the scale from document units to it
static bool RenderSize(const NSVGimage* image, DWORD* w, DWORD* h, float* scale)
{
    double dw = image->width, dh = image->height;
    if (!(dw > 0) || !(dh > 0))
    {
        dw = dh = SVG_DEFAULT_SIDE;
    }
    double s = 1.0;
    if (dw > SVG_MAX_SIDE || dh > SVG_MAX_SIDE)
        s = min(SVG_MAX_SIDE / dw, SVG_MAX_SIDE / dh);
    if (dw * dh * s * s > SVG_MAX_PIXELS)
        s = sqrt(SVG_MAX_PIXELS / (dw * dh));
    *w = max((DWORD)1, (DWORD)ceil(dw * s));
    *h = max((DWORD)1, (DWORD)ceil(dh * s));
    *scale = (float)s;
    return true;
}

PVCODE SvgProbe(const BYTE* data, size_t size, CPVImage* img)
{
    char* text = GetText(data, size);
    if (text == NULL)
        return size > SVG_MAX_TEXT ? PVC_IMAGE_TOO_BIG : PVC_UNKNOWN_FILE_STRUCT;
    NSVGimage* image = SafeParse(text);
    free(text);
    if (image == NULL)
        return PVC_UNKNOWN_FILE_STRUCT;
    DWORD w, h;
    float scale;
    RenderSize(image, &w, &h, &scale);
    nsvgDelete(image);

    CPVFrameInfo f;
    memset(&f, 0, sizeof(f));
    f.Loaded = true;
    f.Width = w;
    f.Height = h;
    f.Colors = PV_COLOR_TC32;
    f.ColorModel = PVCM_RGB;
    f.BitDepth = 32;
    f.Compression = (size >= 2 && data[0] == 0x1F && data[1] == 0x8B) ? PVCS_DEFLATE : PVCS_NO_COMPRESSION;
    f.HorDPI = f.VerDPI = 96;
    f.Orientation = 1;
    img->SetFormat(PVF_SVG, "SVG");
    img->Frames.assign(1, f);
    return PVC_OK;
}

PVCODE SvgDecode(const BYTE* data, size_t size, CPVPixels* out)
{
    memset(out, 0, sizeof(*out));
    char* text = GetText(data, size);
    if (text == NULL)
        return PVC_UNKNOWN_FILE_STRUCT;
    NSVGimage* image = SafeParse(text);
    free(text);
    if (image == NULL)
        return PVC_UNKNOWN_FILE_STRUCT;
    DWORD w, h;
    float scale;
    RenderSize(image, &w, &h, &scale);
    PVCODE code = PVC_OK;
    NSVGrasterizer* r = nsvgCreateRasterizer();
    if (r == NULL || !PVAllocPixels(out, w, h))
        code = PVC_OOM;
    else
    {
        memset(out->Bits, 0, (size_t)w * h * 4);
        if (!SafeRasterize(r, image, scale, out->Bits, (int)w, (int)h))
        {
            PVFreePixels(out);
            code = PVC_UNKNOWN_FILE_STRUCT;
        }
        else
        {
            // Salamander's copy of nanosvg is patched to write premultiplied BGRA (for
            // AlphaBlend); the backend keeps straight alpha
            size_t count = (size_t)w * h;
            for (size_t i = 0; i < count; i++)
            {
                BYTE* p = out->Bits + i * 4;
                unsigned a = p[3];
                if (a != 0 && a != 255)
                {
                    p[0] = (BYTE)min(255u, (p[0] * 255u + a / 2) / a);
                    p[1] = (BYTE)min(255u, (p[1] * 255u + a / 2) / a);
                    p[2] = (BYTE)min(255u, (p[2] * 255u + a / 2) / a);
                }
            }
        }
    }
    if (r != NULL)
        nsvgDeleteRasterizer(r);
    nsvgDelete(image);
    return code;
}
