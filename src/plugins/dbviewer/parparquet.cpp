// SPDX-FileCopyrightText: 2026 Open Salamander Authors
// SPDX-License-Identifier: GPL-2.0-or-later

#include "precomp.h"

#include <math.h>
#include <locale.h>
#include "spl_zlib.h"
#include "zstd/lib/zstd.h"
#include "csvlib/csvlib.h"
#include "parser.h"
#include "dbviewer.rh"
#include "dbviewer.rh2"
#include "lang\lang.rh"

// The input is untrusted: every read below is bounds-checked, Thrift structures are parsed with a
// depth limit, and sizes taken from the file are capped before memory is allocated.

#define PQ_MAX_FOOTER (256u * 1024 * 1024)
#define PQ_MAX_SCHEMA_ELEMENTS 100000
#define PQ_MAX_THRIFT_DEPTH 32
#define PQ_MAX_CELL_CHARS 32768
#define PQ_MAX_HEX_BYTES 64
#define PQ_MAX_DELTA_BLOCK (1u << 20) // values per DELTA_BINARY_PACKED block
#ifdef _WIN64
#define PQ_MAX_GROUP_ROWS ((unsigned __int64)1 << 26) // rows of one row group
#else
#define PQ_MAX_GROUP_ROWS ((unsigned __int64)1 << 24)
#endif
#ifdef _WIN64
#define PQ_MAX_CHUNK ((unsigned __int64)1536 * 1024 * 1024)           // compressed column chunk read at once
#define PQ_MAX_PAGE ((unsigned __int64)1024 * 1024 * 1024)            // uncompressed page
#define PQ_MAX_GROUP_BYTES ((unsigned __int64)6 * 1024 * 1024 * 1024) // decoded row group
#else
#define PQ_MAX_CHUNK ((unsigned __int64)256 * 1024 * 1024)
#define PQ_MAX_PAGE ((unsigned __int64)256 * 1024 * 1024)
#define PQ_MAX_GROUP_BYTES ((unsigned __int64)768 * 1024 * 1024)
#endif

// physical types
enum
{
    ptBoolean = 0,
    ptInt32 = 1,
    ptInt64 = 2,
    ptInt96 = 3,
    ptFloat = 4,
    ptDouble = 5,
    ptByteArray = 6,
    ptFixedLenByteArray = 7
};
// encodings
enum
{
    enPlain = 0,
    enPlainDictionary = 2,
    enRle = 3,
    enBitPacked = 4,
    enDeltaBinaryPacked = 5,
    enDeltaLengthByteArray = 6,
    enDeltaByteArray = 7,
    enRleDictionary = 8,
    enByteStreamSplit = 9
};
// codecs
enum
{
    ccUncompressed = 0,
    ccSnappy = 1,
    ccGzip = 2,
    ccLzo = 3,
    ccBrotli = 4,
    ccLz4 = 5,
    ccZstd = 6,
    ccLz4Raw = 7
};
// how a column's values are shown
enum CPqLogical
{
    lkNone,
    lkString, // UTF-8 text (STRING, ENUM, JSON)
    lkDecimal,
    lkDate,
    lkTime,
    lkTimestamp,
    lkUnsigned,
    lkUuid,
    lkFloat16,
    lkBinary // explicitly binary (BSON)
};

static inline WORD Le16(const BYTE* p) { return (WORD)(p[0] | (p[1] << 8)); }
static inline DWORD Le32(const BYTE* p) { return (DWORD)p[0] | ((DWORD)p[1] << 8) | ((DWORD)p[2] << 16) | ((DWORD)p[3] << 24); }
static inline unsigned __int64 Le64(const BYTE* p) { return Le32(p) | ((unsigned __int64)Le32(p + 4) << 32); }
static inline int LowInt32(unsigned __int64 v) { return (int)(DWORD)(v & 0xFFFFFFFFu); }

//****************************************************************************
//
// Thrift compact protocol
//

enum
{
    ttStop = 0,
    ttTrue = 1,
    ttFalse = 2,
    ttByte = 3,
    ttI16 = 4,
    ttI32 = 5,
    ttI64 = 6,
    ttDouble = 7,
    ttBinary = 8,
    ttList = 9,
    ttSet = 10,
    ttMap = 11,
    ttStruct = 12
};

struct CThrift
{
    const BYTE* P;
    const BYTE* End;
    BOOL Ok;
    int Depth;

    CThrift(const BYTE* p, const BYTE* end) : P(p), End(end), Ok(TRUE), Depth(0) {}

    unsigned __int64 Varint()
    {
        unsigned __int64 v = 0;
        for (int shift = 0; shift < 64; shift += 7)
        {
            if (P >= End)
            {
                Ok = FALSE;
                return 0;
            }
            BYTE b = *P++;
            v |= (unsigned __int64)(b & 0x7F) << shift;
            if ((b & 0x80) == 0)
                return v;
        }
        Ok = FALSE;
        return 0;
    }
    __int64 I64()
    {
        unsigned __int64 v = Varint();
        return (__int64)(v >> 1) ^ -(__int64)(v & 1);
    }
    int I32() { return LowInt32((unsigned __int64)I64()); }
    BYTE Byte()
    {
        if (P >= End)
        {
            Ok = FALSE;
            return 0;
        }
        return *P++;
    }
    // reads a field header; returns FALSE at the end of the struct (or on error)
    BOOL Field(int& type, int& id)
    {
        if (!Ok)
            return FALSE;
        BYTE b = Byte();
        if (!Ok || b == 0)
            return FALSE;
        type = b & 0x0F;
        int delta = b >> 4;
        id = delta != 0 ? id + delta : LowInt32((unsigned __int64)I64());
        return Ok;
    }
    BOOL Binary(const BYTE*& data, size_t& len)
    {
        unsigned __int64 n = Varint();
        if (!Ok || n > (unsigned __int64)(End - P))
        {
            Ok = FALSE;
            return FALSE;
        }
        data = P;
        len = (size_t)n;
        P += n;
        return TRUE;
    }
    std::string String()
    {
        const BYTE* data;
        size_t len;
        return Binary(data, len) ? std::string((const char*)data, len) : std::string();
    }
    BOOL ListHeader(int& elemType, DWORD& size)
    {
        BYTE b = Byte();
        elemType = b & 0x0F;
        unsigned __int64 n = b >> 4;
        if (n == 15)
            n = Varint();
        if (!Ok || n > (unsigned __int64)(End - P)) // every element takes at least one byte
        {
            Ok = FALSE;
            return FALSE;
        }
        size = (DWORD)n;
        return TRUE;
    }
    // skips a value; 'inContainer': booleans inside lists take a byte
    void Skip(int type, BOOL inContainer = FALSE)
    {
        if (!Ok)
            return;
        switch (type)
        {
        case ttTrue:
        case ttFalse:
            if (inContainer)
                Byte();
            break;
        case ttByte:
            Byte();
            break;
        case ttI16:
        case ttI32:
        case ttI64:
            Varint();
            break;
        case ttDouble:
            if (End - P < 8)
                Ok = FALSE;
            else
                P += 8;
            break;
        case ttBinary:
        {
            const BYTE* d;
            size_t l;
            Binary(d, l);
            break;
        }
        case ttList:
        case ttSet:
        {
            int elem;
            DWORD size;
            if (ListHeader(elem, size))
                for (DWORD i = 0; i < size && Ok; i++)
                    Skip(elem, TRUE);
            break;
        }
        case ttMap:
        {
            unsigned __int64 size = Varint();
            if (size > (unsigned __int64)(End - P))
            {
                Ok = FALSE;
                break;
            }
            if (size > 0)
            {
                BYTE kv = Byte();
                for (unsigned __int64 i = 0; i < size && Ok; i++)
                {
                    Skip(kv >> 4, TRUE);
                    Skip(kv & 0x0F, TRUE);
                }
            }
            break;
        }
        case ttStruct:
        {
            if (++Depth > PQ_MAX_THRIFT_DEPTH)
            {
                Ok = FALSE;
                break;
            }
            int t, id = 0;
            while (Field(t, id))
                Skip(t);
            Depth--;
            break;
        }
        default:
            Ok = FALSE;
        }
    }
    BOOL BoolField(int type) { return type == ttTrue; }
};

//****************************************************************************
//
// metadata
//

struct CPqLeaf
{
    std::wstring Name;
    int Physical;
    int TypeLength;
    CPqLogical Logical;
    int Scale;
    int TimeUnit; // 0 ms, 1 us, 2 ns
    int IntBits;  // unsigned integers: 8, 16, 32, 64
    int MaxDef;
    int MaxRep;
    std::vector<int> RepDef; // definition level of each repeated ancestor (outermost first; MaxRep entries)
};

struct CPqChunk
{
    BOOL External; // the data is in another file (not supported)
    int Codec;
    unsigned __int64 NumValues;
    unsigned __int64 DataPageOffset;
    unsigned __int64 DictionaryPageOffset; // 0 = none
    unsigned __int64 CompressedSize;
};

struct CPqRowGroup
{
    unsigned __int64 NumRows;
    std::vector<CPqChunk> Chunks;
};

struct CSchemaElement
{
    std::string Name;
    int Type = -1;
    int TypeLength = 0;
    int Repetition = 0; // 0 required, 1 optional, 2 repeated
    int NumChildren = 0;
    int Converted = -1;
    int Scale = 0;
    CPqLogical Logical = lkNone;
    int TimeUnit = 0;
    int IntBits = 0;
    BOOL LogicalSet = FALSE;
};

static void ReadTimeUnit(CThrift& t, int& unit)
{
    int type, id = 0;
    while (t.Field(type, id)) // union: the field id is the unit
    {
        unit = id == 1 ? 0 : id == 2 ? 1
                         : id == 3   ? 2
                                     : unit;
        t.Skip(type);
    }
}

