// SPDX-FileCopyrightText: 2023 Open Salamander Authors
// SPDX-License-Identifier: GPL-2.0-or-later

// Built-in decoders of PictView's own backend for formats Windows has no codec for:
// Truevision TGA, Netpbm (PBM/PGM/PPM/PAM), QOI, ZSoft PCX and the composite image of
// Adobe Photoshop PSD/PSB files. SVG is in pvsvg.cpp.
//
// The decoders work on the whole file in memory. Every read is bounds-checked: the files
// come from anywhere.

#include "precomp.h"

#include <math.h>

#include "lib/pvw32dll.h"
#include "pictview.h"
#include "pvbackend.h"
#include "pvown.h"

//****************************************************************************
//
// Common
//

class CReader
{
public:
    const BYTE* Data;
    size_t Size;
    size_t Pos;
    bool Ok; // false after reading past the end

    CReader(const BYTE* data, size_t size, size_t pos = 0) : Data(data), Size(size), Pos(pos), Ok(pos <= size) {}

    // Pos never passes Size while Ok; checked anyway so that a slip cannot make Size - Pos wrap
    size_t Left() const { return (Ok && Pos <= Size) ? Size - Pos : 0; }
    bool Has(size_t n) const { return Ok && Pos <= Size && Size - Pos >= n; }
    BYTE U8()
    {
        if (!Has(1))
        {
            Ok = false;
            return 0;
        }
        return Data[Pos++];
    }
    WORD LE16()
    {
        WORD lo = U8();
        return (WORD)(lo | (U8() << 8));
    }
    WORD BE16()
    {
        WORD hi = U8();
        return (WORD)((hi << 8) | U8());
    }
    DWORD BE32()
    {
        DWORD hi = BE16();
        return (hi << 16) | BE16();
    }
    unsigned __int64 BE64()
    {
        unsigned __int64 hi = BE32();
        return (hi << 32) | BE32();
    }
    const BYTE* Bytes(size_t n)
    {
        if (!Has(n))
        {
            Ok = false;
            return NULL;
        }
        const BYTE* p = Data + Pos;
        Pos += n;
        return p;
    }
    void Skip(unsigned __int64 n)
    {
        if (!Ok || Pos > Size || n > Size - Pos)
            Ok = false;
        else
            Pos += (size_t)n;
    }
};

struct COwnResult
{
    DWORD Format;
    char Name[PV_MAX_INFO_LEN];
    CPVFrameInfo Info;
};

typedef PVCODE (*TOwnDecoder)(const BYTE* data, size_t size, bool headerOnly, COwnResult* r, CPVPixels* out,
                              TProgressProc progress, void* app);

static void SetInfo(COwnResult* r, DWORD format, const char* name, DWORD w, DWORD h, DWORD colors, DWORD model,
                    DWORD bitDepth, DWORD compression)
{
    r->Format = format;
    lstrcpynA(r->Name, name, PV_MAX_INFO_LEN);
    memset(&r->Info, 0, sizeof(r->Info));
    r->Info.Loaded = true;
    r->Info.Width = w;
    r->Info.Height = h;
    r->Info.Colors = colors;
    r->Info.ColorModel = model;
    r->Info.BitDepth = bitDepth;
    r->Info.Compression = compression;
    r->Info.Orientation = 1;
}

static inline void PutPixel(BYTE* p, unsigned r, unsigned g, unsigned b, unsigned a)
{
    p[0] = (BYTE)b;
    p[1] = (BYTE)g;
    p[2] = (BYTE)r;
    p[3] = (BYTE)a;
}

static const WCHAR* ExtOf(const WCHAR* ext)
{
    return ext != NULL ? ext : L"";
}

//****************************************************************************
//
// Truevision TGA
//

static PVCODE DecodeTGAData(CReader& rd, BYTE cmType, WORD cmFirst, WORD cmLength, BYTE cmBits, bool mapped, bool gray,
                            bool rle, WORD w, WORD h, BYTE depth, BYTE desc, DWORD* palette, DWORD* pPaletteSize,
                            CPVPixels* out, TProgressProc progress, void* app);

static PVCODE DecodeTGA(const BYTE* data, size_t size, bool headerOnly, COwnResult* r, CPVPixels* out,
                        TProgressProc progress, void* app)
{
    CReader rd(data, size);
    BYTE idLength = rd.U8();
    BYTE cmType = rd.U8();
    BYTE type = rd.U8();
    WORD cmFirst = rd.LE16();
    WORD cmLength = rd.LE16();
    BYTE cmBits = rd.U8();
    rd.Skip(4); // origin
    WORD w = rd.LE16();
    WORD h = rd.LE16();
    BYTE depth = rd.U8();
    BYTE desc = rd.U8();
    if (!rd.Ok || cmType > 1 || w == 0 || h == 0)
        return PVC_UNKNOWN_FILE_STRUCT;
    bool rle = type >= 9;
    BYTE base = (BYTE)(type & 7);
    bool mapped = base == 1, gray = base == 3;
    if ((base != 1 && base != 2 && base != 3) || (type != base && type != base + 8))
        return PVC_UNKNOWN_FILE_STRUCT;
    if (mapped ? (cmType != 1 || (depth != 8 && depth != 16) || (cmBits != 15 && cmBits != 16 && cmBits != 24 && cmBits != 32))
        : gray ? (depth != 8 && depth != 16)
               : (depth != 15 && depth != 16 && depth != 24 && depth != 32))
        return PVC_UNSUP_COLOR_DEPTH;
    unsigned alphaBits = desc & 15;
    DWORD colors = mapped ? 256 : gray                        ? 256
                              : depth == 32 && alphaBits != 0 ? PV_COLOR_TC32
                              : depth == 24 || depth == 32    ? PV_COLOR_TC24
                                                              : PV_COLOR_HC15;
    SetInfo(r, PVF_TGA, "Targa", w, h, colors, gray ? PVCM_GRAYS : PVCM_RGB, depth, rle ? PVCS_RLE : PVCS_NO_COMPRESSION);
    if (headerOnly)
        return PVC_OK;

    rd.Skip(idLength);
    // color map, converted to BGRA
    DWORD* palette = NULL;
    DWORD paletteSize = 0;
    if (mapped)
    {
        palette = (DWORD*)calloc(65536, sizeof(DWORD));
        if (palette == NULL)
            return PVC_OOM;
    }
    PVCODE code = DecodeTGAData(rd, cmType, cmFirst, cmLength, cmBits, mapped, gray, rle, w, h, depth, desc, palette,
                                &paletteSize, out, progress, app);
    free(palette);
    return code;
}

