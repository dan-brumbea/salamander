// SPDX-FileCopyrightText: 2026 Open Salamander Authors
// SPDX-License-Identifier: GPL-2.0-or-later

#include "precomp.h"

#include <objidl.h>
#include "spl_zlib.h"
#include "zipread.h"

#define ZIP_SIG_LOCAL 0x04034b50
#define ZIP_SIG_CENTRAL 0x02014b50
#define ZIP_SIG_EOCD 0x06054b50
#define ZIP_SIG_EOCD64 0x06064b50
#define ZIP_SIG_EOCD64_LOCATOR 0x07064b50
#define ZIP_MAX_CENTRAL_DIR (256 * 1024 * 1024) // a larger central directory is rejected
#define ZIP_INPUT_BUFFER (64 * 1024)

static inline WORD Get16(const BYTE* p) { return (WORD)(p[0] | (p[1] << 8)); }
static inline DWORD Get32(const BYTE* p) { return (DWORD)p[0] | ((DWORD)p[1] << 8) | ((DWORD)p[2] << 16) | ((DWORD)p[3] << 24); }
static inline unsigned __int64 Get64(const BYTE* p) { return Get32(p) | ((unsigned __int64)Get32(p + 4) << 32); }

static BOOL ReadFileAt(HANDLE file, unsigned __int64 offset, void* buffer, DWORD size)
{
    OVERLAPPED ov;
    memset(&ov, 0, sizeof(ov));
    ov.Offset = (DWORD)offset;
    ov.OffsetHigh = (DWORD)(offset >> 32);
    DWORD read = 0;
    return ReadFile(file, buffer, size, &read, &ov) && read == size;
}

//****************************************************************************
//
// CZipEntryStream: uncompressed data of one entry as an ISequentialStream
//

class CZipEntryStream : public ISequentialStream
{
private:
    LONG RefCount;
    HANDLE File;
    CSalamanderZLIBAbstract* ZLib;
    BOOL Deflated;
    unsigned __int64 InputOffset;    // next compressed byte in the file
    unsigned __int64 InputRemaining; // compressed bytes not read yet
    unsigned __int64 OutputTotal;    // uncompressed bytes returned so far
    CSalZLIB Z;
    BOOL ZInitialized;
    BOOL Finished;
    BOOL Failed;
    BYTE Input[ZIP_INPUT_BUFFER];

public:
    CZipEntryStream(HANDLE file, CSalamanderZLIBAbstract* zlib, BOOL deflated, unsigned __int64 offset, unsigned __int64 size)
    {
        RefCount = 1;
        File = file;
        ZLib = zlib;
        Deflated = deflated;
        InputOffset = offset;
        InputRemaining = size;
        OutputTotal = 0;
        memset(&Z, 0, sizeof(Z));
        ZInitialized = FALSE;
        Finished = FALSE;
        Failed = FALSE;
    }

    ~CZipEntryStream()
    {
        if (ZInitialized)
            ZLib->InflateEnd(&Z);
    }

    BOOL Init()
    {
        if (!Deflated)
            return TRUE;
        ZInitialized = ZLib->InflateInit2(&Z, -15) == SAL_Z_OK; // raw deflate, as in ZIP
        return ZInitialized;
    }