static void ReadLogicalType(CThrift& t, CSchemaElement& e)
{
    if (++t.Depth > PQ_MAX_THRIFT_DEPTH)
    {
        t.Ok = FALSE;
        return;
    }
    int type, id = 0;
    while (t.Field(type, id)) // a union: one field set
    {
        e.LogicalSet = TRUE;
        if (type != ttStruct)
        {
            t.Skip(type);
            continue;
        }
        int ft, fid = 0;
        switch (id)
        {
        case 1:  // STRING
        case 4:  // ENUM
        case 12: // JSON
            e.Logical = lkString;
            t.Skip(type);
            break;
        case 5: // DECIMAL
            e.Logical = lkDecimal;
            while (t.Field(ft, fid))
            {
                if (fid == 1 && ft == ttI32)
                    e.Scale = t.I32();
                else
                    t.Skip(ft);
            }
            break;
        case 6:
            e.Logical = lkDate;
            t.Skip(type);
            break;
        case 7: // TIME
        case 8: // TIMESTAMP
            e.Logical = id == 7 ? lkTime : lkTimestamp;
            while (t.Field(ft, fid))
            {
                if (fid == 2 && ft == ttStruct)
                    ReadTimeUnit(t, e.TimeUnit);
                else
                    t.Skip(ft);
            }
            break;
        case 10: // INTEGER
        {
            int bits = 0;
            BOOL isSigned = TRUE;
            while (t.Field(ft, fid))
            {
                if (fid == 1 && ft == ttByte)
                    bits = (signed char)t.Byte();
                else if (fid == 2 && (ft == ttTrue || ft == ttFalse))
                    isSigned = t.BoolField(ft);
                else
                    t.Skip(ft);
            }
            if (!isSigned)
            {
                e.Logical = lkUnsigned;
                e.IntBits = bits;
            }
            break;
        }
        case 13: // BSON
            e.Logical = lkBinary;
            t.Skip(type);
            break;
        case 14:
            e.Logical = lkUuid;
            t.Skip(type);
            break;
        case 15:
            e.Logical = lkFloat16;
            t.Skip(type);
            break;
        default: // MAP, LIST, UNKNOWN, VARIANT, ...
            t.Skip(type);
            break;
        }
    }
    t.Depth--;
}

static void ReadSchemaElement(CThrift& t, CSchemaElement& e)
{
    int type, id = 0;
    while (t.Field(type, id))
    {
        switch (id)
        {
        case 1:
            e.Type = t.I32();
            break;
        case 2:
            e.TypeLength = t.I32();
            break;
        case 3:
            e.Repetition = t.I32();
            break;
        case 4:
            e.Name = t.String();
            break;
        case 5:
            e.NumChildren = t.I32();
            break;
        case 6:
            e.Converted = t.I32();
            break;
        case 7:
            e.Scale = t.I32();
            break;
        case 10:
            if (type == ttStruct)
                ReadLogicalType(t, e);
            else
                t.Skip(type);
            break;
        default:
            t.Skip(type);
        }
    }
}

static void ReadColumnMetaData(CThrift& t, CPqChunk& c)
{
    int type, id = 0;
    while (t.Field(type, id))
    {
        switch (id)
        {
        case 4:
            c.Codec = t.I32();
            break;
        case 5:
            c.NumValues = (unsigned __int64)t.I64();
            break;
        case 7:
            c.CompressedSize = (unsigned __int64)t.I64();
            break;
        case 9:
            c.DataPageOffset = (unsigned __int64)t.I64();
            break;
        case 11:
            c.DictionaryPageOffset = (unsigned __int64)t.I64();
            break;
        default:
            t.Skip(type);
        }
    }
}

static void ReadRowGroup(CThrift& t, CPqRowGroup& g)
{
    int type, id = 0;
    g.NumRows = 0;
    while (t.Field(type, id))
    {
        if (id == 1 && type == ttList)
        {
            int elem;
            DWORD size;
            if (!t.ListHeader(elem, size) || elem != ttStruct)
            {
                t.Ok = FALSE;
                return;
            }
            for (DWORD i = 0; i < size && t.Ok; i++)
            {
                CPqChunk c;
                memset(&c, 0, sizeof(c));
                c.Codec = -1;
                int ct, cid = 0;
                while (t.Field(ct, cid))
                {
                    if (cid == 1 && ct == ttBinary)
                    {
                        c.External = !t.String().empty();
                    }
                    else if (cid == 3 && ct == ttStruct)
                        ReadColumnMetaData(t, c);
                    else
                        t.Skip(ct);
                }
                g.Chunks.push_back(c);
            }
        }
        else if (id == 3)
            g.NumRows = (unsigned __int64)t.I64();
        else
            t.Skip(type);
    }
}

//****************************************************************************
//
// decompression
//

static BOOL SnappyDecompress(const BYTE* src, size_t srcLen, BYTE* dst, size_t dstLen)
{
    const BYTE* end = src + srcLen;
    unsigned __int64 length = 0;
    for (int shift = 0; shift < 35; shift += 7)
    {
        if (src >= end)
            return FALSE;
        BYTE b = *src++;
        length |= (unsigned __int64)(b & 0x7F) << shift;
        if ((b & 0x80) == 0)
            break;
    }
    if (length != dstLen)
        return FALSE;
    size_t out = 0;
    while (src < end)
    {
        BYTE tag = *src++;
        size_t len, offset;
        switch (tag & 3)
        {
        case 0: // literal
        {
            len = (size_t)(tag >> 2) + 1;
            if (len > 60)
            {
                size_t bytes = len - 60;
                if ((size_t)(end - src) < bytes)
                    return FALSE;
                len = 0;
                for (size_t i = 0; i < bytes; i++)
                    len |= (size_t)src[i] << (8 * i);
                len++;
                src += bytes;
            }
            if ((size_t)(end - src) < len || dstLen - out < len)
                return FALSE;
            memcpy(dst + out, src, len);
            src += len;
            out += len;
            continue;
        }
        case 1:
            if (src >= end)
                return FALSE;
            len = ((tag >> 2) & 7) + 4;
            offset = ((size_t)(tag >> 5) << 8) | *src++;
            break;
        case 2:
            if (end - src < 2)
                return FALSE;
            len = (size_t)(tag >> 2) + 1;
            offset = Le16(src);
            src += 2;
            break;
        default:
            if (end - src < 4)
                return FALSE;
            len = (size_t)(tag >> 2) + 1;
            offset = Le32(src);
            src += 4;
            break;
        }
        if (offset == 0 || offset > out || dstLen - out < len)
            return FALSE;
        for (size_t i = 0; i < len; i++, out++) // may overlap
            dst[out] = dst[out - offset];
    }
    return out == dstLen;
}

static BOOL Lz4BlockDecompress(const BYTE* src, size_t srcLen, BYTE* dst, size_t dstLen, size_t* written)
{
    const BYTE* end = src + srcLen;
    size_t out = 0;
    while (src < end)
    {
        BYTE token = *src++;
        size_t lit = token >> 4;
        if (lit == 15)
        {
            BYTE b;
            do
            {
                if (src >= end)
                    return FALSE;
                b = *src++;
                lit += b;
            } while (b == 255);
        }
        if ((size_t)(end - src) < lit || dstLen - out < lit)
            return FALSE;
        memcpy(dst + out, src, lit);
        src += lit;
        out += lit;
        if (src >= end)
            break; // the last sequence has literals only
        if (end - src < 2)
            return FALSE;
        size_t offset = Le16(src);
        src += 2;
        size_t match = token & 15;
        if (match == 15)
        {
            BYTE b;
            do
            {
                if (src >= end)
                    return FALSE;
                b = *src++;
                match += b;
            } while (b == 255);
        }
        match += 4;
        if (offset == 0 || offset > out || dstLen - out < match)
            return FALSE;
        for (size_t i = 0; i < match; i++, out++)
            dst[out] = dst[out - offset];
    }
    *written = out;
    return TRUE;
}

static const char* CodecName(int codec)
{
    switch (codec)
    {
    case ccLzo:
        return "LZO";
    case ccBrotli:
        return "BROTLI";
    case ccLz4:
        return "LZ4";
    default:
        return "unknown";
    }
}

//****************************************************************************
//
// value storage
//

struct CPqValues
{
    std::vector<__int64> I; // BOOLEAN, INT32, INT64
    std::vector<double> D;  // FLOAT, DOUBLE
    std::vector<DWORD> Off; // BYTE_ARRAY, FIXED_LEN_BYTE_ARRAY, INT96: into CPqColumn::Bytes
    std::vector<DWORD> Len;
    size_t Count(int physical) const
    {
        return physical == ptFloat || physical == ptDouble                                         ? D.size()
               : physical == ptByteArray || physical == ptFixedLenByteArray || physical == ptInt96 ? Off.size()
                                                                                                   : I.size();
    }
};

struct CPqColumn
{
    std::vector<DWORD> RowValue; // per row: value index + 1, 0 = null
    CPqValues Values;
    CPqValues Dictionary;
    std::string Bytes;      // byte array data of values and dictionary
    std::wstring Error;     // shown in every cell if the column could not be read
    BOOL Nested;            // inside a list or map: each row is shown as text built by CNestedBuilder
    std::string NestedText; // UTF-8 text of the rows of a nested column
    std::vector<DWORD> NestedOff, NestedLen;
};

struct CParquetState
{
    CSalamanderZLIBAbstract* ZLib;
    ZSTD_DCtx* Zstd;
    HANDLE File;
    char FileName[MAX_PATH];
    unsigned __int64 FileSize;
    std::string LastError;
    std::string CreatedBy;
    std::vector<CPqLeaf> Leaves;
    std::vector<CPqRowGroup> RowGroups;
    std::vector<unsigned __int64> RowGroupStart; // first row of each row group (and the total at the end)
    DWORD RowCount;
    std::vector<int> TextMax;
    int LoadedGroup; // -1 = none
    std::vector<CPqColumn> Columns;
    std::vector<std::wstring> RowCells;
    _locale_t CLocale;
};