static PVCODE DecodeTGAData(CReader& rd, BYTE cmType, WORD cmFirst, WORD cmLength, BYTE cmBits, bool mapped, bool gray,
                            bool rle, WORD w, WORD h, BYTE depth, BYTE desc, DWORD* palette, DWORD* pPaletteSize,
                            CPVPixels* out, TProgressProc progress, void* app)
{
    unsigned alphaBits = desc & 15;
    DWORD paletteSize = 0;
    if (cmType == 1)
    {
        unsigned entryBytes = (cmBits + 7) / 8;
        for (unsigned i = 0; i < cmLength; i++)
        {
            const BYTE* e = rd.Bytes(entryBytes);
            if (e == NULL)
                return PVC_UNEXPECTED_EOF;
            if (!mapped)
                continue; // a map not used by the image is only skipped
            DWORD c;
            if (entryBytes == 2)
            {
                unsigned v = e[0] | (e[1] << 8);
                unsigned rr = (v >> 10) & 31, gg = (v >> 5) & 31, bb = v & 31;
                c = 0xFF000000 | ((rr * 255 / 31) << 16) | ((gg * 255 / 31) << 8) | (bb * 255 / 31);
            }
            else if (entryBytes == 3)
                c = 0xFF000000 | (e[2] << 16) | (e[1] << 8) | e[0];
            else
                c = ((DWORD)e[3] << 24) | (e[2] << 16) | (e[1] << 8) | e[0];
            if ((DWORD)cmFirst + i < 65536)
            {
                palette[cmFirst + i] = c;
                paletteSize = max(paletteSize, (DWORD)cmFirst + i + 1);
            }
        }
    }
    *pPaletteSize = paletteSize;
    if (!PVAllocPixels(out, w, h))
        return PVDimensionsOK(w, h) ? PVC_OOM : PVC_IMAGE_TOO_BIG;
    unsigned bytesPP = (depth + 7) / 8;
    bool topDown = (desc & 0x20) != 0, rightToLeft = (desc & 0x10) != 0;
    size_t count = (size_t)w * h;
    BYTE packet[4];
    unsigned left = 0; // pixels left in the current packet
    bool repeat = false;
    bool alphaSeen = false;
    PVCODE code = PVC_OK;
    for (size_t i = 0; i < count; i++)
    {
        const BYTE* px;
        if (rle)
        {
            if (left == 0)
            {
                BYTE head = rd.U8();
                left = (head & 0x7F) + 1;
                repeat = (head & 0x80) != 0;
                if (repeat)
                {
                    const BYTE* p = rd.Bytes(bytesPP);
                    if (p != NULL)
                        memcpy(packet, p, bytesPP);
                }
            }
            px = repeat ? packet : rd.Bytes(bytesPP);
            left--;
        }
        else
            px = rd.Bytes(bytesPP);
        if (!rd.Ok || px == NULL)
        {
            // truncated file: the rest stays transparent
            memset(out->Bits + i * 4, 0, (count - i) * 4);
            code = i == 0 ? PVC_UNEXPECTED_EOF : PVC_OK;
            break;
        }
        DWORD x = (DWORD)(i % w), y = (DWORD)(i / w);
        if (rightToLeft)
            x = w - 1 - x;
        if (!topDown)
            y = h - 1 - y;
        BYTE* d = out->Bits + ((size_t)y * w + x) * 4;
        if (mapped)
        {
            unsigned index = bytesPP == 1 ? px[0] : px[0] | (px[1] << 8);
            DWORD c = index < paletteSize ? palette[index] : 0xFF000000;
            memcpy(d, &c, 4);
        }
        else if (gray)
            PutPixel(d, px[0], px[0], px[0], bytesPP == 2 ? px[1] : 255);
        else if (bytesPP == 2)
        {
            unsigned v = px[0] | (px[1] << 8);
            unsigned rr = (v >> 10) & 31, gg = (v >> 5) & 31, bb = v & 31;
            PutPixel(d, rr * 255 / 31, gg * 255 / 31, bb * 255 / 31, 255);
        }
        else
        {
            unsigned a = bytesPP == 4 ? px[3] : 255;
            if (bytesPP == 4 && a != 0)
                alphaSeen = true;
            PutPixel(d, px[2], px[1], px[0], a);
        }
        if ((i & 0xFFFFF) == 0xFFFFF && PVProgress(progress, app, i, count))
        {
            memset(out->Bits + (i + 1) * 4, 0, (count - i - 1) * 4);
            return PVC_CANCELED;
        }
    }
    // many 32-bit TGAs leave the alpha channel unused (all zeros) or declare none
    if (!mapped && !gray && bytesPP == 4 && (alphaBits == 0 || !alphaSeen))
    {
        for (size_t i = 0; i < count; i++)
            out->Bits[i * 4 + 3] = 255;
    }
    return code;
}