    // IUnknown
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv)
    {
        if (riid == __uuidof(IUnknown) || riid == __uuidof(ISequentialStream))
        {
            *ppv = static_cast<ISequentialStream*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = NULL;
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG)
    AddRef() { return InterlockedIncrement(&RefCount); }
    STDMETHODIMP_(ULONG)
    Release()
    {
        LONG count = InterlockedDecrement(&RefCount);
        if (count == 0)
            delete this;
        return count;
    }

    // ISequentialStream
    STDMETHODIMP Read(void* pv, ULONG cb, ULONG* pcbRead)
    {
        ULONG produced = 0;
        if (pcbRead != NULL)
            *pcbRead = 0;
        if (Failed)
            return E_FAIL;
        if (cb == 0 || Finished)
            return S_FALSE;

        if (!Deflated)
        {
            ULONG n = (ULONG)min((unsigned __int64)cb, InputRemaining);
            if (n > 0 && !ReadFileAt(File, InputOffset, pv, n))
            {
                Failed = TRUE;
                return E_FAIL;
            }
            InputOffset += n;
            InputRemaining -= n;
            produced = n;
            if (InputRemaining == 0)
                Finished = TRUE;
        }
        else
        {
            Z.next_out = (BYTE*)pv;
            Z.avail_out = cb;
            while (Z.avail_out > 0 && !Finished)
            {
                if (Z.avail_in == 0 && InputRemaining > 0)
                {
                    DWORD n = (DWORD)min((unsigned __int64)sizeof(Input), InputRemaining);
                    if (!ReadFileAt(File, InputOffset, Input, n))
                    {
                        Failed = TRUE;
                        return E_FAIL;
                    }
                    InputOffset += n;
                    InputRemaining -= n;
                    Z.next_in = Input;
                    Z.avail_in = n;
                }
                UINT availOutBefore = Z.avail_out;
                UINT availInBefore = Z.avail_in;
                int rc = ZLib->Inflate(&Z, SAL_Z_NO_FLUSH);
                if (rc == SAL_Z_STREAM_END)
                    Finished = TRUE;
                else if (rc != SAL_Z_OK ||
                         (Z.avail_out == availOutBefore && Z.avail_in == availInBefore && InputRemaining == 0))
                {
                    Failed = TRUE; // corrupt data, or the compressed data ended early
                    return E_FAIL;
                }
            }
            produced = cb - Z.avail_out;
        }

        OutputTotal += produced;
        if (OutputTotal > ZIP_MAX_ENTRY_OUTPUT)
        {
            Failed = TRUE;
            return E_FAIL;
        }
        if (pcbRead != NULL)
            *pcbRead = produced;
        return produced < cb ? S_FALSE : S_OK;
    }

    STDMETHODIMP Write(const void*, ULONG, ULONG*) { return E_NOTIMPL; }
};

//****************************************************************************
//
// CZipReader
//

CZipReader::CZipReader(CSalamanderZLIBAbstract* zlib)
{
    File = INVALID_HANDLE_VALUE;
    FileSize = 0;
    ZLib = zlib;
}

BOOL CZipReader::ReadAt(unsigned __int64 offset, void* buffer, DWORD size)
{
    if (offset > FileSize || size > FileSize - offset)
        return FALSE;
    return ReadFileAt(File, offset, buffer, size);
}

BOOL CZipReader::Open(HANDLE file, unsigned __int64 fileSize, std::string& error)
{
    File = file;
    FileSize = fileSize;
    Entries.clear();

    // the end of central directory record is in the last 22 + 65535 bytes (it ends with a comment)
    DWORD tailSize = (DWORD)min(fileSize, (unsigned __int64)(22 + 65535));
    if (tailSize < 22)
    {
        error = "not a ZIP file";
        return FALSE;
    }
    std::vector<BYTE> tail(tailSize);
    if (!ReadAt(fileSize - tailSize, tail.data(), tailSize))
    {
        error = "cannot read the file";
        return FALSE;
    }
    int eocd = -1;
    for (int i = (int)tailSize - 22; i >= 0; i--)
    {
        if (Get32(&tail[i]) == ZIP_SIG_EOCD)
        {
            eocd = i;
            break;
        }
    }
    if (eocd < 0)
    {
        error = "not a ZIP file (no central directory)";
        return FALSE;
    }
    unsigned __int64 eocdOffset = fileSize - tailSize + eocd;
    unsigned __int64 count = Get16(&tail[eocd + 10]);
    unsigned __int64 cdSize = Get32(&tail[eocd + 12]);
    unsigned __int64 cdOffset = Get32(&tail[eocd + 16]);

    if (count == 0xFFFF || cdSize == 0xFFFFFFFF || cdOffset == 0xFFFFFFFF)
    {
        // ZIP64: the locator is right before the end of central directory record
        BYTE locator[20], eocd64[56];
        if (eocdOffset < 20 || !ReadAt(eocdOffset - 20, locator, 20) || Get32(locator) != ZIP_SIG_EOCD64_LOCATOR ||
            !ReadAt(Get64(locator + 8), eocd64, 56) || Get32(eocd64) != ZIP_SIG_EOCD64)
        {
            error = "damaged ZIP64 directory";
            return FALSE;
        }
        count = Get64(eocd64 + 32);
        cdSize = Get64(eocd64 + 40);
        cdOffset = Get64(eocd64 + 48);
    }
    if (cdSize > ZIP_MAX_CENTRAL_DIR || cdOffset > fileSize || cdSize > fileSize - cdOffset)
    {
        error = "damaged central directory";
        return FALSE;
    }

    std::vector<BYTE> cd((size_t)cdSize);
    if (cdSize > 0 && !ReadAt(cdOffset, cd.data(), (DWORD)cdSize))
    {
        error = "cannot read the central directory";
        return FALSE;
    }
    size_t pos = 0;
    while (pos + 46 <= cd.size() && Entries.size() < count)
    {
        const BYTE* h = &cd[pos];
        if (Get32(h) != ZIP_SIG_CENTRAL)
            break;
        WORD nameLen = Get16(h + 28), extraLen = Get16(h + 30), commentLen = Get16(h + 32);
        if (pos + 46 + nameLen + extraLen + commentLen > cd.size())
            break;
        CEntry entry;
        entry.Flags = Get16(h + 8);
        entry.Method = Get16(h + 10);
        entry.CompressedSize = Get32(h + 20);
        entry.UncompressedSize = Get32(h + 24);
        entry.LocalHeaderOffset = Get32(h + 42);
        entry.Name.assign((const char*)h + 46, nameLen);

        // ZIP64 extra field: 64-bit values for the fields set to 0xFFFFFFFF, in this order
        const BYTE* extra = h + 46 + nameLen;
        const BYTE* extraEnd = extra + extraLen;
        while (extra + 4 <= extraEnd)
        {
            WORD id = Get16(extra), size = Get16(extra + 2);
            const BYTE* data = extra + 4;
            if (data + size > extraEnd)
                break;
            if (id == 0x0001)
            {
                const BYTE* v = data;
                const BYTE* vEnd = data + size;
                if (entry.UncompressedSize == 0xFFFFFFFF && v + 8 <= vEnd)
                    entry.UncompressedSize = Get64(v), v += 8;
                if (entry.CompressedSize == 0xFFFFFFFF && v + 8 <= vEnd)
                    entry.CompressedSize = Get64(v), v += 8;
                if (entry.LocalHeaderOffset == 0xFFFFFFFF && v + 8 <= vEnd)
                    entry.LocalHeaderOffset = Get64(v), v += 8;
            }
            extra = data + size;
        }
        Entries.push_back(entry);
        pos += 46 + nameLen + extraLen + commentLen;
    }
    if (Entries.empty())
    {
        error = "empty or damaged ZIP file";
        return FALSE;
    }
    return TRUE;
}