//****************************************************************************
//
// level and value decoding
//

// RLE / bit-packed hybrid decoder (levels, dictionary indices, RLE booleans)
struct CRleDecoder
{
    const BYTE* P;
    const BYTE* End;
    int BitWidth;
    DWORD RunLeft;  // values left in the current run
    BOOL Packed;    // bit-packed run (else repeated value)
    DWORD RunValue; // repeated value
    const BYTE* PackedData;
    DWORD PackedIndex;

    CRleDecoder(const BYTE* p, const BYTE* end, int bitWidth) : P(p), End(end), BitWidth(bitWidth), RunLeft(0), Packed(FALSE), RunValue(0), PackedData(NULL), PackedIndex(0) {}

    BOOL Next(DWORD& value)
    {
        if (RunLeft == 0 && !NextRun())
            return FALSE;
        RunLeft--;
        if (!Packed)
        {
            value = RunValue;
            return TRUE;
        }
        size_t bit = (size_t)PackedIndex++ * BitWidth;
        DWORD v = 0;
        for (int i = 0; i < BitWidth; i++, bit++)
            v |= (DWORD)((PackedData[bit >> 3] >> (bit & 7)) & 1) << i;
        value = v;
        return TRUE;
    }

private:
    BOOL NextRun()
    {
        unsigned __int64 header = 0;
        for (int shift = 0;; shift += 7)
        {
            if (P >= End || shift > 35)
                return FALSE;
            BYTE b = *P++;
            header |= (unsigned __int64)(b & 0x7F) << shift;
            if ((b & 0x80) == 0)
                break;
        }
        if (header & 1) // bit-packed groups of 8 values
        {
            unsigned __int64 groups = header >> 1;
            unsigned __int64 bytes = groups * BitWidth;
            if (groups == 0 || bytes > (unsigned __int64)(End - P))
                return FALSE;
            Packed = TRUE;
            PackedData = P;
            PackedIndex = 0;
            RunLeft = (DWORD)min(groups * 8, (unsigned __int64)0xFFFFFFFF);
            P += bytes;
        }
        else
        {
            unsigned __int64 count = header >> 1;
            int bytes = (BitWidth + 7) / 8;
            if (count == 0 || bytes > End - P)
                return FALSE;
            DWORD v = 0;
            for (int i = 0; i < bytes; i++)
                v |= (DWORD)P[i] << (8 * i);
            P += bytes;
            Packed = FALSE;
            RunValue = v;
            RunLeft = (DWORD)min(count, (unsigned __int64)0xFFFFFFFF);
        }
        return TRUE;
    }
};

static int BitWidthFor(int maxValue)
{
    int w = 0;
    while (maxValue > 0)
    {
        w++;
        maxValue >>= 1;
    }
    return w;
}

// DELTA_BINARY_PACKED; returns the position after the encoded data, or NULL
static const BYTE* DecodeDeltaBinaryPacked(const BYTE* p, const BYTE* end, size_t maxValues, std::vector<__int64>& out)
{
    CThrift t(p, end); // for varints
    unsigned __int64 blockSize = t.Varint();
    unsigned __int64 miniblocks = t.Varint();
    unsigned __int64 total = t.Varint();
    __int64 first = t.I64();
    // The header comes from the file: bound it so that the miniblock size below (perMiniblock * 64 bits
    // at most) cannot overflow and the bounds checks stay exact. Writers use small blocks (128 values).
    if (!t.Ok || blockSize == 0 || blockSize > PQ_MAX_DELTA_BLOCK || miniblocks == 0 || miniblocks > blockSize / 32 ||
        blockSize % 128 != 0 || (blockSize / miniblocks) % 32 != 0 || total > maxValues)
        return NULL;
    unsigned __int64 perMiniblock = blockSize / miniblocks;
    out.reserve(out.size() + (size_t)total);
    if (total == 0)
        return t.P;
    out.push_back(first);
    unsigned __int64 remaining = total - 1;
    unsigned __int64 last = (unsigned __int64)first;
    while (remaining > 0)
    {
        unsigned __int64 minDelta = (unsigned __int64)t.I64();
        if (!t.Ok || (unsigned __int64)(t.End - t.P) < miniblocks)
            return NULL;
        const BYTE* widths = t.P;
        t.P += miniblocks;
        for (unsigned __int64 m = 0; m < miniblocks && remaining > 0; m++)
        {
            int w = widths[m];
            if (w > 64)
                return NULL;
            unsigned __int64 bytes = perMiniblock * w / 8;
            if (bytes > (unsigned __int64)(t.End - t.P))
                return NULL;
            size_t bit = 0;
            for (unsigned __int64 k = 0; k < perMiniblock && remaining > 0; k++)
            {
                unsigned __int64 delta = 0;
                for (int i = 0; i < w; i++, bit++)
                    delta |= (unsigned __int64)((t.P[bit >> 3] >> (bit & 7)) & 1) << i;
                last = last + minDelta + delta; // wraps like the writer's arithmetic
                out.push_back((__int64)last);
                remaining--;
            }
            t.P += bytes;
        }
    }
    return t.P;
}

struct CPageDecoder
{
    CParquetState* S;
    const CPqLeaf& Leaf;
    CPqColumn& Col;

    CPageDecoder(CParquetState* s, const CPqLeaf& leaf, CPqColumn& col) : S(s), Leaf(leaf), Col(col) {}

    BOOL AddBytes(CPqValues& v, const BYTE* data, size_t len)
    {
        if (Col.Bytes.size() + len > 0xFFFFFFF0)
            return FALSE;
        v.Off.push_back((DWORD)Col.Bytes.size());
        v.Len.push_back((DWORD)len);
        Col.Bytes.append((const char*)data, len);
        return TRUE;
    }

    // PLAIN encoding of 'count' values
    BOOL DecodePlain(const BYTE* p, const BYTE* end, size_t count, CPqValues& v)
    {
        size_t avail = end - p;
        switch (Leaf.Physical)
        {
        case ptBoolean:
            if ((count + 7) / 8 > avail)
                return FALSE;
            for (size_t i = 0; i < count; i++)
                v.I.push_back((p[i >> 3] >> (i & 7)) & 1);
            return TRUE;
        case ptInt32:
            if (count > avail / 4)
                return FALSE;
            for (size_t i = 0; i < count; i++)
                v.I.push_back((int)Le32(p + 4 * i));
            return TRUE;
        case ptInt64:
            if (count > avail / 8)
                return FALSE;
            for (size_t i = 0; i < count; i++)
                v.I.push_back((__int64)Le64(p + 8 * i));
            return TRUE;
        case ptFloat:
            if (count > avail / 4)
                return FALSE;
            for (size_t i = 0; i < count; i++)
            {
                float f;
                memcpy(&f, p + 4 * i, 4);
                v.D.push_back(f);
            }
            return TRUE;
        case ptDouble:
            if (count > avail / 8)
                return FALSE;
            for (size_t i = 0; i < count; i++)
            {
                double d;
                memcpy(&d, p + 8 * i, 8);
                v.D.push_back(d);
            }
            return TRUE;
        case ptInt96:
        case ptFixedLenByteArray:
        {
            size_t size = Leaf.Physical == ptInt96 ? 12 : (size_t)Leaf.TypeLength;
            if (size == 0 || count > avail / size)
                return FALSE;
            for (size_t i = 0; i < count; i++)
                if (!AddBytes(v, p + size * i, size))
                    return FALSE;
            return TRUE;
        }
        case ptByteArray:
            for (size_t i = 0; i < count; i++)
            {
                if (end - p < 4)
                    return FALSE;
                DWORD len = Le32(p);
                p += 4;
                if (len > (size_t)(end - p) || !AddBytes(v, p, len))
                    return FALSE;
                p += len;
            }
            return TRUE;
        }
        return FALSE;
    }

    BOOL DecodeDictionaryIndices(const BYTE* p, const BYTE* end, size_t count)
    {
        if (p >= end)
            return count == 0;
        int width = *p++;
        if (width > 32)
            return FALSE;
        CRleDecoder rle(p, end, width);
        CPqValues& d = Col.Dictionary;
        size_t dictSize = d.Count(Leaf.Physical);
        for (size_t i = 0; i < count; i++)
        {
            DWORD index;
            if (!rle.Next(index) || index >= dictSize)
                return FALSE;
            switch (Leaf.Physical)
            {
            case ptFloat:
            case ptDouble:
                Col.Values.D.push_back(d.D[index]);
                break;
            case ptByteArray:
            case ptFixedLenByteArray:
            case ptInt96:
                Col.Values.Off.push_back(d.Off[index]); // the bytes are shared with the dictionary
                Col.Values.Len.push_back(d.Len[index]);
                break;
            default:
                Col.Values.I.push_back(d.I[index]);
            }
        }
        return TRUE;
    }