//****************************************************************************
//
// Netpbm: PBM, PGM, PPM (P1-P6) and PAM (P7)
//

class CPnmTokens
{
public:
    CReader& Rd;
    CPnmTokens(CReader& rd) : Rd(rd) {}

    void SkipSpace()
    {
        while (Rd.Has(1))
        {
            BYTE c = Rd.Data[Rd.Pos];
            if (c == '#')
            {
                while (Rd.Has(1) && Rd.Data[Rd.Pos] != '\n' && Rd.Data[Rd.Pos] != '\r')
                    Rd.Pos++;
            }
            else if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\v' || c == '\f')
                Rd.Pos++;
            else
                break;
        }
    }
    bool Number(DWORD* v)
    {
        SkipSpace();
        unsigned __int64 n = 0;
        int digits = 0;
        while (Rd.Has(1) && Rd.Data[Rd.Pos] >= '0' && Rd.Data[Rd.Pos] <= '9')
        {
            n = n * 10 + (Rd.Data[Rd.Pos++] - '0');
            if (n > 0xFFFFFFFF)
                return false;
            digits++;
        }
        *v = (DWORD)n;
        return digits > 0;
    }
    // a word of a PAM header line
    bool Word(char* buf, size_t len)
    {
        SkipSpace();
        size_t i = 0;
        while (Rd.Has(1))
        {
            BYTE c = Rd.Data[Rd.Pos];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '#')
                break;
            if (i + 1 < len)
                buf[i++] = (char)c;
            Rd.Pos++;
        }
        buf[i] = 0;
        return i > 0;
    }
};

static PVCODE DecodePNM(const BYTE* data, size_t size, bool headerOnly, COwnResult* r, CPVPixels* out,
                        TProgressProc progress, void* app)
{
    CReader rd(data, size);
    if (!rd.Has(2) || data[0] != 'P' || data[1] < '1' || data[1] > '7')
        return PVC_UNKNOWN_FILE_STRUCT;
    int kind = data[1] - '0';
    rd.Pos = 2;
    CPnmTokens tok(rd);
    DWORD w = 0, h = 0, maxval = 1, depth = 0;
    bool alpha = false;
    if (kind == 7)
    {
        char word[32];
        for (;;)
        {
            if (!tok.Word(word, sizeof(word)))
                return PVC_UNKNOWN_FILE_STRUCT;
            if (strcmp(word, "ENDHDR") == 0)
                break;
            if (strcmp(word, "WIDTH") == 0)
                tok.Number(&w);
            else if (strcmp(word, "HEIGHT") == 0)
                tok.Number(&h);
            else if (strcmp(word, "DEPTH") == 0)
                tok.Number(&depth);
            else if (strcmp(word, "MAXVAL") == 0)
                tok.Number(&maxval);
            else if (strcmp(word, "TUPLTYPE") == 0)
            {
                tok.Word(word, sizeof(word));
                alpha = strstr(word, "_ALPHA") != NULL;
            }
        }
        if (depth < 1 || depth > 4)
            return PVC_UNSUP_NUM_OF_COL_COMPONENTS;
        if (depth == 2 || depth == 4)
            alpha = true;
    }
    else
    {
        if (!tok.Number(&w) || !tok.Number(&h))
            return PVC_UNKNOWN_FILE_STRUCT;
        if (kind != 1 && kind != 4 && !tok.Number(&maxval))
            return PVC_UNKNOWN_FILE_STRUCT;
        depth = (kind == 3 || kind == 6) ? 3 : 1;
    }
    if (w == 0 || h == 0 || maxval == 0 || maxval > 65535)
        return PVC_UNKNOWN_FILE_STRUCT;
    bool bitmap = kind == 1 || kind == 4;
    bool color = depth >= 3;
    const char* name = kind == 7 ? "Portable Arbitrary Map" : bitmap ? "Portable Bitmap"
                                                          : color    ? "Portable Pixmap"
                                                                     : "Portable Graymap";
    DWORD colors = alpha ? PV_COLOR_TC32 : bitmap ? 2
                                       : color    ? PV_COLOR_TC24
                                                  : 256;
    DWORD sampleBits = maxval > 255 ? 16 : 8;
    SetInfo(r, PVF_PNM, name, w, h, colors, color || bitmap ? PVCM_RGB : PVCM_GRAYS, bitmap ? 1 : sampleBits * depth,
            (kind <= 3) ? PVCS_ASCII : PVCS_NO_COMPRESSION);
    if (headerOnly)
        return PVC_OK;
    if (!PVAllocPixels(out, w, h))
        return PVDimensionsOK(w, h) ? PVC_OOM : PVC_IMAGE_TOO_BIG;
    memset(out->Bits, 0, (size_t)w * h * 4); // rows missing in a truncated file stay transparent

    // binary data follows a single whitespace character
    if (kind >= 4)
        rd.Skip(1); // fails (Ok = false) when the file ends after the header
    size_t count = (size_t)w * h;
    unsigned bytes = maxval > 255 ? 2 : 1;
    PVCODE code = PVC_OK;
    for (DWORD y = 0; y < h && code == PVC_OK; y++)
    {
        BYTE* d = out->Bits + (size_t)y * w * 4;
        if (kind == 4)
        {
            const BYTE* row = rd.Bytes((w + 7) / 8);
            if (row == NULL)
                code = PVC_UNEXPECTED_EOF;
            else
            {
                for (DWORD x = 0; x < w; x++, d += 4)
                {
                    unsigned v = (row[x >> 3] & (0x80 >> (x & 7))) ? 0 : 255; // 1 = black
                    PutPixel(d, v, v, v, 255);
                }
            }
            continue;
        }
        for (DWORD x = 0; x < w; x++, d += 4)
        {
            DWORD s[4] = {0, 0, 0, maxval};
            for (DWORD c = 0; c < depth; c++)
            {
                if (kind <= 3)
                {
                    if (kind == 1)
                    {
                        // P1 digits may be written without separators
                        tok.SkipSpace();
                        BYTE ch = rd.U8();
                        if (ch != '0' && ch != '1')
                            rd.Ok = false;
                        s[c] = ch == '1' ? 0 : 1;
                    }
                    else if (!tok.Number(&s[c]))
                        rd.Ok = false;
                }
                else
                    s[c] = bytes == 2 ? rd.BE16() : rd.U8();
                if (s[c] > maxval)
                    s[c] = maxval;
            }
            if (!rd.Ok)
            {
                code = PVC_UNEXPECTED_EOF;
                break;
            }
            if (depth <= 2)
            {
                unsigned v = s[0] * 255 / maxval;
                PutPixel(d, v, v, v, depth == 2 ? s[1] * 255 / maxval : 255);
            }
            else
                PutPixel(d, s[0] * 255 / maxval, s[1] * 255 / maxval, s[2] * 255 / maxval, depth == 4 ? s[3] * 255 / maxval : 255);
        }
        if (code == PVC_OK && PVProgress(progress, app, y + 1, h))
            code = PVC_CANCELED;
    }
    if (code == PVC_UNEXPECTED_EOF)
        return PVC_OK; // a truncated image is shown as far as it goes
    return code;
}

