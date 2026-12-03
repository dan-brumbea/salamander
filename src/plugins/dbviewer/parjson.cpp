// SPDX-FileCopyrightText: 2026 Open Salamander Authors
// SPDX-License-Identifier: GPL-2.0-or-later

#include "precomp.h"

#include "csvlib/csvlib.h"
#include "parser.h"
#include "dbviewer.rh"
#include "dbviewer.rh2"
#include "lang\lang.rh"

// The input is untrusted: every scan below is bounds-checked and iterative (no recursion), so
// deeply nested or malformed JSON cannot overflow the stack or read past the data.

#define JSON_CHUNK_SIZE (1024 * 1024)           // read size while scanning
#define JSON_READAHEAD_SIZE (1024 * 1024)       // read-ahead when fetching rows
#define JSON_MAX_RECORD_SIZE (64 * 1024 * 1024) // larger records are not parsed (shown truncated as a value)
#define JSON_MAX_CELL_CHARS 32768               // longer cell texts are cut
#define JSON_MAX_NESTED_CHARS 4096              // nested objects/arrays are shown as text up to this length
#define JSON_MAX_TRACKED_SKIPPED_KEYS 10000     // keys beyond JSON_MAX_COLUMNS remembered for counting
#define JSON_MAX_ROWS 0xFFFFFFFE                // the viewer counts rows in a DWORD

//****************************************************************************
//
// JSON helpers
//