    BOOL DecodeValues(int encoding, const BYTE* p, const BYTE* end, size_t count, std::wstring& error)
    {
        CPqValues& v = Col.Values;
        switch (encoding)
        {
        case enPlain:
            return DecodePlain(p, end, count, v);

        case enPlainDictionary:
        case enRleDictionary:
            return DecodeDictionaryIndices(p, end, count);

        case enRle: // booleans: 4-byte length, then bit width 1
        {
            if (Leaf.Physical != ptBoolean || end - p < 4)
                break;
            DWORD len = Le32(p);
            p += 4;
            if (len > (size_t)(end - p))
                return FALSE;
            CRleDecoder rle(p, p + len, 1);
            for (size_t i = 0; i < count; i++)
            {
                DWORD b;
                if (!rle.Next(b))
                    return FALSE;
                v.I.push_back(b);
            }
            return TRUE;
        }

        case enDeltaBinaryPacked:
        {
            if (Leaf.Physical != ptInt32 && Leaf.Physical != ptInt64)
                break;
            std::vector<__int64> values;
            if (DecodeDeltaBinaryPacked(p, end, count, values) == NULL || values.size() < count)
                return FALSE;
            for (size_t i = 0; i < count; i++)
                v.I.push_back(Leaf.Physical == ptInt32 ? LowInt32((unsigned __int64)values[i]) : values[i]);
            return TRUE;
        }

        case enDeltaLengthByteArray:
        {
            if (Leaf.Physical != ptByteArray)
                break;
            std::vector<__int64> lengths;
            p = DecodeDeltaBinaryPacked(p, end, count, lengths);
            if (p == NULL || lengths.size() < count)
                return FALSE;
            for (size_t i = 0; i < count; i++)
            {
                if (lengths[i] < 0 || (unsigned __int64)lengths[i] > (unsigned __int64)(end - p) ||
                    !AddBytes(v, p, (size_t)lengths[i]))
                    return FALSE;
                p += lengths[i];
            }
            return TRUE;
        }

        case enDeltaByteArray:
        {
            if (Leaf.Physical != ptByteArray && Leaf.Physical != ptFixedLenByteArray)
                break;
            std::vector<__int64> prefixes, lengths;
            p = DecodeDeltaBinaryPacked(p, end, count, prefixes);
            if (p == NULL || prefixes.size() < count)
                return FALSE;
            p = DecodeDeltaBinaryPacked(p, end, count, lengths);
            if (p == NULL || lengths.size() < count)
                return FALSE;
            std::string previous, value;
            for (size_t i = 0; i < count; i++)
            {
                if (prefixes[i] < 0 || (unsigned __int64)prefixes[i] > previous.size() || lengths[i] < 0 ||
                    (unsigned __int64)lengths[i] > (unsigned __int64)(end - p))
                    return FALSE;
                value.assign(previous, 0, (size_t)prefixes[i]);
                value.append((const char*)p, (size_t)lengths[i]);
                p += lengths[i];
                if (!AddBytes(v, (const BYTE*)value.data(), value.size()))
                    return FALSE;
                previous.swap(value);
            }
            return TRUE;
        }

        case enByteStreamSplit:
        {
            size_t size = Leaf.Physical == ptFloat || Leaf.Physical == ptInt32    ? 4
                          : Leaf.Physical == ptDouble || Leaf.Physical == ptInt64 ? 8
                          : Leaf.Physical == ptFixedLenByteArray                  ? (size_t)Leaf.TypeLength
                                                                                  : 0;
            if (size == 0 || size > 64)
                break;
            if (count > (size_t)(end - p) / size)
                return FALSE;
            std::vector<BYTE> plain(count * size);
            for (size_t i = 0; i < count; i++)
                for (size_t k = 0; k < size; k++)
                    plain[i * size + k] = p[k * count + i];
            return DecodePlain(plain.data(), plain.data() + plain.size(), count, v);
        }
        }
        char text[100];
        _snprintf_s(text, _TRUNCATE, LoadStr(IDS_PARQUET_UNSUPPORTED_ENCODING), encoding);
        error = AnsiToWideP(text);
        return FALSE;
    }

    static std::wstring AnsiToWideP(const char* s)
    {
        std::wstring out;
        int n = MultiByteToWideChar(CP_ACP, 0, s, -1, NULL, 0);
        if (n > 1)
        {
            out.resize(n - 1);
            MultiByteToWideChar(CP_ACP, 0, s, -1, &out[0], n);
        }
        return out;
    }
};

//****************************************************************************
//
// CParserInterfaceParquet
//

static std::wstring AnsiToWideQ(const char* s) { return CPageDecoder::AnsiToWideP(s); }

static std::wstring Utf8ToWideQ(const char* s, size_t len)
{
    std::wstring out;
    if (len == 0)
        return out;
    int n = MultiByteToWideChar(CP_UTF8, 0, s, (int)len, NULL, 0);
    if (n > 0)
    {
        out.resize(n);
        MultiByteToWideChar(CP_UTF8, 0, s, (int)len, &out[0], n);
    }
    return out;
}

static BOOL ReadFileAtQ(HANDLE file, unsigned __int64 offset, void* buffer, DWORD size)
{
    OVERLAPPED ov;
    memset(&ov, 0, sizeof(ov));
    ov.Offset = (DWORD)(offset & 0xFFFFFFFFu);
    ov.OffsetHigh = (DWORD)(offset >> 32);
    DWORD read = 0;
    return ReadFile(file, buffer, size, &read, &ov) && read == size;
}

CParserInterfaceParquet::CParserInterfaceParquet(CSalamanderZLIBAbstract* zlib)
{
    S = new CParquetState;
    S->ZLib = zlib;
    S->Zstd = NULL;
    S->File = INVALID_HANDLE_VALUE;
    S->FileName[0] = 0;
    S->FileSize = 0;
    S->RowCount = 0;
    S->LoadedGroup = -1;
    S->CLocale = _create_locale(LC_NUMERIC, "C");
}

CParserInterfaceParquet::~CParserInterfaceParquet()
{
    CloseFile();
    if (S->CLocale != NULL)
        _free_locale(S->CLocale);
    delete S;
}

BOOL CParserInterfaceParquet::IsParquetFile(const char* fileName, const BYTE* header, int headerLen, BOOL* parquetExtension)
{
    const char* ext = strrchr(fileName, '.');
    *parquetExtension = ext != NULL && strchr(ext, '\\') == NULL && _stricmp(ext, ".parquet") == 0;
    return headerLen >= 4 && memcmp(header, "PAR1", 4) == 0;
}

const char* CParserInterfaceParquet::GetLastErrorText()
{
    return S->LastError.empty() ? NULL : S->LastError.c_str();
}

void CParserInterfaceParquet::CloseFile()
{
    if (S->File != INVALID_HANDLE_VALUE)
        CloseHandle(S->File);
    S->File = INVALID_HANDLE_VALUE;
    if (S->Zstd != NULL)
        ZSTD_freeDCtx(S->Zstd);
    S->Zstd = NULL;
    S->FileName[0] = 0;
    S->FileSize = 0;
    S->CreatedBy.clear();
    S->Leaves.clear();
    S->RowGroups.clear();
    S->RowGroupStart.clear();
    S->RowCount = 0;
    S->TextMax.clear();
    S->LoadedGroup = -1;
    S->Columns.clear();
    S->RowCells.clear();
}

static CParserStatusEnum ParquetError(CParquetState* s, const char* reason)
{
    char text[600];
    _snprintf_s(text, _TRUNCATE, LoadStr(IDS_ERR_PARQUET), reason);
    s->LastError = text;
    return psParserError;
}