//****************************************************************************
//
// QOI - the Quite OK Image format
//

static PVCODE DecodeQOI(const BYTE* data, size_t size, bool headerOnly, COwnResult* r, CPVPixels* out,
                        TProgressProc progress, void* app)
{
    CReader rd(data, size);
    const BYTE* magic = rd.Bytes(4);
    DWORD w = rd.BE32(), h = rd.BE32();
    BYTE channels = rd.U8();
    rd.U8(); // color space
    if (!rd.Ok || memcmp(magic, "qoif", 4) != 0 || w == 0 || h == 0 || (channels != 3 && channels != 4))
        return PVC_UNKNOWN_FILE_STRUCT;
    SetInfo(r, PVF_QOI, "QOI", w, h, channels == 4 ? PV_COLOR_TC32 : PV_COLOR_TC24, PVCM_RGB, channels * 8, PVCS_COMPRESSED);
    if (headerOnly)
        return PVC_OK;
    if (!PVAllocPixels(out, w, h))
        return PVDimensionsOK(w, h) ? PVC_OOM : PVC_IMAGE_TOO_BIG;

    BYTE index[64][4];
    memset(index, 0, sizeof(index));
    BYTE px[4] = {0, 0, 0, 255}; // r, g, b, a
    unsigned run = 0;
    size_t count = (size_t)w * h;
    for (size_t i = 0; i < count; i++)
    {
        if (run > 0)
            run--;
        else
        {
            BYTE b1 = rd.U8();
            if (!rd.Ok)
            {
                memset(out->Bits + i * 4, 0, (count - i) * 4); // truncated
                break;
            }
            if (b1 == 0xFE)
            {
                px[0] = rd.U8();
                px[1] = rd.U8();
                px[2] = rd.U8();
            }
            else if (b1 == 0xFF)
            {
                px[0] = rd.U8();
                px[1] = rd.U8();
                px[2] = rd.U8();
                px[3] = rd.U8();
            }
            else if ((b1 & 0xC0) == 0x00)
                memcpy(px, index[b1], 4);
            else if ((b1 & 0xC0) == 0x40)
            {
                px[0] = (BYTE)((px[0] + ((b1 >> 4) & 3) - 2) & 0xFF); // wraps around by design
                px[1] = (BYTE)((px[1] + ((b1 >> 2) & 3) - 2) & 0xFF); // wraps around by design
                px[2] = (BYTE)((px[2] + (b1 & 3) - 2) & 0xFF);        // wraps around by design
            }
            else if ((b1 & 0xC0) == 0x80)
            {
                BYTE b2 = rd.U8();
                int vg = (b1 & 0x3F) - 32;
                px[0] = (BYTE)((px[0] + vg - 8 + ((b2 >> 4) & 0x0F)) & 0xFF); // wraps around by design
                px[1] = (BYTE)((px[1] + vg) & 0xFF);                          // wraps around by design
                px[2] = (BYTE)((px[2] + vg - 8 + (b2 & 0x0F)) & 0xFF);        // wraps around by design
            }
            else
                run = b1 & 0x3F;
            memcpy(index[(px[0] * 3 + px[1] * 5 + px[2] * 7 + px[3] * 11) % 64], px, 4);
        }
        PutPixel(out->Bits + i * 4, px[0], px[1], px[2], px[3]);
        if ((i & 0xFFFFF) == 0xFFFFF && PVProgress(progress, app, i, count))
        {
            memset(out->Bits + (i + 1) * 4, 0, (count - i - 1) * 4);
            return PVC_CANCELED;
        }
    }
    return PVC_OK;
}