int CZipReader::Find(const char* name)
{
    size_t len = strlen(name);
    for (size_t i = 0; i < Entries.size(); i++)
    {
        const std::string& n = Entries[i].Name;
        if (n.size() != len)
            continue;
        size_t j;
        for (j = 0; j < len; j++)
        {
            char a = n[j], b = name[j];
            if (a == '\\')
                a = '/';
            if (b == '\\')
                b = '/';
            if (a >= 'A' && a <= 'Z')
                a = a - 'A' + 'a';
            if (b >= 'A' && b <= 'Z')
                b = b - 'A' + 'a';
            if (a != b)
                break;
        }
        if (j == len)
            return (int)i;
    }
    return -1;
}

BOOL CZipReader::OpenEntry(int index, ISequentialStream** stream, std::string& error)
{
    *stream = NULL;
    if (index < 0 || index >= (int)Entries.size())
    {
        error = "missing part";
        return FALSE;
    }
    const CEntry& entry = Entries[index];
    if (entry.Flags & 1)
    {
        error = "the file is encrypted";
        return FALSE;
    }
    if (entry.Method != 0 && entry.Method != 8)
    {
        error = "unsupported compression method";
        return FALSE;
    }
    BYTE local[30];
    if (!ReadAt(entry.LocalHeaderOffset, local, 30) || Get32(local) != ZIP_SIG_LOCAL)
    {
        error = "damaged ZIP file (local header)";
        return FALSE;
    }
    unsigned __int64 dataOffset = entry.LocalHeaderOffset + 30 + Get16(local + 26) + Get16(local + 28);
    if (dataOffset > FileSize || entry.CompressedSize > FileSize - dataOffset)
    {
        error = "damaged ZIP file (entry data)";
        return FALSE;
    }
    if (entry.Method == 8 && ZLib == NULL)
    {
        error = "zlib is not available";
        return FALSE;
    }
    CZipEntryStream* s = new CZipEntryStream(File, ZLib, entry.Method == 8, dataOffset, entry.CompressedSize);
    if (s == NULL || !s->Init())
    {
        if (s != NULL)
            s->Release();
        error = "cannot start decompression";
        return FALSE;
    }
    *stream = s;
    return TRUE;
}