CParserStatusEnum
CParserInterfaceParquet::OpenFile(const char* fileName)
{
    CloseFile();
    S->LastError.clear();

    S->File = CreateFileW(AnsiToWideQ(fileName).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                          OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (S->File == INVALID_HANDLE_VALUE)
        return (CParserStatusEnum)(GetLastError() | psSystemError);
    LARGE_INTEGER size;
    if (!GetFileSizeEx(S->File, &size))
    {
        CParserStatusEnum status = (CParserStatusEnum)(GetLastError() | psSystemError);
        CloseFile();
        return status;
    }
    S->FileSize = (unsigned __int64)size.QuadPart;

    // footer: <metadata> <4-byte length> "PAR1"
    BYTE tail[8];
    if (S->FileSize < 12 || !ReadFileAtQ(S->File, S->FileSize - 8, tail, 8) || memcmp(tail + 4, "PAR1", 4) != 0)
    {
        CloseFile();
        return ParquetError(S, "the file is incomplete (no footer)");
    }
    DWORD footerLen = Le32(tail);
    if (footerLen == 0 || footerLen > PQ_MAX_FOOTER || footerLen > S->FileSize - 12)
    {
        CloseFile();
        return ParquetError(S, "damaged footer");
    }
    std::vector<BYTE> footer(footerLen);
    if (!ReadFileAtQ(S->File, S->FileSize - 8 - footerLen, footer.data(), footerLen))
    {
        CloseFile();
        return ParquetError(S, "cannot read the footer");
    }

    // FileMetaData
    CThrift t(footer.data(), footer.data() + footer.size());
    std::vector<CSchemaElement> schema;
    unsigned __int64 numRows = 0;
    int type, id = 0;
    while (t.Field(type, id))
    {
        if (id == 2 && type == ttList)
        {
            int elem;
            DWORD count;
            if (!t.ListHeader(elem, count) || elem != ttStruct || count > PQ_MAX_SCHEMA_ELEMENTS)
            {
                t.Ok = FALSE;
                break;
            }
            schema.resize(count);
            for (DWORD i = 0; i < count && t.Ok; i++)
                ReadSchemaElement(t, schema[i]);
        }
        else if (id == 3)
            numRows = (unsigned __int64)t.I64();
        else if (id == 4 && type == ttList)
        {
            int elem;
            DWORD count;
            if (!t.ListHeader(elem, count) || elem != ttStruct)
            {
                t.Ok = FALSE;
                break;
            }
            S->RowGroups.resize(count);
            for (DWORD i = 0; i < count && t.Ok; i++)
                ReadRowGroup(t, S->RowGroups[i]);
        }
        else if (id == 6 && type == ttBinary)
            S->CreatedBy = t.String();
        else
            t.Skip(type);
    }
    if (!t.Ok || schema.empty())
    {
        CloseFile();
        return ParquetError(S, "damaged metadata");
    }

    // leaf columns: walk the schema tree (depth-first list; element 0 is the root)
    struct CLevel
    {
        int Remaining;
        int Def, Rep;
        std::string Prefix;
        std::vector<int> RepDef; // definition levels of the repeated nodes on the path
    };
    std::vector<CLevel> stack;
    stack.push_back({schema[0].NumChildren, 0, 0, "", std::vector<int>()});
    for (size_t i = 1; i < schema.size() && !stack.empty(); i++)
    {
        const CSchemaElement& e = schema[i];
        CLevel& parent = stack.back();
        int def = parent.Def + (e.Repetition != 0 ? 1 : 0);
        int rep = parent.Rep + (e.Repetition == 2 ? 1 : 0);
        std::string name = parent.Prefix.empty() ? e.Name : parent.Prefix + "." + e.Name;
        std::vector<int> repDef = parent.RepDef;
        if (e.Repetition == 2)
            repDef.push_back(def);
        parent.Remaining--;
        if (rep > 16) // deeper nesting than any real schema: not shown
        {
            CloseFile();
            return ParquetError(S, "the schema is nested too deeply");
        }
        if (e.NumChildren > 0)
            stack.push_back({e.NumChildren, def, rep, name, repDef});
        else
        {
            CPqLeaf leaf;
            leaf.Name = Utf8ToWideQ(name.data(), name.size());
            leaf.Physical = e.Type;
            leaf.TypeLength = e.TypeLength;
            leaf.Logical = e.Logical;
            leaf.Scale = e.Scale;
            leaf.TimeUnit = e.TimeUnit;
            leaf.IntBits = e.IntBits;
            leaf.MaxDef = def;
            leaf.MaxRep = rep;
            leaf.RepDef = repDef;
            if (!e.LogicalSet) // older files: converted types
            {
                switch (e.Converted)
                {
                case 0:  // UTF8
                case 4:  // ENUM
                case 19: // JSON
                    leaf.Logical = lkString;
                    break;
                case 5:
                    leaf.Logical = lkDecimal;
                    break;
                case 6:
                    leaf.Logical = lkDate;
                    break;
                case 7: // TIME_MILLIS
                case 8: // TIME_MICROS
                    leaf.Logical = lkTime;
                    leaf.TimeUnit = e.Converted - 7;
                    break;
                case 9:  // TIMESTAMP_MILLIS
                case 10: // TIMESTAMP_MICROS
                    leaf.Logical = lkTimestamp;
                    leaf.TimeUnit = e.Converted - 9;
                    break;
                case 11: // UINT_8 .. UINT_64
                case 12:
                case 13:
                case 14:
                    leaf.Logical = lkUnsigned;
                    leaf.IntBits = 8 << (e.Converted - 11);
                    break;
                case 20:
                    leaf.Logical = lkBinary;
                    break;
                }
            }
            S->Leaves.push_back(leaf);
        }
        while (!stack.empty() && stack.back().Remaining <= 0 && stack.size() > 1)
            stack.pop_back();
    }
    if (S->Leaves.empty())
    {
        CloseFile();
        return psNoTables;
    }

    // row groups: every one must describe every leaf column
    S->RowGroupStart.push_back(0);
    for (const CPqRowGroup& g : S->RowGroups)
    {
        if (g.Chunks.size() != S->Leaves.size())
        {
            CloseFile();
            return ParquetError(S, "the row groups do not match the schema");
        }
        S->RowGroupStart.push_back(S->RowGroupStart.back() + g.NumRows);
    }
    unsigned __int64 total = S->RowGroupStart.back();
    if (numRows != 0 && numRows < total)
        total = numRows;
    S->RowCount = (DWORD)min(total, (unsigned __int64)0xFFFFFFFE);
    lstrcpyn(S->FileName, fileName, MAX_PATH);

    // column widths from the first rows
    S->TextMax.assign(S->Leaves.size(), 0);
    DWORD sample = min(S->RowCount, (DWORD)200);
    for (DWORD r = 0; r < sample; r++)
    {
        if (FetchRecord(r) != psOK)
            break;
        for (size_t c = 0; c < S->Leaves.size(); c++)
            S->TextMax[c] = max(S->TextMax[c], (int)min(S->RowCells[c].size(), (size_t)50));
    }
    return psOK;
}

// decompresses a page into 'out' (uncompressedSize bytes)
static BOOL Decompress(CParquetState* s, int codec, const BYTE* src, size_t srcLen, size_t uncompressedSize,
                       std::vector<BYTE>& out, std::wstring& error)
{
    out.resize(uncompressedSize);
    switch (codec)
    {
    case ccUncompressed:
        if (srcLen < uncompressedSize)
            return FALSE;
        if (uncompressedSize > 0)
            memcpy(out.data(), src, uncompressedSize);
        return TRUE;
    case ccSnappy:
        return SnappyDecompress(src, srcLen, out.data(), uncompressedSize);
    case ccLz4Raw:
    {
        size_t written = 0;
        return Lz4BlockDecompress(src, srcLen, out.data(), uncompressedSize, &written) && written == uncompressedSize;
    }
    case ccZstd:
    {
        if (s->Zstd == NULL)
            s->Zstd = ZSTD_createDCtx();
        if (s->Zstd == NULL)
            return FALSE;
        size_t r = ZSTD_decompressDCtx(s->Zstd, out.data(), uncompressedSize, src, srcLen);
        return !ZSTD_isError(r) && r == uncompressedSize;
    }
    case ccGzip:
    {
        if (s->ZLib == NULL || srcLen > 0xFFFFFFFF || uncompressedSize > 0xFFFFFFFF)
            return FALSE;
        CSalZLIB z;
        if (s->ZLib->InflateInit2(&z, 15 + 16) != SAL_Z_OK) // gzip header
            return FALSE;
        z.next_in = (BYTE*)src;
        z.avail_in = (UINT)srcLen;
        z.next_out = out.data();
        z.avail_out = (UINT)uncompressedSize;
        int rc = s->ZLib->Inflate(&z, SAL_Z_FINISH);
        BOOL ok = (rc == SAL_Z_STREAM_END || rc == SAL_Z_OK) && z.avail_out == 0;
        s->ZLib->InflateEnd(&z);
        return ok;
    }
    }
    char text[100];
    _snprintf_s(text, _TRUNCATE, LoadStr(IDS_PARQUET_UNSUPPORTED_CODEC), CodecName(codec));
    error = AnsiToWideQ(text);
    return FALSE;
}

static std::wstring FormatValue(CParquetState* s, const CPqLeaf& leaf, const CPqColumn& col, size_t index, BOOL* isText = NULL);

#define PQ_MAX_NESTED_ROW_TEXT 4096  // bytes of text kept per row of a nested column
#define PQ_MAX_PAGE_SLOTS (1u << 26) // level entries in one data page

// Builds the text of each row of a nested column from its repetition and definition levels (record
// assembly for one leaf column): lists as [a, b], an empty list as [], a missing list or element as
// null, strings quoted as in JSON. A row whose top-level list is missing is shown as an empty cell.
// Map keys and map values are separate leaf columns, so each shows as a list.
struct CNestedBuilder
{
    CParquetState* S;
    const CPqLeaf& Leaf;
    CPqColumn& Col;
    unsigned __int64 Rows;
    __int64 Row;      // current row, -1 before the first
    std::string Text; // text of the current row (UTF-8)
    int Open;         // lists opened in Text
    size_t NextValue; // next decoded value of the column
    BOOL Truncated;

    CNestedBuilder(CParquetState* s, const CPqLeaf& leaf, CPqColumn& col, unsigned __int64 rows)
        : S(s), Leaf(leaf), Col(col), Rows(rows), Row(-1), Open(0), NextValue(0), Truncated(FALSE)
    {
        Col.NestedOff.assign((size_t)rows, 0);
        Col.NestedLen.assign((size_t)rows, 0);
    }

    void Append(const char* s, size_t len)
    {
        if (Truncated)
            return;
        if (Text.size() + len > PQ_MAX_NESTED_ROW_TEXT)
        {
            Truncated = TRUE;
            return;
        }
        Text.append(s, len);
    }
    void Append(const char* s) { Append(s, strlen(s)); }

    void AppendValue()
    {
        BOOL isText = FALSE;
        std::wstring w = FormatValue(S, Leaf, Col, NextValue++, &isText);
        std::string u;
        int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), NULL, 0, NULL, NULL);
        if (n > 0)
        {
            u.resize(n);
            WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &u[0], n, NULL, NULL);
        }
        if (!isText)
        {
            Append(u.data(), u.size());
            return;
        }
        std::string q = "\"";
        for (char c : u)
        {
            BYTE b = (BYTE)c;
            if (c == '"' || c == '\\')
            {
                q += '\\';
                q += c;
            }
            else if (c == '\n')
                q += "\\n";
            else if (c == '\r')
                q += "\\r";
            else if (c == '\t')
                q += "\\t";
            else if (c == '\b')
                q += "\\b";
            else if (c == '\f')
                q += "\\f";
            else if (b < 0x20)
            {
                char esc[8];
                _snprintf_s(esc, _TRUNCATE, "\\u%04x", b);
                q += esc;
            }
            else
                q += c;
        }
        q += '"';
        Append(q.data(), q.size());
    }

    // stores the finished row; returns FALSE if the text no longer fits the column's storage
    BOOL FinishRow()
    {
        if (Row < 0 || (unsigned __int64)Row >= Rows)
            return TRUE;
        while (Open > 0)
        {
            Append("]");
            Open--;
        }
        if (Text == "null")
            Text.clear(); // the list itself is missing: an empty cell, as for other columns
        if (Truncated)
            Text += "\xE2\x80\xA6"; // ellipsis
        if (Col.NestedText.size() + Text.size() > 0xFFFFFFF0)
            return FALSE;
        Col.NestedOff[(size_t)Row] = (DWORD)Col.NestedText.size();
        Col.NestedLen[(size_t)Row] = (DWORD)Text.size();
        Col.NestedText += Text;
        return TRUE;
    }

    // one value slot with repetition level r and definition level d; FALSE if the levels are invalid
    BOOL Slot(DWORD r, DWORD d, size_t valueCount)
    {
        if (r == 0)
        {
            if (!FinishRow())
                return FALSE;
            Row++;
            Text.clear();
            Open = 0;
            Truncated = FALSE;
        }
        else
        {
            if (Row < 0 || (int)r > Open)
                return FALSE; // a continuation must follow a started row and an open list
            while (Open > (int)r)
            {
                Append("]");
                Open--;
            }
            Append(", ");
        }
        for (int j = Open + 1; j <= Leaf.MaxRep; j++)
        {
            int repDef = Leaf.RepDef[j - 1];
            if ((int)d >= repDef)
            {
                Append("[");
                Open = j;
            }
            else
            {
                Append((int)d >= repDef - 1 ? "[]" : "null"); // empty list, or the list is missing
                return TRUE;
            }
        }
        if ((int)d == Leaf.MaxDef)
        {
            if (NextValue >= valueCount)
                return FALSE;
            AppendValue();
        }
        else
            Append("null");
        return TRUE;
    }
};