//****************************************************************************
//
// ZSoft PCX
//

static PVCODE DecodePCX(const BYTE* data, size_t size, bool headerOnly, COwnResult* r, CPVPixels* out,
                        TProgressProc progress, void* app)
{
    if (size < 128 || data[0] != 0x0A || data[2] > 1)
        return PVC_UNKNOWN_FILE_STRUCT;
    CReader rd(data, size, 4);
    BYTE bpp = data[3];
    WORD xmin = rd.LE16(), ymin = rd.LE16(), xmax = rd.LE16(), ymax = rd.LE16();
    WORD hdpi = rd.LE16(), vdpi = rd.LE16();
    const BYTE* egaPalette = data + 16;
    BYTE planes = data[65];
    WORD lineBytes = (WORD)(data[66] | (data[67] << 8));
    if (xmax < xmin || ymax < ymin)
        return PVC_UNKNOWN_FILE_STRUCT;
    DWORD w = (DWORD)xmax - xmin + 1, h = (DWORD)ymax - ymin + 1;
    bool ok = (bpp == 8 && (planes == 1 || planes == 3 || planes == 4)) || (bpp == 1 && planes >= 1 && planes <= 4) ||
              ((bpp == 2 || bpp == 4) && planes == 1);
    if (!ok || lineBytes == 0 || (unsigned __int64)lineBytes * 8 < (unsigned __int64)w * bpp)
        return PVC_UNSUP_COLOR_DEPTH;
    DWORD totalBits = (DWORD)bpp * planes;
    DWORD colors = totalBits >= 24 ? (planes == 4 ? PV_COLOR_TC32 : PV_COLOR_TC24) : totalBits <= 1 ? 2
                                                                                 : totalBits <= 4   ? 16
                                                                                                    : 256;
    SetInfo(r, PVF_PCX, "ZSoft PCX", w, h, colors, PVCM_RGB, totalBits, data[2] == 1 ? PVCS_RLE : PVCS_NO_COMPRESSION);
    r->Info.HorDPI = hdpi;
    r->Info.VerDPI = vdpi;
    if (headerOnly)
        return PVC_OK;
    if (!PVAllocPixels(out, w, h))
        return PVDimensionsOK(w, h) ? PVC_OOM : PVC_IMAGE_TOO_BIG;

    // palette: 256 colors at the end for 8-bit images, else the 16 EGA colors of the header
    DWORD pal[256];
    for (int i = 0; i < 256; i++)
        pal[i] = 0xFF000000 | (i << 16) | (i << 8) | i;
    if (bpp == 8 && planes == 1)
    {
        if (size >= 128 + 769 && data[size - 769] == 0x0C)
        {
            const BYTE* p = data + size - 768;
            for (int i = 0; i < 256; i++)
                pal[i] = 0xFF000000 | (p[i * 3] << 16) | (p[i * 3 + 1] << 8) | p[i * 3 + 2];
        }
    }
    else if (totalBits == 1)
    {
        pal[0] = 0xFF000000;
        pal[1] = 0xFFFFFFFF;
    }
    else
    {
        for (int i = 0; i < 16; i++)
            pal[i] = 0xFF000000 | (egaPalette[i * 3] << 16) | (egaPalette[i * 3 + 1] << 8) | egaPalette[i * 3 + 2];
    }

    size_t scan = (size_t)lineBytes * planes;
    BYTE* line = (BYTE*)malloc(scan);
    if (line == NULL)
        return PVC_OOM;
    rd.Pos = 128;
    BYTE runValue = 0;
    unsigned runLeft = 0;
    PVCODE code = PVC_OK;
    for (DWORD y = 0; y < h; y++)
    {
        for (size_t i = 0; i < scan; i++)
        {
            if (data[2] == 1)
            {
                if (runLeft == 0)
                {
                    BYTE c = rd.U8();
                    if ((c & 0xC0) == 0xC0)
                    {
                        runLeft = c & 0x3F;
                        runValue = rd.U8();
                    }
                    else
                    {
                        runLeft = 1;
                        runValue = c;
                    }
                }
                if (runLeft > 0)
                    runLeft--;
                line[i] = runValue;
            }
            else
                line[i] = rd.U8();
        }
        if (!rd.Ok)
        {
            memset(out->Bits + (size_t)y * w * 4, 0, (size_t)(h - y) * w * 4); // truncated
            break;
        }
        BYTE* d = out->Bits + (size_t)y * w * 4;
        for (DWORD x = 0; x < w; x++, d += 4)
        {
            if (bpp == 8 && planes >= 3)
                PutPixel(d, line[x], line[lineBytes + x], line[2 * lineBytes + x], planes == 4 ? line[3 * lineBytes + x] : 255);
            else
            {
                unsigned index;
                if (bpp == 8)
                    index = line[x];
                else if (planes == 1)
                {
                    unsigned perByte = 8 / bpp;
                    unsigned shift = (perByte - 1 - x % perByte) * bpp;
                    index = (line[x / perByte] >> shift) & ((1 << bpp) - 1);
                }
                else
                {
                    index = 0;
                    for (unsigned p = 0; p < planes; p++)
                        index |= ((line[p * lineBytes + (x >> 3)] >> (7 - (x & 7))) & 1) << p;
                }
                DWORD c = pal[index & 255];
                memcpy(d, &c, 4);
            }
        }
        if (PVProgress(progress, app, y + 1, h))
        {
            code = PVC_CANCELED;
            memset(out->Bits + (size_t)(y + 1) * w * 4, 0, (size_t)(h - y - 1) * w * 4);
            break;
        }
    }
    free(line);
    return code;
}

