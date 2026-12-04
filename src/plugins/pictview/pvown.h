// SPDX-FileCopyrightText: 2023 Open Salamander Authors
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

// Internals of PictView's own decoding backend (see pvbackend.h).
//
// Every image is kept as 32-bit BGRA pixels with straight (not premultiplied) alpha, rows
// stored top-down with a stride of Width * 4 bytes. Only the current frame is decoded.

#define PVOWN_MAGIC 0x4E574F50 // "POWN"

// Largest image the backend decodes (bytes of 32-bit pixels and pixels per side)
#ifdef _WIN64
#define PVOWN_MAX_BYTES ((unsigned __int64)8 << 30)
#else
#define PVOWN_MAX_BYTES ((unsigned __int64)1 << 30)
#endif
#define PVOWN_MAX_SIDE 100000

// Largest file read completely into memory (built-in decoders, memory sources)
#ifdef _WIN64
#define PVOWN_MAX_FILE ((unsigned __int64)2 << 30)
#else
#define PVOWN_MAX_FILE ((unsigned __int64)512 << 20)
#endif

enum EPVSourceKind
{
    pvskWicFile,   // decoded by WIC from the file
    pvskWicMemory, // decoded by WIC from Data
    pvskOwn,       // decoded by a built-in decoder from Data
    pvskPixels,    // pixels only (clipboard, attached bitmap)
};

enum EPVOwnCodec
{
    pvocNone,
    pvocSVG,
    pvocPSD,
    pvocTGA,
    pvocPNM,
    pvocQOI,
    pvocPCX,
};

struct CPVPixels
{
    BYTE* Bits; // 32-bit BGRA, straight alpha, top-down
    DWORD Width;
    DWORD Height;
    bool HasAlpha; // at least one pixel is not fully opaque
};

struct CPVFrameInfo
{
    bool Loaded;       // the fields below are valid
    DWORD Width;       // as displayed, i.e. after Orientation is applied
    DWORD Height;      //
    DWORD Colors;      // 2, 16, 256, PV_COLOR_xxx: colors of the source
    DWORD ColorModel;  // PVCM_xxx
    DWORD BitDepth;    // bits per pixel of the source
    DWORD Compression; // PVCS_xxx
    DWORD HorDPI;
    DWORD VerDPI;
    int Orientation;   // EXIF orientation (1..8) applied when decoding, 1 = none
    bool UseThumbnail; // decode the embedded thumbnail instead of the full image
};

class CPVImage
{
public:
    DWORD Magic;
    EPVSourceKind Kind;
    EPVOwnCodec OwnCodec;
    WCHAR* FileName; // NULL for memory sources
    BYTE* Data;      // whole file in memory, see Kind
    size_t DataSize; //
    DWORD FileSize;  // for PVImageInfo.FileSize
    DWORD Format;    // PVF_xxx
    char FormatName[PV_MAX_INFO_LEN];
    char Info2[PV_MAX_INFO_LEN];
    DWORD Flags;    // PVFF_xxx
    GUID Container; // WIC container format
    std::vector<CPVFrameInfo> Frames;

    PVFormatSpecificInfo FSI; // GIF logical screen, valid if HasFSI
    bool HasFSI;
    LPPVImageSequence Sequence; // owned, freed in the destructor
    char* Comment;
    DWORD CommentSize;

    int Current;   // index of the frame in Pix (-1 = none)
    CPVPixels Pix; // decoded current frame

    COLORREF BkColor; // color transparent areas are drawn with
    int StretchW;     // size set by PVSetStretchParameters; negative = mirrored
    int StretchH;     //
    DWORD Version;    // incremented when Pix or BkColor change
    BYTE* Composite;  // Pix over BkColor, only when Pix.HasAlpha
    DWORD CompositeVersion;
    BYTE* Scaled; // downscaled Composite/Pix for drawing
    DWORD ScaledW;
    DWORD ScaledH;
    DWORD ScaledVersion;

    CPVImage();
    ~CPVImage();

    void SetFormat(DWORD format, const char* name);
    void FreeCaches();
    void PixelsChanged();
};

// ---- helpers (pvown.cpp)

bool PVAllocPixels(CPVPixels* p, DWORD width, DWORD height);
void PVFreePixels(CPVPixels* p);
bool PVDimensionsOK(unsigned __int64 width, unsigned __int64 height);
// Transforms the pixels as EXIF orientation 'orientation' says; false = out of memory
bool PVApplyOrientation(CPVPixels* p, int orientation);
// Sets p->HasAlpha by looking at the pixels
void PVScanAlpha(CPVPixels* p);
// Area-averaging resampling of 32-bit pixels
bool PVResample(const BYTE* src, DWORD sw, DWORD sh, BYTE* dst, DWORD dw, DWORD dh);
// Blends straight-alpha pixels over 'bk'; dst may equal src; output alpha is 255
void PVComposite(const BYTE* src, BYTE* dst, size_t count, COLORREF bk);
// Copies a string into a fixed PVImageInfo text field
void PVSetInfoText(char* dst, const char* src);
// Converts the ANSI name PictView passes to a wide one (caller frees)
WCHAR* PVDupWide(const char* s);
// Reads a whole file; returns PVC_xxx
PVCODE PVReadWholeFile(const WCHAR* name, BYTE** data, size_t* size);
// Calls the progress procedure; TRUE = canceled
BOOL PVProgress(TProgressProc progress, void* app, unsigned __int64 done, unsigned __int64 total);

// ---- WIC (pvwic.cpp)

// Opens the image with WIC and fills the image and frame 0 information.
PVCODE WicOpen(CPVImage* img, bool wantThumbnail);
// Reads the information of frame 'index'
PVCODE WicLoadFrameInfo(CPVImage* img, int index);
// Decodes frame 'index'; when fitW/fitH are not 0 the result may be downscaled to about
// that size (not below it)
PVCODE WicDecode(CPVImage* img, int index, DWORD fitW, DWORD fitH, TProgressProc progress, void* app, CPVPixels* out);
// Decodes all frames of an animated GIF
PVCODE WicReadSequence(CPVImage* img, LPPVImageSequence* seq);
// Encodes pixels (already transformed) into a file or a user-defined output
PVCODE WicSave(const CPVPixels* pix, const char* fileName, const PVSaveImageInfo* sii, void* app);
// Is the format/compression/colors combination supported by WicSave?
BOOL WicCanSave(DWORD format, DWORD compression, DWORD colors, DWORD colorModel);
// Text for PVC_NO_WIC_CODEC
const char* WicMissingCodecText();
// Images held by the clipboard or a bitmap handle
PVCODE PVPixelsFromBitmap(HBITMAP hBmp, CPVPixels* out);

// ---- built-in decoders (pvdecoders.cpp, pvsvg.cpp)

// Recognizes the formats of the built-in decoders by content ('ext' helps with TGA)
EPVOwnCodec OwnDetect(const BYTE* head, size_t headLen, const WCHAR* ext);
// Fills the image information (Format, names, Frames[0]) without decoding
PVCODE OwnProbe(EPVOwnCodec codec, const BYTE* data, size_t size, CPVImage* img);
// Decodes the image
PVCODE OwnDecode(EPVOwnCodec codec, const BYTE* data, size_t size, CPVPixels* out, TProgressProc progress, void* app);

PVCODE SvgProbe(const BYTE* data, size_t size, CPVImage* img);
PVCODE SvgDecode(const BYTE* data, size_t size, CPVPixels* out);