// takes a level stream prefixed by its 4-byte length (data page v1)
static BOOL TakeLengthPrefixed(const BYTE*& p, const BYTE* end, const BYTE*& data, const BYTE*& dataEnd)
{
    if (end - p < 4)
        return FALSE;
    DWORD len = Le32(p);
    p += 4;
    if (len > (size_t)(end - p))
        return FALSE;
    data = p;
    dataEnd = p + len;
    p += len;
    return TRUE;
}

// reads one column chunk of a row group into 'col'
static BOOL LoadColumnChunk(CParquetState* s, const CPqLeaf& leaf, const CPqChunk& chunk, unsigned __int64 rows,
                            CPqColumn& col, unsigned __int64& memory)
{
    std::wstring error;
    col.RowValue.assign((size_t)rows, 0);
    if (chunk.External)
    {
        col.Error = AnsiToWideQ(LoadStr(IDS_PARQUET_EXTERNAL));
        return FALSE;
    }
    unsigned __int64 start = chunk.DataPageOffset;
    if (chunk.DictionaryPageOffset > 0 && chunk.DictionaryPageOffset < start)
        start = chunk.DictionaryPageOffset;
    if (chunk.CompressedSize > PQ_MAX_CHUNK || start > s->FileSize || chunk.CompressedSize > s->FileSize - start)
    {
        col.Error = AnsiToWideQ(LoadStr(IDS_PARQUET_DAMAGED));
        return FALSE;
    }
    std::vector<BYTE> data((size_t)chunk.CompressedSize);
    if (!data.empty() && !ReadFileAtQ(s->File, start, data.data(), (DWORD)data.size()))
    {
        col.Error = AnsiToWideQ(LoadStr(IDS_PARQUET_DAMAGED));
        return FALSE;
    }

    CPageDecoder dec(s, leaf, col);
    CNestedBuilder nested(s, leaf, col, leaf.MaxRep > 0 ? rows : 0);
    const BYTE* p = data.data();
    const BYTE* end = p + data.size();
    size_t row = 0; // rows filled so far (flat columns)
    std::vector<BYTE> page;
    while (p < end && row < rows)
    {
        // page header
        CThrift t(p, end);
        int pageType = -1, uncompressed = -1, compressed = -1;
        int numValues = 0, encoding = 0, defEncoding = enRle, numNulls = 0, defLen = 0, repLen = 0;
        BOOL v2 = FALSE, isCompressed = TRUE, dictionary = FALSE;
        int type, id = 0;
        while (t.Field(type, id))
        {
            switch (id)
            {
            case 1:
                pageType = t.I32();
                break;
            case 2:
                uncompressed = t.I32();
                break;
            case 3:
                compressed = t.I32();
                break;
            case 5: // data page v1
            case 7: // dictionary page
            case 8: // data page v2
            {
                if (type != ttStruct)
                {
                    t.Skip(type);
                    break;
                }
                v2 = id == 8;
                dictionary = id == 7;
                int ft, fid = 0;
                while (t.Field(ft, fid))
                {
                    if (fid == 1)
                        numValues = t.I32();
                    else if (id == 5 && fid == 2)
                        encoding = t.I32();
                    else if (id == 5 && fid == 3)
                        defEncoding = t.I32();
                    else if (id == 7 && fid == 2)
                        encoding = t.I32();
                    else if (id == 8 && fid == 2)
                        numNulls = t.I32();
                    else if (id == 8 && fid == 4)
                        encoding = t.I32();
                    else if (id == 8 && fid == 5)
                        defLen = t.I32();
                    else if (id == 8 && fid == 6)
                        repLen = t.I32();
                    else if (id == 8 && fid == 7 && (ft == ttTrue || ft == ttFalse))
                        isCompressed = t.BoolField(ft);
                    else
                        t.Skip(ft);
                }
                break;
            }
            default:
                t.Skip(type);
            }
        }
        if (!t.Ok || compressed < 0 || uncompressed < 0 || numValues < 0 || (size_t)compressed > (size_t)(end - t.P) ||
            (unsigned __int64)uncompressed > PQ_MAX_PAGE || defLen < 0 || repLen < 0)
        {
            col.Error = AnsiToWideQ(LoadStr(IDS_PARQUET_DAMAGED));
            return FALSE;
        }
        const BYTE* pageData = t.P;
        p = t.P + compressed;

        if (pageType == 2 && dictionary) // DICTIONARY_PAGE
        {
            if (!Decompress(s, chunk.Codec, pageData, compressed, uncompressed, page, error))
                break;
            if (encoding != enPlain && encoding != enPlainDictionary)
            {
                error = AnsiToWideQ(LoadStr(IDS_PARQUET_DAMAGED));
                break;
            }
            col.Dictionary = CPqValues();
            if (!dec.DecodePlain(page.data(), page.data() + page.size(), numValues, col.Dictionary))
            {
                error = AnsiToWideQ(LoadStr(IDS_PARQUET_DAMAGED));
                break;
            }
            memory += page.size();
            continue;
        }
        if (pageType != 0 && pageType != 3) // index pages and others
            continue;

        // levels and values
        const BYTE* repLevels = NULL;
        const BYTE* repLevelsEnd = NULL;
        const BYTE* levels = NULL;
        const BYTE* levelsEnd = NULL;
        const BYTE* values;
        const BYTE* valuesEnd;
        if (!v2)
        {
            if (!Decompress(s, chunk.Codec, pageData, compressed, uncompressed, page, error))
                break;
            // repetition levels, then definition levels, each prefixed by its length; then the values
            const BYTE* q = page.data();
            const BYTE* qEnd = page.data() + page.size();
            if ((leaf.MaxRep > 0 && !TakeLengthPrefixed(q, qEnd, repLevels, repLevelsEnd)) ||
                (leaf.MaxDef > 0 && (defEncoding != enRle || !TakeLengthPrefixed(q, qEnd, levels, levelsEnd))))
            {
                error = AnsiToWideQ(LoadStr(IDS_PARQUET_DAMAGED));
                break;
            }
            values = q;
            valuesEnd = qEnd;
        }
        else
        {
            if ((unsigned __int64)repLen + defLen > (unsigned __int64)compressed || (unsigned __int64)repLen + defLen > (unsigned __int64)uncompressed)
            {
                error = AnsiToWideQ(LoadStr(IDS_PARQUET_DAMAGED));
                break;
            }
            repLevels = pageData;
            repLevelsEnd = pageData + repLen;
            levels = pageData + repLen;
            levelsEnd = levels + defLen;
            const BYTE* body = levelsEnd;
            size_t bodyLen = compressed - repLen - defLen;
            size_t bodyUncompressed = uncompressed - repLen - defLen;
            if (isCompressed)
            {
                if (!Decompress(s, chunk.Codec, body, bodyLen, bodyUncompressed, page, error))
                    break;
                values = page.data();
                valuesEnd = page.data() + page.size();
            }
            else
            {
                values = body;
                valuesEnd = body + bodyLen;
            }
        }

        if (leaf.MaxRep > 0)
        {
            // nested: one (repetition, definition) level pair per value slot; a repetition level
            // of 0 starts a new row (rows may continue on the next page in data pages v1)
            if ((unsigned)numValues > PQ_MAX_PAGE_SLOTS)
            {
                error = AnsiToWideQ(LoadStr(IDS_PARQUET_TOO_LARGE));
                break;
            }
            size_t slots = (size_t)numValues;
            std::vector<DWORD> repv(slots), defv(slots);
            CRleDecoder repDec(repLevels, repLevelsEnd, BitWidthFor(leaf.MaxRep));
            CRleDecoder defDec(levels, levelsEnd, BitWidthFor(leaf.MaxDef));
            size_t present = 0;
            BOOL ok = TRUE;
            for (size_t i = 0; i < slots && ok; i++)
            {
                ok = repDec.Next(repv[i]) && defDec.Next(defv[i]) && repv[i] <= (DWORD)leaf.MaxRep && defv[i] <= (DWORD)leaf.MaxDef;
                if (ok && defv[i] == (DWORD)leaf.MaxDef)
                    present++;
            }
            if (!ok)
            {
                error = AnsiToWideQ(LoadStr(IDS_PARQUET_DAMAGED));
                break;
            }
            if (!dec.DecodeValues(encoding, values, valuesEnd, present, error))
            {
                if (error.empty())
                    error = AnsiToWideQ(LoadStr(IDS_PARQUET_DAMAGED));
                break;
            }
            size_t valueCount = col.Values.Count(leaf.Physical);
            for (size_t i = 0; i < slots && ok; i++)
                ok = nested.Slot(repv[i], defv[i], valueCount);
            if (!ok)
            {
                error = AnsiToWideQ(LoadStr(IDS_PARQUET_DAMAGED));
                break;
            }
            memory += present * 8 + page.size();
            if (memory + col.NestedText.size() > PQ_MAX_GROUP_BYTES)
            {
                error = AnsiToWideQ(LoadStr(IDS_PARQUET_TOO_LARGE));
                break;
            }
            continue;
        }

        // definition levels give the nulls of this page
        size_t pageRows = min((size_t)numValues, (size_t)(rows - row));
        size_t present = 0;
        std::vector<BYTE> isPresent(pageRows, 1);
        if (leaf.MaxDef > 0)
        {
            CRleDecoder rle(levels, levelsEnd, BitWidthFor(leaf.MaxDef));
            for (size_t i = 0; i < pageRows; i++)
            {
                DWORD level;
                if (!rle.Next(level))
                {
                    error = AnsiToWideQ(LoadStr(IDS_PARQUET_DAMAGED));
                    break;
                }
                isPresent[i] = level == (DWORD)leaf.MaxDef;
            }
            if (!error.empty())
                break;
        }
        for (size_t i = 0; i < pageRows; i++)
            present += isPresent[i];

        size_t firstValue = col.Values.Count(leaf.Physical);
        if (!dec.DecodeValues(encoding, values, valuesEnd, present, error))
        {
            if (error.empty())
                error = AnsiToWideQ(LoadStr(IDS_PARQUET_DAMAGED));
            break;
        }
        size_t next = firstValue;
        for (size_t i = 0; i < pageRows; i++)
            col.RowValue[row + i] = isPresent[i] ? (DWORD)(++next) : 0;
        row += pageRows;

        memory += pageRows * 4 + present * 8 + page.size();
        if (memory > PQ_MAX_GROUP_BYTES)
        {
            error = AnsiToWideQ(LoadStr(IDS_PARQUET_TOO_LARGE));
            break;
        }
    }
    if (error.empty() && leaf.MaxRep > 0)
    {
        if (!nested.FinishRow())
            error = AnsiToWideQ(LoadStr(IDS_PARQUET_TOO_LARGE));
        // the rows are text now: the decoded values are no longer needed
        col.Values = CPqValues();
        col.Dictionary = CPqValues();
        col.Bytes.clear();
        col.Bytes.shrink_to_fit();
        memory += col.NestedText.size() + col.NestedOff.size() * 8;
    }
    if (!error.empty())
    {
        col.Error = error;
        return FALSE;
    }
    return TRUE;
}