//****************************************************************************
//
// Adobe Photoshop PSD / PSB: the composite ("merged") image stored after the layers
//

static inline BYTE PsdSample(const BYTE* p, unsigned depth)
{
    if (depth == 8)
        return *p;
    if (depth == 16)
        return *p; // the high byte of the big-endian sample
    // 32-bit: big-endian float, linear light
    DWORD v = ((DWORD)p[0] << 24) | ((DWORD)p[1] << 16) | ((DWORD)p[2] << 8) | p[3];
    float f;
    memcpy(&f, &v, 4);
    if (!(f > 0.0f))
        return 0;
    if (f >= 1.0f)
        return 255;
    return (BYTE)(pow(f, 1.0f / 2.2f) * 255.0f + 0.5f);
}

static void LabToRGB(unsigned L8, unsigned a8, unsigned b8, unsigned* R, unsigned* G, unsigned* B)
{
    // CIE L*a*b* (D50, as Photoshop stores it) to sRGB
    double L = L8 * 100.0 / 255.0, a = (double)a8 - 128.0, b = (double)b8 - 128.0;
    double fy = (L + 16.0) / 116.0, fx = fy + a / 500.0, fz = fy - b / 200.0;
    double fx3 = fx * fx * fx, fy3 = fy * fy * fy, fz3 = fz * fz * fz;
    double X = 0.9642 * (fx3 > 0.008856 ? fx3 : (fx - 16.0 / 116.0) / 7.787);
    double Y = 1.0 * (fy3 > 0.008856 ? fy3 : (fy - 16.0 / 116.0) / 7.787);
    double Z = 0.8249 * (fz3 > 0.008856 ? fz3 : (fz - 16.0 / 116.0) / 7.787);
    // Bradford-adapted D50 XYZ to linear sRGB
    double r = 3.1338561 * X - 1.6168667 * Y - 0.4906146 * Z;
    double g = -0.9787684 * X + 1.9161415 * Y + 0.0334540 * Z;
    double bl = 0.0719453 * X - 0.2289914 * Y + 1.4052427 * Z;
    double c[3] = {r, g, bl};
    unsigned o[3];
    for (int i = 0; i < 3; i++)
    {
        double v = c[i] <= 0.0031308 ? 12.92 * c[i] : 1.055 * pow(c[i], 1.0 / 2.4) - 0.055;
        v = v * 255.0 + 0.5;
        o[i] = v <= 0 ? 0 : v >= 255 ? 255
                                     : (unsigned)v;
    }
    *R = o[0];
    *G = o[1];
    *B = o[2];
}

// PackBits decoding of one row into 'dst' (exactly 'len' bytes)
static bool UnpackBits(const BYTE* src, size_t srcLen, BYTE* dst, size_t len)
{
    size_t s = 0, d = 0;
    while (d < len && s < srcLen)
    {
        signed char n = (signed char)src[s++];
        if (n >= 0)
        {
            size_t cnt = (size_t)n + 1;
            if (cnt > srcLen - s || cnt > len - d)
                return false;
            memcpy(dst + d, src + s, cnt);
            s += cnt;
            d += cnt;
        }
        else if (n != -128)
        {
            size_t cnt = (size_t)(1 - n);
            if (s >= srcLen || cnt > len - d)
                return false;
            memset(dst + d, src[s++], cnt);
            d += cnt;
        }
    }
    if (d < len)
        memset(dst + d, 0, len - d);
    return true;
}