static inline BOOL IsJsonSpace(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static const char* SkipSpaces(const char* p, const char* end)
{
    while (p < end && IsJsonSpace(*p))
        p++;
    return p;
}

// p points to the opening quote; returns the position after the closing quote, or NULL
static const char* SkipString(const char* p, const char* end)
{
    for (p++; p < end; p++)
    {
        if (*p == '\\')
            p++; // the escaped character is skipped by the loop increment
        else if (*p == '"')
            return p + 1;
    }
    return NULL;
}

// returns the position after the value starting at p, or NULL if it is not complete
static const char* SkipValue(const char* p, const char* end)
{
    if (p >= end)
        return NULL;
    if (*p == '"')
        return SkipString(p, end);
    if (*p == '{' || *p == '[')
    {
        int depth = 0;
        while (p < end)
        {
            char c = *p;
            if (c == '"')
            {
                p = SkipString(p, end);
                if (p == NULL)
                    return NULL;
                continue;
            }
            if (c == '{' || c == '[')
                depth++;
            else if (c == '}' || c == ']')
            {
                if (--depth == 0)
                    return p + 1;
            }
            p++;
        }
        return NULL;
    }
    // number, true, false, null: up to the next delimiter
    const char* start = p;
    while (p < end && !IsJsonSpace(*p) && *p != ',' && *p != '}' && *p != ']' && *p != ':')
        p++;
    return p > start ? p : NULL;
}

static std::wstring Utf8ToWide(const char* p, size_t len)
{
    std::wstring out;
    if (len == 0)
        return out;
    if (len > 0x7FFFFFFF)
        len = 0x7FFFFFFF;
    int n = MultiByteToWideChar(CP_UTF8, 0, p, (int)len, NULL, 0); // invalid bytes become U+FFFD
    if (n > 0)
    {
        out.resize(n);
        MultiByteToWideChar(CP_UTF8, 0, p, (int)len, &out[0], n);
    }
    return out;
}

static int HexDigit(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

// decodes the content of a JSON string (between the quotes); invalid escapes are kept as they are
static std::wstring DecodeJsonString(const char* p, const char* end, size_t maxChars)
{
    std::wstring out;
    const char* run = p; // start of a run of plain UTF-8 bytes
    while (p < end && out.size() < maxChars)
    {
        if (*p != '\\')
        {
            p++;
            continue;
        }
        out += Utf8ToWide(run, p - run);
        if (p + 1 >= end)
        {
            run = p;
            break;
        }
        char e = p[1];
        p += 2;
        switch (e)
        {
        case 'b':
            out += L'\b';
            break;
        case 'f':
            out += L'\f';
            break;
        case 'n':
            out += L'\n';
            break;
        case 'r':
            out += L'\r';
            break;
        case 't':
            out += L'\t';
            break;
        case 'u':
        {
            int value = 0;
            int i;
            for (i = 0; i < 4 && p + i < end; i++)
            {
                int d = HexDigit(p[i]);
                if (d < 0)
                    break;
                value = value * 16 + d;
            }
            if (i == 4)
            {
                out += (wchar_t)value; // surrogate pairs arrive as two \u escapes
                p += 4;
            }
            else
                out += L"\\u";
            break;
        }
        default: // \" \\ \/ and anything unknown
            out += (wchar_t)(unsigned char)e;
            break;
        }
        run = p;
    }
    if (out.size() < maxChars)
        out += Utf8ToWide(run, end - run);
    if (out.size() > maxChars)
    {
        out.resize(maxChars);
        out += L'\x2026'; // ellipsis
    }
    return out;
}

// text shown in a cell for the JSON value [p, end)
static std::wstring JsonValueToText(const char* p, const char* end)
{
    if (p >= end)
        return std::wstring();
    if (*p == '"')
        return DecodeJsonString(p + 1, end - 1 > p ? end - 1 : p + 1, JSON_MAX_CELL_CHARS);
    if (end - p == 4 && memcmp(p, "null", 4) == 0)
        return std::wstring();
    if (*p == '{' || *p == '[')
    {
        // nested value: shown as compact text on one line
        std::string text;
        const char* q;
        for (q = p; q < end && text.size() < JSON_MAX_NESTED_CHARS; q++)
            text += IsJsonSpace(*q) ? ' ' : *q;
        std::wstring out = Utf8ToWide(text.data(), text.size());
        if (q < end)
            out += L'\x2026';
        return out;
    }
    return Utf8ToWide(p, end - p); // number, true, false
}

// Calls member(keyStart, keyEnd, valueStart, valueEnd) for each member of the object in
// [p, end) (key without quotes, still escaped). Returns FALSE if the data is not a valid object.
template <class CMemberFunc>
static BOOL ParseJsonObject(const char* p, const char* end, CMemberFunc member)
{
    p = SkipSpaces(p, end);
    if (p >= end || *p != '{')
        return FALSE;
    p = SkipSpaces(p + 1, end);
    if (p < end && *p == '}')
        return TRUE;
    while (p < end)
    {
        if (*p != '"')
            return FALSE;
        const char* keyStart = p + 1;
        p = SkipString(p, end);
        if (p == NULL)
            return FALSE;
        const char* keyEnd = p - 1;
        p = SkipSpaces(p, end);
        if (p >= end || *p != ':')
            return FALSE;
        p = SkipSpaces(p + 1, end);
        const char* valueStart = p;
        p = SkipValue(p, end);
        if (p == NULL)
            return FALSE;
        member(keyStart, keyEnd, valueStart, p);
        p = SkipSpaces(p, end);
        if (p < end && *p == ',')
        {
            p = SkipSpaces(p + 1, end);
            continue;
        }
        return p < end && *p == '}';
    }
    return FALSE;
}

static std::wstring AnsiToWide(const char* s)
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

// 0 = other, 1 = .json, 2 = .jsonl / .ndjson
static int GetJsonExtensionKind(const char* fileName)
{
    const char* ext = strrchr(fileName, '.');
    if (ext == NULL || strchr(ext, '\\') != NULL)
        return 0;
    if (_stricmp(ext, ".json") == 0)
        return 1;
    if (_stricmp(ext, ".jsonl") == 0 || _stricmp(ext, ".ndjson") == 0)
        return 2;
    return 0;
}

//****************************************************************************
//
// CParserInterfaceJSON
//

CParserInterfaceJSON::CParserInterfaceJSON()
{
    File = INVALID_HANDLE_VALUE;
    FileName[0] = 0;
    FileSize = 0;
    Mode = jmLines;
    CurrentTable = -1;
    ReadBufferOffset = 0;
}

CParserInterfaceJSON::~CParserInterfaceJSON()
{
    CloseFile();
}

BOOL CParserInterfaceJSON::IsJSONCandidate(const char* fileName, const BYTE* header, int headerLen, BOOL* jsonExtension)
{
    *jsonExtension = GetJsonExtensionKind(fileName) != 0;
    if (*jsonExtension)
        return TRUE;
    int i = headerLen >= 3 && memcmp(header, "\xEF\xBB\xBF", 3) == 0 ? 3 : 0;
    while (i < headerLen && IsJsonSpace((char)header[i]))
        i++;
    return i < headerLen && (header[i] == '{' || header[i] == '[');
}

void CParserInterfaceJSON::CloseFile()
{
    if (File != INVALID_HANDLE_VALUE)
        CloseHandle(File);
    File = INVALID_HANDLE_VALUE;
    FileName[0] = 0;
    FileSize = 0;
    Tables.clear();
    CurrentTable = -1;
    ReadBuffer.clear();
    ReadBufferOffset = 0;
    Record.clear();
    Cells.clear();
}

CParserStatusEnum
CParserInterfaceJSON::SyntaxError(unsigned __int64 offset)
{
    char text[300];
    _snprintf_s(text, _TRUNCATE, LoadStr(IDS_JSON_ERR_SYNTAX), offset);
    LastError = text;
    return psParserError;
}

CParserStatusEnum
CParserInterfaceJSON::OpenFile(const char* fileName)
{
    CloseFile();
    LastError.clear();

    File = CreateFileW(AnsiToWide(fileName).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                       OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    if (File == INVALID_HANDLE_VALUE)
        return (CParserStatusEnum)(GetLastError() | psSystemError);
    LARGE_INTEGER size;
    if (!GetFileSizeEx(File, &size))
    {
        CParserStatusEnum status = (CParserStatusEnum)(GetLastError() | psSystemError);
        CloseFile();
        return status;
    }
    FileSize = (unsigned __int64)size.QuadPart;

    // skip the UTF-8 BOM
    unsigned __int64 dataStart = 0;
    BYTE bom[3];
    DWORD read = 0;
    if (ReadFile(File, bom, 3, &read, NULL) && read == 3 && memcmp(bom, "\xEF\xBB\xBF", 3) == 0)
        dataStart = 3;

    CParserStatusEnum status = Scan(dataStart, GetJsonExtensionKind(fileName) == 2);
    if (status != psOK)
    {
        CloseFile();
        return status;
    }
    lstrcpyn(FileName, fileName, MAX_PATH);
    CurrentTable = 0;
    return psOK;
}

CParserStatusEnum
CParserInterfaceJSON::Scan(unsigned __int64 dataStart, BOOL jsonLinesExtension)
{
    if (jsonLinesExtension)
        return ScanLines(dataStart);

    // look at the start of the data to choose the layout
    std::string head(65536, 0);
    LARGE_INTEGER pos;
    pos.QuadPart = (LONGLONG)dataStart;
    DWORD read = 0;
    if (!SetFilePointerEx(File, pos, NULL, FILE_BEGIN) || !ReadFile(File, &head[0], (DWORD)head.size(), &read, NULL))
        return (CParserStatusEnum)(GetLastError() | psSystemError);
    head.resize(read);
    const char* begin = head.data();
    const char* end = begin + head.size();
    const char* p = SkipSpaces(begin, end);
    if (p >= end)
        return psUnknownFile;
    if (*p == '[')
    {
        Mode = jmArray;
        return ScanStructure(dataStart);
    }
    if (*p != '{')
        return psUnknownFile;

    // An object: either one object (the whole document) or JSON Lines. It is JSON Lines when the
    // first line holds a complete value and another value follows on the next line.
    const char* eol = (const char*)memchr(p, '\n', end - p);
    if (eol != NULL)
    {
        const char* valueEnd = SkipValue(p, eol);
        if (valueEnd != NULL && SkipSpaces(valueEnd, eol) == eol)
        {
            const char* next = SkipSpaces(eol, end);
            if (next < end && (*next == '{' || *next == '['))
                return ScanLines(dataStart);
        }
    }
    Mode = jmObject;
    CParserStatusEnum status = ScanStructure(dataStart);
    if (status == psCount) // more values after the root object: JSON Lines after all
    {
        Tables.clear();
        LastError.clear();
        return ScanLines(dataStart);
    }
    return status;
}

int CParserInterfaceJSON::FindOrAddColumn(CTable& table, const char* key, size_t keyLen)
{
    std::string k(key, keyLen);
    std::map<std::string, int>::iterator it = table.Keys.find(k);
    if (it != table.Keys.end())
        return it->second;
    if (table.Columns.size() >= JSON_MAX_COLUMNS)
    {
        // too many different keys (e.g. objects used as maps): count them, without growing forever
        if (table.Keys.size() < JSON_MAX_COLUMNS + JSON_MAX_TRACKED_SKIPPED_KEYS)
        {
            table.Keys[k] = -1;
            table.SkippedColumns++;
        }
        return -1;
    }
    CColumn column;
    column.Name = DecodeJsonString(key, key + keyLen, 256);
    column.Numeric = -1; // unknown until a non-null value is seen
    column.TextMax = 0;
    table.Columns.push_back(column);
    int index = (int)table.Columns.size() - 1;
    table.Keys[k] = index;
    return index;
}

static void NoteValue(int& numeric, int& textMax, const char* p, const char* end)
{
    size_t len = end - p;
    if (len == 4 && memcmp(p, "null", 4) == 0)
        return;
    BOOL isNumber = p < end && (*p == '-' || (*p >= '0' && *p <= '9'));
    if (numeric == -1)
        numeric = isNumber;
    else if (!isNumber)
        numeric = FALSE;
    if (p < end && *p == '"' && len >= 2)
        len -= 2;
    if ((int)min(len, (size_t)50) > textMax)
        textMax = (int)min(len, (size_t)50);
}

void CParserInterfaceJSON::AddRecord(CTable& table, unsigned __int64 offset, unsigned __int64 length, const std::string& bytes)
{
    if (table.Rows.size() >= JSON_MAX_ROWS)
        return;
    CSpan span;
    span.Offset = offset;
    span.Length = (DWORD)min(length, (unsigned __int64)0xFFFFFFFF);
    table.Rows.push_back(span);

    const char* begin = bytes.data();
    const char* end = begin + bytes.size();
    BOOL isObject = length == bytes.size() && ParseJsonObject(begin, end, [&](const char* keyStart, const char* keyEnd, const char* valueStart, const char* valueEnd)
                                                              {
                                        int column = FindOrAddColumn(table, keyStart, keyEnd - keyStart);
                                        if (column >= 0)
                                            NoteValue(table.Columns[column].Numeric, table.Columns[column].TextMax, valueStart, valueEnd); });
    if (!isObject)
    {
        // not an object (array, scalar, invalid line): shown in the "(value)" column
        if (table.ValueColumn < 0)
        {
            CColumn column;
            column.Name = AnsiToWide(LoadStr(IDS_JSON_VALUE_COLUMN));
            column.Numeric = -1;
            column.TextMax = 0;
            table.Columns.push_back(column);
            table.ValueColumn = (int)table.Columns.size() - 1;
        }
        NoteValue(table.Columns[table.ValueColumn].Numeric, table.Columns[table.ValueColumn].TextMax, begin, end);
    }
}

CParserStatusEnum
CParserInterfaceJSON::ScanLines(unsigned __int64 dataStart)
{
    Mode = jmLines;
    Tables.clear();
    Tables.push_back(CTable());
    CTable& table = Tables[0];
    table.ValueColumn = -1;
    table.SkippedColumns = 0;

    LARGE_INTEGER pos;
    pos.QuadPart = (LONGLONG)dataStart;
    if (!SetFilePointerEx(File, pos, NULL, FILE_BEGIN))
        return (CParserStatusEnum)(GetLastError() | psSystemError);

    std::vector<char> chunk(JSON_CHUNK_SIZE);
    std::string line;                       // the current line (up to JSON_MAX_RECORD_SIZE bytes)
    unsigned __int64 lineStart = dataStart; // file offset of the current line
    unsigned __int64 lineLength = 0;        // real length of the current line
    unsigned __int64 chunkOffset = dataStart;

    auto finishLine = [&]()
    {
        // trim the spaces around the value
        size_t a = 0;
        while (a < line.size() && IsJsonSpace(line[a]))
            a++;
        if (a < line.size())
        {
            if (lineLength == line.size()) // the whole line is in memory
            {
                size_t b = line.size();
                while (b > a && IsJsonSpace(line[b - 1]))
                    b--;
                AddRecord(table, lineStart + a, b - a, line.substr(a, b - a));
            }
            else // longer than JSON_MAX_RECORD_SIZE: shown as a raw value
                AddRecord(table, lineStart + a, lineLength - a, line.substr(a));
        }
        line.clear();
        lineLength = 0;
    };

    while (TRUE)
    {
        DWORD read = 0;
        if (!ReadFile(File, chunk.data(), (DWORD)chunk.size(), &read, NULL))
            return (CParserStatusEnum)(GetLastError() | psSystemError);
        if (read == 0)
            break;
        const char* p = chunk.data();
        const char* end = p + read;
        while (p < end)
        {
            const char* eol = (const char*)memchr(p, '\n', end - p);
            const char* segmentEnd = eol != NULL ? eol : end;
            size_t room = JSON_MAX_RECORD_SIZE > line.size() ? JSON_MAX_RECORD_SIZE - line.size() : 0;
            line.append(p, min((size_t)(segmentEnd - p), room));
            lineLength += segmentEnd - p;
            if (eol == NULL)
                break;
            finishLine();
            lineStart = chunkOffset + (eol + 1 - chunk.data());
            p = eol + 1;
        }
        chunkOffset += read;
    }
    finishLine();
    if (table.Columns.empty())
    {
        // no records: still show an empty table with the value column
        AddRecord(table, 0, 0, std::string());
        table.Rows.clear();
    }
    return psOK;
}

CParserStatusEnum
CParserInterfaceJSON::ScanStructure(unsigned __int64 dataStart)
{
    Tables.clear();
    if (Mode == jmArray)
    {
        Tables.push_back(CTable());
        Tables[0].ValueColumn = -1;
        Tables[0].SkippedColumns = 0;
    }

    LARGE_INTEGER pos;
    pos.QuadPart = (LONGLONG)dataStart;
    if (!SetFilePointerEx(File, pos, NULL, FILE_BEGIN))
        return (CParserStatusEnum)(GetLastError() | psSystemError);

    // Records are the values directly inside the root array (depth 1), or, for a root object, the
    // values inside the arrays that are its members (depth 2).
    const int recordDepth = Mode == jmArray ? 1 : 2;
    int depth = 0;
    BOOL inString = FALSE;
    BOOL escape = FALSE;
    BOOL rootClosed = FALSE;
    int table = Mode == jmArray ? 0 : -1; // table whose records are being read
    std::string lastKey;                  // last string seen at depth 1 (raw, without quotes)
    BOOL capturingKey = FALSE;
    unsigned __int64 rootStart = (unsigned __int64)-1, rootEnd = 0;

    BOOL inRecord = FALSE;
    unsigned __int64 recordStart = 0;
    std::string record; // bytes of the current record (up to JSON_MAX_RECORD_SIZE)
    unsigned __int64 recordLength = 0;

    std::vector<char> chunk(JSON_CHUNK_SIZE);
    unsigned __int64 chunkOffset = dataStart;
    while (TRUE)
    {
        DWORD read = 0;
        if (!ReadFile(File, chunk.data(), (DWORD)chunk.size(), &read, NULL))
            return (CParserStatusEnum)(GetLastError() | psSystemError);
        if (read == 0)
            break;
        const char* data = chunk.data();
        size_t copyFrom = 0; // start of the part of this chunk that belongs to the current record

        auto endRecord = [&](size_t endIndex)
        {
            // the record ends before data[endIndex]; trailing spaces are dropped
            size_t room = JSON_MAX_RECORD_SIZE > record.size() ? JSON_MAX_RECORD_SIZE - record.size() : 0;
            record.append(data + copyFrom, min(endIndex - copyFrom, room));
            recordLength += endIndex - copyFrom;
            while (recordLength == record.size() && !record.empty() && IsJsonSpace(record.back()))
            {
                record.pop_back();
                recordLength--;
            }
            AddRecord(Tables[table], recordStart, recordLength, record); // a raw value if too long to parse
            inRecord = FALSE;
            record.clear();
            recordLength = 0;
        };

        for (size_t i = 0; i < read; i++)
        {
            char c = data[i];
            if (inString)
            {
                if (escape)
                    escape = FALSE;
                else if (c == '\\')
                    escape = TRUE;
                else if (c == '"')
                {
                    inString = FALSE;
                    capturingKey = FALSE;
                    continue;
                }
                if (capturingKey && lastKey.size() < 4096)
                    lastKey += c;
                continue;
            }
            if (IsJsonSpace(c))
                continue;
            if (rootClosed)
                return Mode == jmObject ? psCount /* more values follow: JSON Lines */ : SyntaxError(chunkOffset + i);

            // the start of a record
            if (!inRecord && table >= 0 && depth == recordDepth && c != ',' && c != ']' && c != '}')
            {
                inRecord = TRUE;
                recordStart = chunkOffset + i;
                copyFrom = i;
            }

            switch (c)
            {
            case '"':
                inString = TRUE;
                if (depth == 1 && Mode == jmObject)
                {
                    capturingKey = TRUE;
                    lastKey.clear();
                }
                break;

            case '{':
            case '[':
                if (depth == 0)
                    rootStart = chunkOffset + i;
                depth++;
                if (Mode == jmObject && depth == 2 && c == '[')
                {
                    // an array member of the root object: a table
                    Tables.push_back(CTable());
                    Tables.back().Name = DecodeJsonString(lastKey.data(), lastKey.data() + lastKey.size(), 256);
                    Tables.back().ValueColumn = -1;
                    Tables.back().SkippedColumns = 0;
                    table = (int)Tables.size() - 1;
                }
                break;

            case '}':
            case ']':
                if (inRecord && depth == recordDepth)
                    endRecord(i);
                if (depth == 0)
                    return SyntaxError(chunkOffset + i);
                depth--;
                if (Mode == jmObject && depth == 1)
                    table = -1; // the member array ended
                if (depth == 0)
                {
                    rootClosed = TRUE;
                    rootEnd = chunkOffset + i + 1;
                }
                break;

            case ',':
                if (inRecord && depth == recordDepth)
                    endRecord(i);
                break;
            }
        }
        if (inRecord)
        {
            // the record continues in the next chunk
            size_t room = JSON_MAX_RECORD_SIZE > record.size() ? JSON_MAX_RECORD_SIZE - record.size() : 0;
            record.append(data + copyFrom, min(read - copyFrom, room));
            recordLength += read - copyFrom;
        }
        chunkOffset += read;
    }

    if (!rootClosed || inString)
    {
        LastError = LoadStr(IDS_JSON_ERR_EOF);
        return psParserError;
    }

    if (Mode == jmObject && Tables.empty())
    {
        // no array member: the root object is the only record
        Tables.push_back(CTable());
        CTable& root = Tables[0];
        root.Name = AnsiToWide(LoadStr(IDS_JSON_ROOT_TABLE));
        root.ValueColumn = -1;
        root.SkippedColumns = 0;
        CSpan span;
        span.Offset = rootStart;
        span.Length = (DWORD)min(rootEnd - rootStart, (unsigned __int64)0xFFFFFFFF);
        std::string bytes;
        if (!ReadSpan(span, bytes)) // reads at most JSON_MAX_RECORD_SIZE bytes
            bytes.clear();
        AddRecord(root, rootStart, rootEnd - rootStart, bytes);
    }
    for (CTable& t : Tables)
    {
        if (t.Columns.empty()) // an empty array: show one empty column
        {
            AddRecord(t, 0, 0, std::string());
            t.Rows.clear();
        }
    }
    return psOK;
}

BOOL CParserInterfaceJSON::ReadSpan(const CSpan& span, std::string& out)
{
    DWORD length = (DWORD)min((unsigned __int64)span.Length, (unsigned __int64)JSON_MAX_RECORD_SIZE);
    if (span.Offset >= ReadBufferOffset && span.Offset + length <= ReadBufferOffset + ReadBuffer.size())
    {
        out.assign(ReadBuffer.data() + (span.Offset - ReadBufferOffset), length);
        return TRUE;
    }
    // read ahead: the next rows are usually right after this one
    DWORD want = max(length, (DWORD)JSON_READAHEAD_SIZE);
    if (span.Offset + want > FileSize)
        want = (DWORD)(FileSize > span.Offset ? min(FileSize - span.Offset, (unsigned __int64)want) : 0);
    ReadBuffer.resize(want);
    OVERLAPPED ov;
    memset(&ov, 0, sizeof(ov));
    ov.Offset = (DWORD)span.Offset;
    ov.OffsetHigh = (DWORD)(span.Offset >> 32);
    DWORD read = 0;
    if (want == 0 || !ReadFile(File, &ReadBuffer[0], want, &read, &ov))
        read = 0;
    ReadBuffer.resize(read);
    ReadBufferOffset = span.Offset;
    if (read < length)
        return FALSE; // the file changed since it was opened
    out.assign(ReadBuffer.data(), length);
    return TRUE;
}

DWORD CParserInterfaceJSON::GetRecordCount()
{
    return CurrentTable >= 0 ? (DWORD)Tables[CurrentTable].Rows.size() : 0;
}

DWORD CParserInterfaceJSON::GetFieldCount()
{
    return CurrentTable >= 0 ? (DWORD)Tables[CurrentTable].Columns.size() : 0;
}

BOOL CParserInterfaceJSON::GetTableName(int index, wchar_t* name, int nameMax)
{
    if (index < 0 || index >= (int)Tables.size() || nameMax <= 0)
        return FALSE;
    lstrcpynW(name, Tables[index].Name.c_str(), nameMax);
    return TRUE;
}

CParserStatusEnum
CParserInterfaceJSON::SelectTable(int index)
{
    if (index < 0 || index >= (int)Tables.size())
        return psCount;
    CurrentTable = index;
    Cells.clear();
    return psOK;
}

CParserStatusEnum
CParserInterfaceJSON::FetchRecord(DWORD index)
{
    if (CurrentTable < 0 || index >= Tables[CurrentTable].Rows.size())
        return psSeekError;
    const CTable& table = Tables[CurrentTable];
    if (!ReadSpan(table.Rows[index], Record))
        return psReadError;

    Cells.assign(table.Columns.size(), std::wstring());
    const char* begin = Record.data();
    const char* end = begin + Record.size();
    BOOL isObject = table.Rows[index].Length <= JSON_MAX_RECORD_SIZE &&
                    ParseJsonObject(begin, end, [&](const char* keyStart, const char* keyEnd, const char* valueStart, const char* valueEnd)
                                    {
                                        std::map<std::string, int>::const_iterator it = table.Keys.find(std::string(keyStart, keyEnd - keyStart));
                                        if (it != table.Keys.end() && it->second >= 0)
                                            Cells[it->second] = JsonValueToText(valueStart, valueEnd); });
    if (!isObject && table.ValueColumn >= 0)
    {
        Cells[table.ValueColumn] = JsonValueToText(begin, end);
        if (table.Rows[index].Length > Record.size())
            Cells[table.ValueColumn] += L'\x2026';
    }
    return psOK;
}

const char*
CParserInterfaceJSON::GetCellText(DWORD index, size_t* textLen)
{
    TRACE_E("Invalid call to CParserInterfaceJSON::GetCellText: the parser is Unicode");
    *textLen = 0;
    return "";
}

const wchar_t*
CParserInterfaceJSON::GetCellTextW(DWORD index, size_t* textLen)
{
    if (index >= Cells.size())
    {
        *textLen = 0;
        return L"";
    }
    *textLen = Cells[index].size();
    return Cells[index].c_str();
}

BOOL CParserInterfaceJSON::GetFieldInfo(DWORD index, CFieldInfo* info)
{
    if (CurrentTable < 0 || index >= Tables[CurrentTable].Columns.size())
        return FALSE;
    const CColumn& column = Tables[CurrentTable].Columns[index];
    if (info->Name == NULL)
        info->NameMax = (int)((column.Name.size() + 1) * sizeof(wchar_t));
    else
        lstrcpynW((LPWSTR)info->Name, column.Name.c_str(), info->NameMax / (int)sizeof(wchar_t));
    info->LeftAlign = column.Numeric != TRUE;
    info->TextMax = column.TextMax > 0 ? column.TextMax : -1;
    info->FieldLen = -1;
    info->Decimals = -1;
    if (info->Type != NULL)
        lstrcpyn(info->Type, LoadStr(column.Numeric == TRUE ? IDS_FTYPE_NUM : IDS_FTYPE_CHAR), 100);
    return TRUE;
}

static void AppendJsonInfo(HWND hEdit, int labelID, const std::wstring& value)
{
    std::wstring line = AnsiToWide(LoadStr(labelID));
    line += L":\t";
    line += value;
    line += L"\r\n";
    SendMessageW(hEdit, EM_REPLACESEL, FALSE, (LPARAM)line.c_str());
}

BOOL CParserInterfaceJSON::GetFileInfo(HWND hEdit)
{
    if (CurrentTable < 0)
        return FALSE;

    SetWindowText(hEdit, "");
    DWORD tab = 80;
    SendMessage(hEdit, EM_SETTABSTOPS, 1, (LPARAM)&tab);
    SendMessageW(hEdit, EM_REPLACESEL, FALSE, (LPARAM)(AnsiToWide(FileName) + L"\r\n\r\n").c_str());

    FILETIME fileTime, localTime;
    SYSTEMTIME st;
    if (GetFileTime(File, NULL, NULL, &fileTime))
    {
        char buff[200];
        FileTimeToLocalFileTime(&fileTime, &localTime);
        FileTimeToSystemTime(&localTime, &st);
        GetDateFormat(LOCALE_USER_DEFAULT, DATE_LONGDATE, &st, NULL, buff, 100);
        strcat(buff, ", ");
        GetTimeFormat(LOCALE_USER_DEFAULT, LOCALE_NOUSEROVERRIDE, &st, NULL, buff + strlen(buff), 90);
        AppendJsonInfo(hEdit, IDS_FINFO_MODIFIED, AnsiToWide(buff));
    }
    char size[100];
    SalGeneral->PrintDiskSize(size, CQuadWord().SetUI64(FileSize), 1);
    AppendJsonInfo(hEdit, IDS_FINFO_SIZE, AnsiToWide(size));
    AppendJsonInfo(hEdit, IDS_FINFO_FORMAT,
                   AnsiToWide(LoadStr(Mode == jmLines ? IDS_JSON_LINES : Mode == jmArray ? IDS_JSON_ARRAY
                                                                                         : IDS_JSON_OBJECT)));
    if (Tables.size() > 1)
    {
        AppendJsonInfo(hEdit, IDS_FINFO_TABLECOUNT, std::to_wstring(Tables.size()));
        AppendJsonInfo(hEdit, IDS_FINFO_TABLE, Tables[CurrentTable].Name);
    }
    const CTable& table = Tables[CurrentTable];
    AppendJsonInfo(hEdit, IDS_FINFO_RECCOUNT, std::to_wstring(table.Rows.size()));
    AppendJsonInfo(hEdit, IDS_FINFO_FIELDCOUNT, std::to_wstring(table.Columns.size()));
    if (table.SkippedColumns > 0)
        AppendJsonInfo(hEdit, IDS_FINFO_SKIPPEDFIELDS, std::to_wstring(table.SkippedColumns));
    return TRUE;
}