static BOOL LoadRowGroup(CParquetState* s, int group)
{
    if (s->LoadedGroup == group)
        return TRUE;
    s->LoadedGroup = -1;
    s->Columns.clear();
    s->Columns.resize(s->Leaves.size());
    const CPqRowGroup& g = s->RowGroups[group];
    unsigned __int64 memory = 0;
    for (size_t c = 0; c < s->Leaves.size(); c++)
    {
        CPqColumn& col = s->Columns[c];
        col.Nested = s->Leaves[c].MaxRep > 0;
        // the row count comes from the file: it sizes the per-row arrays, so check it first
        if (g.NumRows > PQ_MAX_GROUP_ROWS)
        {
            col.Error = AnsiToWideQ(LoadStr(IDS_PARQUET_TOO_LARGE));
            continue;
        }
        try
        {
            LoadColumnChunk(s, s->Leaves[c], g.Chunks[c], g.NumRows, col, memory); // errors are kept per column
        }
        catch (const std::bad_alloc&)
        {
            col = CPqColumn();
            col.Nested = s->Leaves[c].MaxRep > 0;
            col.Error = AnsiToWideQ(LoadStr(IDS_PARQUET_TOO_LARGE));
        }
    }
    s->LoadedGroup = group;
    return TRUE;
}

DWORD CParserInterfaceParquet::GetRecordCount()
{
    return S->RowCount;
}

DWORD CParserInterfaceParquet::GetFieldCount()
{
    return (DWORD)S->Leaves.size();
}

//****************************************************************************
//
// value formatting
//

static void CivilFromDaysQ(long long z, int* y, int* m, int* d)
{
    z += 719468;
    long long era = (z >= 0 ? z : z - 146096) / 146097;
    long long doe = z - era * 146097;
    long long yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    long long doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    long long mp = (5 * doy + 2) / 153;
    *d = (int)(doy - (153 * mp + 2) / 5 + 1);
    *m = (int)(mp < 10 ? mp + 3 : mp - 9);
    *y = (int)(yoe + era * 400 + (*m <= 2));
}

static long long FloorDiv(long long a, long long b)
{
    long long q = a / b;
    if ((a % b != 0) && ((a < 0) != (b < 0)))
        q--;
    return q;
}

// time of day / timestamp from a count of units (0 ms, 1 us, 2 ns); fraction only if not zero
static std::string FormatTimestamp(long long value, int unit, BOOL withDate)
{
    static const long long perSecond[] = {1000, 1000000, 1000000000};
    static const int digits[] = {3, 6, 9};
    if (unit < 0 || unit > 2)
        unit = 1;
    long long seconds = FloorDiv(value, perSecond[unit]);
    long long fraction = value - seconds * perSecond[unit];
    long long days = FloorDiv(seconds, 86400);
    long long secOfDay = seconds - days * 86400;
    char buf[80];
    int n = 0;
    if (withDate)
    {
        int y, m, d;
        CivilFromDaysQ(days, &y, &m, &d);
        n = _snprintf_s(buf, _TRUNCATE, "%04d-%02d-%02d ", y, m, d);
    }
    else
        secOfDay = value < 0 ? secOfDay : seconds; // a time of day may exceed 24 h only if the data is wrong
    n += _snprintf_s(buf + n, sizeof(buf) - n, _TRUNCATE, "%02lld:%02lld:%02lld", secOfDay / 3600, secOfDay / 60 % 60, secOfDay % 60);
    if (fraction != 0)
        _snprintf_s(buf + n, sizeof(buf) - n, _TRUNCATE, ".%0*lld", digits[unit], fraction);
    return buf;
}

// a big-endian two's complement integer as a decimal number with 'scale' fraction digits
static std::string FormatDecimal(const BYTE* p, size_t len, int scale)
{
    if (len == 0)
        return "0";
    std::vector<BYTE> mag(p, p + len);
    BOOL negative = (mag[0] & 0x80) != 0;
    if (negative) // two's complement -> magnitude
    {
        for (BYTE& b : mag)
            b = (BYTE)(~b & 0xFF);
        for (size_t i = mag.size(); i-- > 0;)
            if (++mag[i] != 0)
                break;
    }
    std::string digits;
    size_t start = 0;
    while (start < mag.size())
    {
        DWORD rem = 0;
        for (size_t i = start; i < mag.size(); i++)
        {
            DWORD cur = (rem << 8) | mag[i];
            mag[i] = (BYTE)(cur / 10);
            rem = cur % 10;
        }
        digits.insert(digits.begin(), (char)('0' + rem));
        while (start < mag.size() && mag[start] == 0)
            start++;
    }
    if (digits.empty())
        digits = "0";
    if (scale > 0)
    {
        if ((int)digits.size() <= scale)
            digits.insert(0, scale - digits.size() + 1, '0');
        digits.insert(digits.size() - scale, ".");
    }
    if (negative && digits.find_first_not_of("0.") != std::string::npos)
        digits.insert(digits.begin(), '-');
    return digits;
}

static std::string FormatDecimal64(__int64 v, int scale)
{
    BYTE be[8];
    for (int i = 0; i < 8; i++)
        be[i] = (BYTE)(((unsigned __int64)v >> (56 - 8 * i)) & 0xFF);
    return FormatDecimal(be, 8, scale);
}

// shortest text that reads back as the same number
static std::string FormatDouble(double v, BOOL isFloat, _locale_t locale)
{
    char buf[64];
    if (v != v)
        return "NaN";
    if (v == HUGE_VAL)
        return "Infinity";
    if (v == -HUGE_VAL)
        return "-Infinity";
    for (int precision = isFloat ? 6 : 15; precision <= 17; precision++)
    {
        _snprintf_s_l(buf, sizeof(buf), _TRUNCATE, "%.*g", locale, precision, v);
        double back = _strtod_l(buf, NULL, locale);
        if (isFloat ? (float)back == (float)v : back == v)
            break;
    }
    return buf;
}

static float HalfToFloat(WORD h)
{
    DWORD sign = (DWORD)(h >> 15) << 31, exp = (h >> 10) & 0x1F, mant = h & 0x3FF;
    DWORD bits;
    if (exp == 0)
    {
        if (mant == 0)
            bits = sign;
        else // subnormal
        {
            exp = 127 - 15 + 1;
            while ((mant & 0x400) == 0)
            {
                mant <<= 1;
                exp--;
            }
            bits = sign | (exp << 23) | ((mant & 0x3FF) << 13);
        }
    }
    else if (exp == 31)
        bits = sign | 0x7F800000 | (mant << 13);
    else
        bits = sign | ((exp - 15 + 127) << 23) | (mant << 13);
    float f;
    memcpy(&f, &bits, 4);
    return f;
}

static std::string Hex(const BYTE* p, size_t len)
{
    static const char digits[] = "0123456789ABCDEF";
    std::string s = "0x";
    for (size_t i = 0; i < len && i < PQ_MAX_HEX_BYTES; i++)
    {
        s += digits[p[i] >> 4];
        s += digits[p[i] & 15];
    }
    if (len > PQ_MAX_HEX_BYTES)
        s += "...";
    return s;
}

static BOOL LooksLikeText(const BYTE* p, size_t len)
{
    for (size_t i = 0; i < len; i++)
        if (p[i] < 0x20 && p[i] != '\t' && p[i] != '\r' && p[i] != '\n')
            return FALSE;
    return len == 0 || MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, (const char*)p, (int)min(len, (size_t)0x7FFFFFFF), NULL, 0) > 0;
}