static PVCODE DecodePSD(const BYTE* data, size_t size, bool headerOnly, COwnResult* r, CPVPixels* out,
                        TProgressProc progress, void* app)
{
    CReader rd(data, size);
    const BYTE* sig = rd.Bytes(4);
    WORD version = rd.BE16();
    rd.Skip(6);
    WORD channels = rd.BE16();
    DWORD h = rd.BE32(), w = rd.BE32();
    WORD depth = rd.BE16();
    WORD mode = rd.BE16();
    if (!rd.Ok || memcmp(sig, "8BPS", 4) != 0 || (version != 1 && version != 2) || channels < 1 || channels > 56 ||
        w == 0 || h == 0)
        return PVC_UNKNOWN_FILE_STRUCT;
    bool psb = version == 2;
    if (depth != 1 && depth != 8 && depth != 16 && depth != 32)
        return PVC_UNSUP_COLOR_DEPTH;
    unsigned colorChannels;
    DWORD colors, model = PVCM_RGB;
    switch (mode)
    {
    case 0: // bitmap
        if (depth != 1)
            return PVC_UNSUP_COLOR_DEPTH;
        colorChannels = 1;
        colors = 2;
        break;
    case 1: // grayscale
    case 7: // multichannel: shown as the first channel
    case 8: // duotone: stored as grayscale
        colorChannels = 1;
        colors = 256;
        model = PVCM_GRAYS;
        break;
    case 2: // indexed
        if (depth != 8)
            return PVC_UNSUP_COLOR_DEPTH;
        colorChannels = 1;
        colors = 256;
        break;
    case 3: // RGB
        colorChannels = 3;
        colors = PV_COLOR_TC24;
        break;
    case 4: // CMYK
        colorChannels = 4;
        colors = PV_COLOR_TC24;
        model = PVCM_CMYK;
        break;
    case 9: // Lab
        colorChannels = 3;
        colors = PV_COLOR_TC24;
        model = PVCM_CIELAB;
        break;
    default:
        return PVC_UNKNOWN_COLOR_MODEL;
    }
    if (channels < colorChannels && mode != 7)
        return PVC_BAD_NUM_OF_COL_COMPONENTS;
    if (mode == 7)
        colorChannels = 1;

    // color mode data (the palette of indexed images)
    DWORD cmLength = rd.BE32();
    const BYTE* cmData = rd.Bytes(cmLength);
    // image resources
    DWORD resLength = rd.BE32();
    rd.Skip(resLength);
    // layer and mask information: a negative layer count means the first extra channel
    // holds the transparency of the composite image
    unsigned __int64 lmLength = psb ? rd.BE64() : rd.BE32();
    bool mergedAlpha = false;
    if (rd.Ok && lmLength >= (psb ? 10u : 6u))
    {
        CReader lr(data, size, rd.Pos);
        unsigned __int64 layerInfoLength = psb ? lr.BE64() : lr.BE32();
        short layerCount = (short)lr.BE16();
        mergedAlpha = lr.Ok && layerInfoLength >= 2 && layerCount < 0;
    }
    rd.Skip(lmLength);
    WORD compression = rd.BE16();
    if (!rd.Ok)
        return PVC_UNEXPECTED_EOF;
    if (compression > 1)
        return PVC_UNKNOWN_COMPRESSION; // ZIP compression is used by layers, rarely here
    bool alpha = mergedAlpha && channels > colorChannels && mode != 0 && mode != 2;
    if (alpha)
        colors = model == PVCM_GRAYS ? colors : PV_COLOR_TC32;
    SetInfo(r, PVF_PSD, psb ? "Photoshop PSB" : "Adobe Photoshop", w, h, colors, model,
            depth * (colorChannels + (alpha ? 1 : 0)), compression == 1 ? PVCS_PACKBITS : PVCS_NO_COMPRESSION);
    if (headerOnly)
        return PVC_OK;
    if (!PVDimensionsOK(w, h))
        return PVC_IMAGE_TOO_BIG;

    unsigned used = colorChannels + (alpha ? 1 : 0);
    size_t rowBytes = depth == 1 ? ((size_t)w + 7) / 8 : (size_t)w * (depth / 8);
    const BYTE* rowCounts = NULL;
    unsigned countBytes = psb ? 4 : 2;
    if (compression == 1)
    {
        rowCounts = rd.Bytes((size_t)channels * h * countBytes);
        if (rowCounts == NULL)
            return PVC_UNEXPECTED_EOF;
    }
    // the planes of 32-bit images take up to 4x the pixels: check before multiplying
    if ((unsigned __int64)rowBytes * h * used > (unsigned __int64)(SIZE_MAX / 2))
        return PVC_IMAGE_TOO_BIG;
    if (!PVAllocPixels(out, w, h))
        return PVC_OOM;
    size_t planeBytes = rowBytes * h;
    BYTE* plane = (BYTE*)malloc(planeBytes * used);
    if (plane == NULL)
    {
        PVFreePixels(out);
        return PVC_OOM;
    }
    // read the planes of the channels used (they are stored one after another)
    PVCODE code = PVC_OK;
    for (unsigned c = 0; c < used && code == PVC_OK; c++)
    {
        BYTE* dst = plane + planeBytes * c;
        if (compression == 0)
        {
            const BYTE* src = rd.Bytes(planeBytes);
            if (src == NULL)
                code = PVC_UNEXPECTED_EOF;
            else
                memcpy(dst, src, planeBytes);
            continue;
        }
        for (DWORD y = 0; y < h; y++)
        {
            const BYTE* cnt = rowCounts + ((size_t)c * h + y) * countBytes;
            size_t len = psb ? (((size_t)cnt[0] << 24) | ((size_t)cnt[1] << 16) | ((size_t)cnt[2] << 8) | cnt[3])
                             : (((size_t)cnt[0] << 8) | cnt[1]);
            const BYTE* src = rd.Bytes(len);
            if (src == NULL || !UnpackBits(src, len, dst + rowBytes * y, rowBytes))
            {
                code = PVC_UNEXPECTED_EOF;
                break;
            }
        }
        if (code == PVC_OK && PVProgress(progress, app, c + 1, used + 1))
            code = PVC_CANCELED;
    }
    if (code != PVC_OK)
    {
        free(plane);
        PVFreePixels(out);
        return code;
    }

    unsigned step = depth == 1 ? 1 : depth / 8;
    for (DWORD y = 0; y < h; y++)
    {
        BYTE* d = out->Bits + (size_t)y * w * 4;
        const BYTE* p0 = plane + rowBytes * y;
        for (DWORD x = 0; x < w; x++, d += 4)
        {
            unsigned v[5];
            if (depth == 1)
                v[0] = (p0[x >> 3] & (0x80 >> (x & 7))) ? 0 : 255; // 1 = black
            else
            {
                for (unsigned c = 0; c < used; c++)
                    v[c] = PsdSample(p0 + planeBytes * c + (size_t)x * step, depth);
            }
            unsigned a = alpha ? v[colorChannels] : 255;
            switch (mode)
            {
            case 2:
                if (cmData != NULL && cmLength >= 768)
                    PutPixel(d, cmData[v[0]], cmData[256 + v[0]], cmData[512 + v[0]], 255);
                else
                    PutPixel(d, v[0], v[0], v[0], 255);
                break;
            case 3:
                PutPixel(d, v[0], v[1], v[2], a);
                break;
            case 4: // values are stored inverted: 255 = no ink
                PutPixel(d, v[0] * v[3] / 255, v[1] * v[3] / 255, v[2] * v[3] / 255, a);
                break;
            case 9:
            {
                unsigned R, G, B;
                LabToRGB(v[0], v[1], v[2], &R, &G, &B);
                PutPixel(d, R, G, B, a);
                break;
            }
            default:
                PutPixel(d, v[0], v[0], v[0], a);
            }
        }
    }
    free(plane);
    PVProgress(progress, app, 1, 1);
    return PVC_OK;
}

//****************************************************************************
//
// Dispatching
//

static bool ExtIs(const WCHAR* ext, const WCHAR* const* list)
{
    if (ext == NULL)
        return false;
    for (int i = 0; list[i] != NULL; i++)
    {
        if (_wcsicmp(ext, list[i]) == 0)
            return true;
    }
    return false;
}

static bool LooksLikeSVG(const BYTE* head, size_t len)
{
    size_t i = 0;
    if (len >= 3 && head[0] == 0xEF && head[1] == 0xBB && head[2] == 0xBF)
        i = 3; // UTF-8 BOM
    while (i < len && (head[i] == ' ' || head[i] == '\t' || head[i] == '\r' || head[i] == '\n'))
        i++;
    if (i >= len || head[i] != '<')
        return false;
    // an XML document whose root element is <svg> (within the first bytes)
    for (size_t j = i; j + 4 <= len; j++)
    {
        if (head[j] == '<' && memcmp(head + j + 1, "svg", 3) == 0 && j + 4 < len &&
            (head[j + 4] == ' ' || head[j + 4] == '>' || head[j + 4] == '\t' || head[j + 4] == '\r' || head[j + 4] == '\n'))
            return true;
    }
    return false;
}

EPVOwnCodec OwnDetect(const BYTE* head, size_t len, const WCHAR* ext)
{
    static const WCHAR* const tgaExt[] = {L"tga", L"icb", L"vda", L"vst", L"tpic", NULL};
    static const WCHAR* const pcxExt[] = {L"pcx", L"pcc", NULL};
    static const WCHAR* const svgExt[] = {L"svg", L"svgz", NULL};
    if (len >= 6 && memcmp(head, "8BPS", 4) == 0 && head[4] == 0 && (head[5] == 1 || head[5] == 2))
        return pvocPSD;
    if (len >= 14 && memcmp(head, "qoif", 4) == 0)
        return pvocQOI;
    if (len >= 3 && head[0] == 'P' && head[1] >= '1' && head[1] <= '7' &&
        (head[2] == ' ' || head[2] == '\t' || head[2] == '\r' || head[2] == '\n' || head[2] == '#'))
        return pvocPNM;
    if (LooksLikeSVG(head, len) || (ExtIs(ext, svgExt) && len >= 2 && head[0] == 0x1F && head[1] == 0x8B))
        return pvocSVG;
    if (ExtIs(ext, pcxExt) && len >= 128 && head[0] == 0x0A && head[2] <= 1)
        return pvocPCX;
    if (ExtIs(ext, tgaExt) && len >= 18 && head[1] <= 1 && ((head[2] >= 1 && head[2] <= 3) || (head[2] >= 9 && head[2] <= 11)))
        return pvocTGA;
    return pvocNone;
}

static TOwnDecoder GetDecoder(EPVOwnCodec codec)
{
    switch (codec)
    {
    case pvocPSD:
        return DecodePSD;
    case pvocTGA:
        return DecodeTGA;
    case pvocPNM:
        return DecodePNM;
    case pvocQOI:
        return DecodeQOI;
    case pvocPCX:
        return DecodePCX;
    }
    return NULL;
}

PVCODE OwnProbe(EPVOwnCodec codec, const BYTE* data, size_t size, CPVImage* img)
{
    if (codec == pvocSVG)
        return SvgProbe(data, size, img);
    TOwnDecoder decoder = GetDecoder(codec);
    if (decoder == NULL)
        return PVC_UNSUP_FILE_TYPE;
    COwnResult r;
    memset(&r, 0, sizeof(r));
    PVCODE code = decoder(data, size, true, &r, NULL, NULL, NULL);
    if (code != PVC_OK)
        return code;
    if (!PVDimensionsOK(r.Info.Width, r.Info.Height))
        return PVC_IMAGE_TOO_BIG;
    img->SetFormat(r.Format, r.Name);
    img->Frames.assign(1, r.Info);
    return PVC_OK;
}

PVCODE OwnDecode(EPVOwnCodec codec, const BYTE* data, size_t size, CPVPixels* out, TProgressProc progress, void* app)
{
    memset(out, 0, sizeof(*out));
    if (data == NULL)
        return PVC_READING_ERROR;
    if (codec == pvocSVG)
        return SvgDecode(data, size, out);
    TOwnDecoder decoder = GetDecoder(codec);
    if (decoder == NULL)
        return PVC_UNSUP_FILE_TYPE;
    COwnResult r;
    memset(&r, 0, sizeof(r));
    PVCODE code = decoder(data, size, false, &r, out, progress, app);
    if (code != PVC_OK && code != PVC_CANCELED)
        PVFreePixels(out);
    return code;
}