static std::wstring FormatValue(CParquetState* s, const CPqLeaf& leaf, const CPqColumn& col, size_t index, BOOL* isText)
{
    if (isText != NULL)
        *isText = FALSE;
    std::string text;
    switch (leaf.Physical)
    {
    case ptBoolean:
        text = col.Values.I[index] ? "true" : "false";
        break;
    case ptInt32:
    case ptInt64:
    {
        __int64 v = col.Values.I[index];
        char buf[40];
        switch (leaf.Logical)
        {
        case lkDate:
        {
            int y, m, d;
            CivilFromDaysQ(v, &y, &m, &d);
            _snprintf_s(buf, _TRUNCATE, "%04d-%02d-%02d", y, m, d);
            text = buf;
            break;
        }
        case lkTime:
            text = FormatTimestamp(v, leaf.Physical == ptInt32 ? 0 : leaf.TimeUnit, FALSE);
            break;
        case lkTimestamp:
            text = FormatTimestamp(v, leaf.TimeUnit, TRUE);
            break;
        case lkDecimal:
            text = FormatDecimal64(v, leaf.Scale);
            break;
        case lkUnsigned:
            _snprintf_s(buf, _TRUNCATE, "%llu", leaf.Physical == ptInt32 ? (unsigned __int64)(DWORD)(v & 0xFFFFFFFF) : (unsigned __int64)v);
            text = buf;
            break;
        default:
            _snprintf_s(buf, _TRUNCATE, "%lld", v);
            text = buf;
        }
        break;
    }
    case ptFloat:
    case ptDouble:
        text = FormatDouble(col.Values.D[index], leaf.Physical == ptFloat, s->CLocale);
        break;
    case ptInt96: // legacy timestamp: nanoseconds of the day, then the Julian day
    {
        const BYTE* p = (const BYTE*)col.Bytes.data() + col.Values.Off[index];
        long long nanos = (long long)Le64(p);
        long long julian = (int)Le32(p + 8);
        text = FormatTimestamp((julian - 2440588) * 86400LL * 1000000000LL + nanos, 2, TRUE);
        break;
    }
    case ptByteArray:
    case ptFixedLenByteArray:
    {
        const BYTE* p = (const BYTE*)col.Bytes.data() + col.Values.Off[index];
        size_t len = col.Values.Len[index];
        if (leaf.Logical == lkDecimal)
            text = FormatDecimal(p, len, leaf.Scale);
        else if (leaf.Logical == lkUuid && len == 16)
        {
            std::string h = Hex(p, 16).substr(2);
            for (char& c : h)
                c = (char)tolower((unsigned char)c);
            text = h.substr(0, 8) + "-" + h.substr(8, 4) + "-" + h.substr(12, 4) + "-" + h.substr(16, 4) + "-" + h.substr(20);
        }
        else if (leaf.Logical == lkFloat16 && len == 2)
            text = FormatDouble(HalfToFloat(Le16(p)), TRUE, s->CLocale);
        else if (leaf.Logical == lkString || (leaf.Logical == lkNone && LooksLikeText(p, len)))
        {
            if (isText != NULL)
                *isText = TRUE;
            std::wstring w = Utf8ToWideQ((const char*)p, len);
            if (w.size() > PQ_MAX_CELL_CHARS)
            {
                w.resize(PQ_MAX_CELL_CHARS);
                w += L'\x2026';
            }
            return w;
        }
        else
            text = Hex(p, len);
        break;
    }
    }
    return Utf8ToWideQ(text.data(), text.size());
}

CParserStatusEnum
CParserInterfaceParquet::FetchRecord(DWORD index)
{
    if (index >= S->RowCount)
        return psSeekError;
    // the row group containing the row
    size_t group = std::upper_bound(S->RowGroupStart.begin(), S->RowGroupStart.end(), (unsigned __int64)index) - S->RowGroupStart.begin() - 1;
    if (group >= S->RowGroups.size() || !LoadRowGroup(S, (int)group))
        return psReadError;
    size_t row = (size_t)(index - S->RowGroupStart[group]);

    S->RowCells.assign(S->Leaves.size(), std::wstring());
    for (size_t c = 0; c < S->Leaves.size(); c++)
    {
        const CPqColumn& col = S->Columns[c];
        if (!col.Error.empty())
            S->RowCells[c] = col.Error;
        else if (col.Nested)
        {
            if (row < col.NestedOff.size())
                S->RowCells[c] = Utf8ToWideQ(col.NestedText.data() + col.NestedOff[row], col.NestedLen[row]);
        }
        else if (row < col.RowValue.size() && col.RowValue[row] != 0)
            S->RowCells[c] = FormatValue(S, S->Leaves[c], col, col.RowValue[row] - 1);
    }
    return psOK;
}

const char*
CParserInterfaceParquet::GetCellText(DWORD index, size_t* textLen)
{
    TRACE_E("Invalid call to CParserInterfaceParquet::GetCellText: the parser is Unicode");
    *textLen = 0;
    return "";
}

const wchar_t*
CParserInterfaceParquet::GetCellTextW(DWORD index, size_t* textLen)
{
    if (index >= S->RowCells.size())
    {
        *textLen = 0;
        return L"";
    }
    *textLen = S->RowCells[index].size();
    return S->RowCells[index].c_str();
}

BOOL CParserInterfaceParquet::GetFieldInfo(DWORD index, CFieldInfo* info)
{
    if (index >= S->Leaves.size())
        return FALSE;
    const CPqLeaf& leaf = S->Leaves[index];
    if (info->Name == NULL)
        info->NameMax = (int)((leaf.Name.size() + 1) * sizeof(wchar_t));
    else
        lstrcpynW((LPWSTR)info->Name, leaf.Name.c_str(), info->NameMax / (int)sizeof(wchar_t));
    BOOL numeric = leaf.MaxRep == 0 &&
                   (leaf.Physical == ptInt32 || leaf.Physical == ptInt64 || leaf.Physical == ptFloat ||
                    leaf.Physical == ptDouble || leaf.Physical == ptInt96 || leaf.Logical == lkDecimal || leaf.Logical == lkFloat16);
    info->LeftAlign = !numeric;
    info->TextMax = index < S->TextMax.size() && S->TextMax[index] > 0 ? S->TextMax[index] : -1;
    info->FieldLen = leaf.Physical == ptFixedLenByteArray ? leaf.TypeLength : -1;
    info->Decimals = leaf.Logical == lkDecimal ? leaf.Scale : -1;
    if (info->Type != NULL)
    {
        static const char* const physical[] = {"BOOLEAN", "INT32", "INT64", "INT96", "FLOAT", "DOUBLE", "BYTE_ARRAY", "FIXED_LEN_BYTE_ARRAY"};
        static const char* const logical[] = {"", "STRING", "DECIMAL", "DATE", "TIME", "TIMESTAMP", "UNSIGNED", "UUID", "FLOAT16", "BINARY"};
        const char* p = leaf.Physical >= 0 && leaf.Physical < 8 ? physical[leaf.Physical] : "?";
        const char* list = leaf.MaxRep > 0 ? "LIST " : ""; // inside a list or map
        if (leaf.Logical != lkNone)
            _snprintf_s(info->Type, 100, _TRUNCATE, "%s%s (%s)", list, logical[leaf.Logical], p);
        else
            _snprintf_s(info->Type, 100, _TRUNCATE, "%s%s", list, p);
    }
    return TRUE;
}

static void AppendParquetInfo(HWND hEdit, int labelID, const std::wstring& value)
{
    std::wstring line = AnsiToWideQ(LoadStr(labelID));
    line += L":\t";
    line += value;
    line += L"\r\n";
    SendMessageW(hEdit, EM_REPLACESEL, FALSE, (LPARAM)line.c_str());
}

BOOL CParserInterfaceParquet::GetFileInfo(HWND hEdit)
{
    if (S->File == INVALID_HANDLE_VALUE)
        return FALSE;
    SetWindowText(hEdit, "");
    DWORD tab = 80;
    SendMessage(hEdit, EM_SETTABSTOPS, 1, (LPARAM)&tab);
    SendMessageW(hEdit, EM_REPLACESEL, FALSE, (LPARAM)(AnsiToWideQ(S->FileName) + L"\r\n\r\n").c_str());

    FILETIME fileTime, localTime;
    SYSTEMTIME st;
    if (GetFileTime(S->File, NULL, NULL, &fileTime))
    {
        char buff[200];
        FileTimeToLocalFileTime(&fileTime, &localTime);
        FileTimeToSystemTime(&localTime, &st);
        GetDateFormat(LOCALE_USER_DEFAULT, DATE_LONGDATE, &st, NULL, buff, 100);
        strcat(buff, ", ");
        GetTimeFormat(LOCALE_USER_DEFAULT, LOCALE_NOUSEROVERRIDE, &st, NULL, buff + strlen(buff), 90);
        AppendParquetInfo(hEdit, IDS_FINFO_MODIFIED, AnsiToWideQ(buff));
    }
    char size[100];
    SalGeneral->PrintDiskSize(size, CQuadWord().SetUI64(S->FileSize), 1);
    AppendParquetInfo(hEdit, IDS_FINFO_SIZE, AnsiToWideQ(size));
    AppendParquetInfo(hEdit, IDS_FINFO_FORMAT, AnsiToWideQ(LoadStr(IDS_PARQUET_FORMAT)));
    if (!S->CreatedBy.empty())
        AppendParquetInfo(hEdit, IDS_FINFO_CREATEDBY, Utf8ToWideQ(S->CreatedBy.data(), S->CreatedBy.size()));
    AppendParquetInfo(hEdit, IDS_FINFO_ROWGROUPS, std::to_wstring(S->RowGroups.size()));
    AppendParquetInfo(hEdit, IDS_FINFO_RECCOUNT, std::to_wstring(S->RowCount));
    AppendParquetInfo(hEdit, IDS_FINFO_FIELDCOUNT, std::to_wstring(S->Leaves.size()));
    return TRUE;
}
