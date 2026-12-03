// SPDX-FileCopyrightText: 2026 Open Salamander Authors
// SPDX-License-Identifier: GPL-2.0-or-later

#include "precomp.h"

#include <xmllite.h>
#include <math.h>
#include <locale.h>
#include "spl_zlib.h"
#include "csvlib/csvlib.h"
#include "parser.h"
#include "zipread.h"
#include "dbviewer.rh"
#include "dbviewer.rh2"
#include "lang\lang.rh"

#pragma comment(lib, "xmllite.lib")

#define XLSX_SHARED_FLAG 0x80000000u // CCell::Text refers to a shared string
#define XLSX_MAX_ROWS 1048576        // Excel's limits
#define XLSX_MAX_COLUMNS 16384
#define XLSX_MAX_CELL_CHARS 32767
#ifdef _WIN64
#define XLSX_MAX_CELLS 40000000                           // non-empty cells kept for one sheet
#define XLSX_MAX_TEXT ((size_t)1536 * 1024 * 1024)        // bytes of cell text kept for one sheet
#define XLSX_MAX_SHARED_TEXT ((size_t)1536 * 1024 * 1024) // bytes of shared strings
#else
#define XLSX_MAX_CELLS 8000000
#define XLSX_MAX_TEXT ((size_t)256 * 1024 * 1024)
#define XLSX_MAX_SHARED_TEXT ((size_t)256 * 1024 * 1024)
#endif
#define XLSX_MAX_XML_DEPTH 256

//****************************************************************************
//
// helpers
//

static std::wstring AnsiToWideX(const char* s)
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

static std::wstring Utf8ToWideX(const char* s, size_t len)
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

// appends the text as UTF-8 plus a terminating 0; returns the offset of the text
static size_t AppendUtf8(std::string& arena, const wchar_t* s, size_t len)
{
    size_t offset = arena.size();
    if (len > 0)
    {
        int n = WideCharToMultiByte(CP_UTF8, 0, s, (int)len, NULL, 0, NULL, NULL);
        if (n > 0)
        {
            arena.resize(offset + n);
            WideCharToMultiByte(CP_UTF8, 0, s, (int)len, &arena[offset], n, NULL, NULL);
        }
    }
    arena += '\0';
    return offset;
}

static BOOL EndsWith(const std::wstring& s, const wchar_t* suffix)
{
    size_t n = wcslen(suffix);
    return s.size() >= n && _wcsicmp(s.c_str() + s.size() - n, suffix) == 0;
}

static std::string WideToUtf8(const wchar_t* s)
{
    std::string out;
    AppendUtf8(out, s, wcslen(s));
    out.pop_back(); // the terminating 0
    return out;
}

// directory of a part name, with the trailing '/' ("xl/workbook.xml" -> "xl/")
static std::string PartDirectory(const std::string& part)
{
    size_t slash = part.rfind('/');
    return slash == std::string::npos ? std::string() : part.substr(0, slash + 1);
}

// resolves a relationship target against the directory of the source part
static std::string ResolveTarget(const std::string& baseDir, const std::string& target)
{
    std::string path = !target.empty() && target[0] == '/' ? target.substr(1) : baseDir + target;
    // normalize "." and ".." segments
    std::vector<std::string> segments;
    size_t start = 0;
    while (start <= path.size())
    {
        size_t slash = path.find('/', start);
        if (slash == std::string::npos)
            slash = path.size();
        std::string seg = path.substr(start, slash - start);
        if (seg == "..")
        {
            if (!segments.empty())
                segments.pop_back();
        }
        else if (!seg.empty() && seg != ".")
            segments.push_back(seg);
        start = slash + 1;
    }
    std::string out;
    for (size_t i = 0; i < segments.size(); i++)
        out += (i ? "/" : "") + segments[i];
    return out;
}

// "A" = 0, "B" = 1, ..., "AA" = 26; reads the letters of a cell reference like "AB12"
static BOOL ParseCellRef(const wchar_t* ref, DWORD* col, DWORD* row)
{
    DWORD c = 0, r = 0;
    const wchar_t* p = ref;
    while ((*p >= L'A' && *p <= L'Z') || (*p >= L'a' && *p <= L'z'))
    {
        c = c * 26 + ((*p & ~0x20) - L'A' + 1);
        if (c > XLSX_MAX_COLUMNS)
            return FALSE;
        p++;
    }
    while (*p >= L'0' && *p <= L'9')
    {
        r = r * 10 + (*p - L'0');
        if (r > XLSX_MAX_ROWS)
            return FALSE;
        p++;
    }
    if (c == 0 || *p != 0)
        return FALSE;
    *col = c; // 1-based; 0 means "not given"
    *row = r;
    return TRUE;
}

static std::wstring ColumnLetters(DWORD col0)
{
    std::wstring s;
    DWORD n = col0 + 1;
    while (n > 0)
    {
        n--;
        s.insert(s.begin(), (wchar_t)(L'A' + n % 26));
        n /= 26;
    }
    return s;
}

// Kind of a number format: 0 number, 1 date, 2 time, 3 date and time
static BYTE BuiltinFormatKind(int id)
{
    if ((id >= 14 && id <= 17) || (id >= 27 && id <= 36) || (id >= 50 && id <= 58))
        return 1;
    if ((id >= 18 && id <= 21) || (id >= 45 && id <= 47))
        return 2;
    if (id == 22)
        return 3;
    return 0;
}

static BYTE ClassifyFormatCode(const wchar_t* code)
{
    BOOL date = FALSE, time = FALSE, month = FALSE;
    for (const wchar_t* p = code; *p != 0 && *p != L';'; p++) // the first section decides
    {
        wchar_t c = *p;
        if (c == L'"') // literal text
        {
            for (p++; *p != 0 && *p != L'"'; p++)
                ;
            if (*p == 0)
                break;
            continue;
        }
        if (c == L'\\' || c == L'_' || c == L'*') // the next character is literal
        {
            if (p[1] != 0)
                p++;
            continue;
        }
        if (c == L'[') // [Red], [$-409], or elapsed time [h] [mm] [ss]
        {
            const wchar_t* close = wcschr(p, L']');
            if (close == NULL)
                break;
            wchar_t first = (wchar_t)(p[1] | 0x20);
            if (first == L'h' || first == L'm' || first == L's')
                time = TRUE;
            p = close;
            continue;
        }
        switch (c | 0x20)
        {
        case L'y':
        case L'd':
            date = TRUE;
            break;
        case L'h':
        case L's':
            time = TRUE;
            break;
        case L'm':
            month = TRUE; // month, or minutes next to h/s
            break;
        }
    }
    if (month && !time)
        date = TRUE;
    if (_wcsicmp(code, L"General") == 0)
        return 0;
    return (BYTE)(date && time ? 3 : date ? 1
                                 : time   ? 2
                                          : 0);
}

static _locale_t GetCLocale()
{
    static _locale_t locale = _create_locale(LC_NUMERIC, "C"); // the '.' decimal point of the XML
    return locale;
}

// date from days since 1970-01-01 (proleptic Gregorian calendar)
static void CivilFromDays(long long z, int* y, int* m, int* d)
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

// text of a numeric cell value
static std::string FormatNumber(const std::wstring& value, BYTE kind, BOOL date1904)
{
    const wchar_t* s = value.c_str();
    wchar_t* end;
    double v = _wcstod_l(s, &end, GetCLocale());
    if (end == s || *end != 0)
        return WideToUtf8(s); // not a number: shown as it is

    char buf[64];
    if (kind != 0 && v >= 0 && v < 2958466) // a date or time (up to 9999-12-31)
    {
        double whole = floor(v);
        long long days = (long long)whole;
        long long secs = (long long)floor((v - whole) * 86400.0 + 0.5);
        if (secs >= 86400)
        {
            days++;
            secs -= 86400;
        }
        char date[32], time[16];
        if (!date1904 && days == 60)
            strcpy(date, "1900-02-29"); // Excel's day that does not exist
        else
        {
            long long n = days;
            if (!date1904 && n < 60)
                n++; // before Excel's 1900-02-29
            int y, m, d;
            CivilFromDays(n + (date1904 ? -24107 : -25569), &y, &m, &d); // from 1904-01-01 / 1899-12-30
            _snprintf_s(date, _TRUNCATE, "%04d-%02d-%02d", y, m, d);
        }
        _snprintf_s(time, _TRUNCATE, "%02d:%02d:%02d", (int)(secs / 3600), (int)(secs / 60 % 60), (int)(secs % 60));
        if (kind == 1)
            return date;
        if (kind == 2)
            return time;
        return std::string(date) + " " + time;
    }
    _snprintf_s_l(buf, sizeof(buf), _TRUNCATE, "%.15g", GetCLocale(), v); // like Excel: at most 15 significant digits
    return buf;
}

// reads the attributes of the current element: calls attr(localName, value) for each
template <class CAttrFunc>
static void ForEachAttribute(IXmlReader* reader, CAttrFunc attr)
{
    HRESULT hr = reader->MoveToFirstAttribute();
    while (hr == S_OK)
    {
        const WCHAR* name = NULL;
        const WCHAR* value = NULL;
        if (SUCCEEDED(reader->GetLocalName(&name, NULL)) && SUCCEEDED(reader->GetValue(&value, NULL)))
            attr(name, value);
        hr = reader->MoveToNextAttribute();
    }
    reader->MoveToElement();
}

//****************************************************************************
//
// CParserInterfaceXLSX
//

CParserInterfaceXLSX::CParserInterfaceXLSX(CSalamanderZLIBAbstract* zlib)
{
    ZLib = zlib;
    File = INVALID_HANDLE_VALUE;
    FileName[0] = 0;
    FileSize = 0;
    Zip = NULL;
    CurrentSheet = -1;
    Date1904 = FALSE;
    RowCount = 0;
    ColumnCount = 0;
    SheetTruncated = FALSE;
}

CParserInterfaceXLSX::~CParserInterfaceXLSX()
{
    CloseFile();
}

int CParserInterfaceXLSX::CheckFile(const char* fileName, const BYTE* header, int headerLen, BOOL* xlsxExtension)
{
    const char* ext = strrchr(fileName, '.');
    *xlsxExtension = ext != NULL && strchr(ext, '\\') == NULL &&
                     (_stricmp(ext, ".xlsx") == 0 || _stricmp(ext, ".xlsm") == 0 || _stricmp(ext, ".xls") == 0);
    if (headerLen >= 4 && memcmp(header, "PK\x03\x04", 4) == 0)
        return 1;
    if (*xlsxExtension && headerLen >= 8 && memcmp(header, "\xD0\xCF\x11\xE0\xA1\xB1\x1A\xE1", 8) == 0)
        return 2;
    return 0;
}

CParserStatusEnum
CParserInterfaceXLSX::Error(const char* reason)
{
    char text[600];
    _snprintf_s(text, _TRUNCATE, LoadStr(IDS_ERR_XLSX), reason);
    LastError = text;
    return psParserError;
}

void CParserInterfaceXLSX::FreeSheet()
{
    SheetText.clear();
    SheetText.shrink_to_fit();
    Cells.clear();
    Cells.shrink_to_fit();
    RowStart.clear();
    RowCount = 0;
    ColumnCount = 0;
    ColumnNumeric.clear();
    ColumnTextMax.clear();
    SheetTruncated = FALSE;
    RowCells.clear();
    CurrentSheet = -1;
}

void CParserInterfaceXLSX::CloseFile()
{
    FreeSheet();
    if (Zip != NULL)
        delete Zip;
    Zip = NULL;
    if (File != INVALID_HANDLE_VALUE)
        CloseHandle(File);
    File = INVALID_HANDLE_VALUE;
    FileName[0] = 0;
    FileSize = 0;
    Sheets.clear();
    StyleKind.clear();
    SharedText.clear();
    SharedText.shrink_to_fit();
    SharedOffsets.clear();
    SharedOffsets.shrink_to_fit();
    Date1904 = FALSE;
}

IXmlReader*
CParserInterfaceXLSX::OpenXmlPart(const std::string& part)
{
    std::string error;
    ISequentialStream* stream = NULL;
    if (!Zip->OpenEntry(Zip->Find(part.c_str()), &stream, error))
    {
        Error((part + ": " + error).c_str());
        return NULL;
    }
    IXmlReader* reader = NULL;
    if (FAILED(CreateXmlReader(__uuidof(IXmlReader), (void**)&reader, NULL)))
    {
        stream->Release();
        Error("XmlLite is not available");
        return NULL;
    }
    // no DTDs (no entity expansion attacks), bounded nesting
    reader->SetProperty(XmlReaderProperty_DtdProcessing, DtdProcessing_Prohibit);
    reader->SetProperty(XmlReaderProperty_MaxElementDepth, XLSX_MAX_XML_DEPTH);
    HRESULT hr = reader->SetInput(stream);
    stream->Release(); // the reader keeps its own reference
    if (FAILED(hr))
    {
        reader->Release();
        Error((part + ": cannot read the XML").c_str());
        return NULL;
    }
    return reader;
}

BOOL CParserInterfaceXLSX::ReadRelationships(const std::string& relsPart, const std::string& baseDir,
                                             std::map<std::wstring, std::pair<std::wstring, std::string>>& rels)
{
    rels.clear();
    if (Zip->Find(relsPart.c_str()) < 0)
        return FALSE;
    IXmlReader* reader = OpenXmlPart(relsPart);
    if (reader == NULL)
        return FALSE;
    XmlNodeType type;
    HRESULT hr;
    while ((hr = reader->Read(&type)) == S_OK)
    {
        const WCHAR* name;
        if (type != XmlNodeType_Element || FAILED(reader->GetLocalName(&name, NULL)) || wcscmp(name, L"Relationship") != 0)
            continue;
        std::wstring id, relType, target;
        BOOL external = FALSE;
        ForEachAttribute(reader, [&](const WCHAR* n, const WCHAR* v)
                         {
                             if (wcscmp(n, L"Id") == 0)
                                 id = v;
                             else if (wcscmp(n, L"Type") == 0)
                                 relType = v;
                             else if (wcscmp(n, L"Target") == 0)
                                 target = v;
                             else if (wcscmp(n, L"TargetMode") == 0)
                                 external = _wcsicmp(v, L"External") == 0; });
        if (!id.empty() && !external)
            rels[id] = std::make_pair(relType, ResolveTarget(baseDir, WideToUtf8(target.c_str())));
    }
    reader->Release();
    return SUCCEEDED(hr);
}

BOOL CParserInterfaceXLSX::ReadSharedStrings(const std::string& part)
{
    IXmlReader* reader = OpenXmlPart(part);
    if (reader == NULL)
        return FALSE;
    XmlNodeType type;
    HRESULT hr;
    BOOL inItem = FALSE, inText = FALSE, inPhonetic = FALSE;
    std::wstring text;
    auto addItem = [&]()
    {
        if (SharedText.size() < XLSX_MAX_SHARED_TEXT && SharedOffsets.size() < XLSX_SHARED_FLAG)
        {
            SharedOffsets.push_back((DWORD)SharedText.size());
            AppendUtf8(SharedText, text.c_str(), text.size());
        }
        else
            SharedOffsets.push_back(SharedOffsets.empty() ? 0 : SharedOffsets.back()); // over the limit: repeat
        text.clear();
    };
    while ((hr = reader->Read(&type)) == S_OK)
    {
        const WCHAR* name;
        switch (type)
        {
        case XmlNodeType_Element:
        {
            BOOL empty = reader->IsEmptyElement();
            reader->GetLocalName(&name, NULL);
            if (wcscmp(name, L"si") == 0)
            {
                text.clear();
                if (empty)
                    addItem();
                else
                    inItem = TRUE;
            }
            else if (wcscmp(name, L"rPh") == 0 && !empty) // phonetic runs are not part of the text
                inPhonetic = TRUE;
            else if (wcscmp(name, L"t") == 0 && inItem && !inPhonetic && !empty)
                inText = TRUE;
            break;
        }
        case XmlNodeType_EndElement:
            reader->GetLocalName(&name, NULL);
            if (wcscmp(name, L"t") == 0)
                inText = FALSE;
            else if (wcscmp(name, L"rPh") == 0)
                inPhonetic = FALSE;
            else if (wcscmp(name, L"si") == 0 && inItem)
            {
                addItem();
                inItem = FALSE;
            }
            break;
        case XmlNodeType_Text:
        case XmlNodeType_Whitespace:
        case XmlNodeType_CDATA:
            if (inText)
            {
                const WCHAR* value;
                UINT len;
                if (SUCCEEDED(reader->GetValue(&value, &len)) && text.size() < XLSX_MAX_CELL_CHARS)
                    text.append(value, min((size_t)len, XLSX_MAX_CELL_CHARS - text.size()));
            }
            break;
        }
    }
    reader->Release();
    if (FAILED(hr))
    {
        Error((part + ": damaged XML").c_str());
        return FALSE;
    }
    return TRUE;
}

BOOL CParserInterfaceXLSX::ReadStyles(const std::string& part)
{
    IXmlReader* reader = OpenXmlPart(part);
    if (reader == NULL)
        return FALSE;
    std::map<int, BYTE> customKinds; // numFmtId -> kind
    BOOL inCellXfs = FALSE;
    XmlNodeType type;
    HRESULT hr;
    while ((hr = reader->Read(&type)) == S_OK)
    {
        const WCHAR* name;
        if (type == XmlNodeType_EndElement)
        {
            reader->GetLocalName(&name, NULL);
            if (wcscmp(name, L"cellXfs") == 0)
                inCellXfs = FALSE;
            continue;
        }
        if (type != XmlNodeType_Element)
            continue;
        BOOL empty = reader->IsEmptyElement();
        reader->GetLocalName(&name, NULL);
        if (wcscmp(name, L"numFmt") == 0)
        {
            int id = -1;
            std::wstring code;
            ForEachAttribute(reader, [&](const WCHAR* n, const WCHAR* v)
                             {
                                 if (wcscmp(n, L"numFmtId") == 0)
                                     id = _wtoi(v);
                                 else if (wcscmp(n, L"formatCode") == 0)
                                     code = v; });
            if (id >= 0)
                customKinds[id] = ClassifyFormatCode(code.c_str());
        }
        else if (wcscmp(name, L"cellXfs") == 0)
            inCellXfs = !empty;
        else if (wcscmp(name, L"xf") == 0 && inCellXfs && StyleKind.size() < 65536)
        {
            int id = 0;
            ForEachAttribute(reader, [&](const WCHAR* n, const WCHAR* v)
                             {
                                 if (wcscmp(n, L"numFmtId") == 0)
                                     id = _wtoi(v); });
            std::map<int, BYTE>::iterator it = customKinds.find(id);
            StyleKind.push_back(it != customKinds.end() ? it->second : BuiltinFormatKind(id));
        }
    }
    reader->Release();
    if (FAILED(hr))
    {
        StyleKind.clear(); // without styles, dates are shown as numbers
        return FALSE;
    }
    return TRUE;
}

BOOL CParserInterfaceXLSX::ReadWorkbook(const std::string& workbookPart)
{
    std::string baseDir = PartDirectory(workbookPart);
    std::string relsPart = baseDir + "_rels/" + workbookPart.substr(baseDir.size()) + ".rels";
    std::map<std::wstring, std::pair<std::wstring, std::string>> rels;
    if (!ReadRelationships(relsPart, baseDir, rels))
    {
        if (LastError.empty())
            Error("the workbook has no relationships part");
        return FALSE;
    }

    IXmlReader* reader = OpenXmlPart(workbookPart);
    if (reader == NULL)
        return FALSE;
    XmlNodeType type;
    HRESULT hr;
    while ((hr = reader->Read(&type)) == S_OK)
    {
        const WCHAR* name;
        if (type != XmlNodeType_Element || FAILED(reader->GetLocalName(&name, NULL)))
            continue;
        if (wcscmp(name, L"workbookPr") == 0)
        {
            ForEachAttribute(reader, [&](const WCHAR* n, const WCHAR* v)
                             {
                                 if (wcscmp(n, L"date1904") == 0)
                                     Date1904 = wcscmp(v, L"1") == 0 || _wcsicmp(v, L"true") == 0; });
        }
        else if (wcscmp(name, L"sheet") == 0)
        {
            std::wstring sheetName, id;
            ForEachAttribute(reader, [&](const WCHAR* n, const WCHAR* v)
                             {
                                 if (wcscmp(n, L"name") == 0)
                                     sheetName = v;
                                 else if (wcscmp(n, L"id") == 0) // r:id
                                     id = v; });
            auto rel = rels.find(id);
            // worksheets only (chart sheets and dialog sheets have no cells)
            if (rel != rels.end() && EndsWith(rel->second.first, L"/worksheet") && Zip->Find(rel->second.second.c_str()) >= 0)
            {
                CSheet sheet;
                sheet.Name = sheetName;
                sheet.Part = rel->second.second;
                Sheets.push_back(sheet);
            }
        }
    }
    reader->Release();
    if (FAILED(hr))
    {
        Error((workbookPart + ": damaged XML").c_str());
        return FALSE;
    }

    for (auto& rel : rels)
    {
        if (EndsWith(rel.second.first, L"/sharedStrings") && !ReadSharedStrings(rel.second.second))
            return FALSE;
        if (EndsWith(rel.second.first, L"/styles"))
            ReadStyles(rel.second.second); // optional: without it dates are shown as numbers
    }
    LastError.clear();
    return TRUE;
}

CParserStatusEnum
CParserInterfaceXLSX::OpenFile(const char* fileName)
{
    CloseFile();
    LastError.clear();

    File = CreateFileW(AnsiToWideX(fileName).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                       OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (File == INVALID_HANDLE_VALUE)
        return (CParserStatusEnum)(GetLastError() | psSystemError);
    LARGE_INTEGER size;
    BYTE header[8];
    DWORD read = 0;
    if (!GetFileSizeEx(File, &size) || !ReadFile(File, header, sizeof(header), &read, NULL))
    {
        CParserStatusEnum status = (CParserStatusEnum)(GetLastError() | psSystemError);
        CloseFile();
        return status;
    }
    FileSize = (unsigned __int64)size.QuadPart;
    if (read == 8 && memcmp(header, "\xD0\xCF\x11\xE0\xA1\xB1\x1A\xE1", 8) == 0)
    {
        CloseFile();
        LastError = LoadStr(IDS_ERR_XLSX_UNSUPPORTED); // encrypted workbook or the old .xls format
        return psParserError;
    }

    Zip = new CZipReader(ZLib);
    std::string error;
    if (Zip == NULL || !Zip->Open(File, FileSize, error))
    {
        CParserStatusEnum status = Zip == NULL ? psOOM : Error(error.c_str());
        CloseFile();
        return status;
    }

    // the package relationships name the workbook part (normally xl/workbook.xml)
    std::string workbookPart = "xl/workbook.xml";
    std::map<std::wstring, std::pair<std::wstring, std::string>> rels;
    if (ReadRelationships("_rels/.rels", "", rels))
    {
        for (auto& rel : rels)
        {
            if (EndsWith(rel.second.first, L"/officeDocument"))
                workbookPart = rel.second.second;
        }
    }
    LastError.clear();
    if (Zip->Find(workbookPart.c_str()) < 0)
    {
        CloseFile();
        return psUnknownFile; // a ZIP file, but not a workbook
    }

    if (!ReadWorkbook(workbookPart))
    {
        CloseFile();
        return psParserError;
    }
    if (Sheets.empty())
    {
        CloseFile();
        return psNoTables;
    }
    lstrcpyn(FileName, fileName, MAX_PATH);

    CParserStatusEnum status = SelectTable(0);
    if (status != psOK)
        CloseFile();
    return status;
}

BOOL CParserInterfaceXLSX::LoadSheet(int index)
{
    FreeSheet();
    IXmlReader* reader = OpenXmlPart(Sheets[index].Part);
    if (reader == NULL)
        return FALSE;

    enum
    {
        ctNumber,
        ctShared,
        ctInline,
        ctString,
        ctBool,
        ctError,
        ctDate
    } cellType = ctNumber;
    DWORD row = 0, col = 0; // 1-based position of the current cell
    DWORD style = 0;        // index into StyleKind
    BOOL inSheetData = FALSE, inCell = FALSE, inValue = FALSE, inInline = FALSE, inText = FALSE, inPhonetic = FALSE;
    BOOL validCell = FALSE;
    std::wstring value;
    BOOL sorted = TRUE;

    auto finishCell = [&]()
    {
        inCell = FALSE;
        if (!validCell || SheetTruncated)
            return;
        if (Cells.size() >= XLSX_MAX_CELLS || SheetText.size() >= XLSX_MAX_TEXT)
        {
            SheetTruncated = TRUE;
            return;
        }
        DWORD text;
        size_t textLen;
        BOOL numeric = FALSE;
        if (cellType == ctShared)
        {
            DWORD i = (DWORD)_wtoi(value.c_str());
            if (value.empty() || i >= SharedOffsets.size())
                return;
            text = i | XLSX_SHARED_FLAG;
            textLen = strlen(SharedText.c_str() + SharedOffsets[i]);
        }
        else
        {
            std::string utf8;
            switch (cellType)
            {
            case ctNumber:
                if (value.empty())
                    return; // a formatted but empty cell
                utf8 = FormatNumber(value, style < StyleKind.size() ? StyleKind[style] : 0, Date1904);
                numeric = TRUE;
                break;
            case ctBool:
                utf8 = value == L"1" ? "TRUE" : "FALSE";
                break;
            default: // inline string, formula string, error, ISO date
                utf8 = WideToUtf8(value.c_str());
                numeric = cellType == ctDate;
                break;
            }
            if (utf8.empty())
                return;
            text = (DWORD)SheetText.size();
            SheetText += utf8;
            SheetText += '\0';
            textLen = utf8.size();
        }
        CCell cell;
        cell.Row = row - 1;
        cell.Col = col - 1;
        cell.Text = text;
        if (!Cells.empty() && (Cells.back().Row > cell.Row || (Cells.back().Row == cell.Row && Cells.back().Col >= cell.Col)))
            sorted = FALSE;
        Cells.push_back(cell);
        if (row > RowCount)
            RowCount = row;
        if (col > ColumnCount)
        {
            ColumnCount = col;
            ColumnNumeric.resize(col, 0);
            ColumnTextMax.resize(col, 0);
        }
        BYTE& kind = ColumnNumeric[col - 1];
        kind = numeric ? (kind == 2 ? 2 : 1) : 2;
        int& textMax = ColumnTextMax[col - 1];
        if ((int)min(textLen, (size_t)50) > textMax)
            textMax = (int)min(textLen, (size_t)50);
    };

    XmlNodeType type;
    HRESULT hr;
    while (!SheetTruncated && (hr = reader->Read(&type)) == S_OK)
    {
        const WCHAR* name;
        switch (type)
        {
        case XmlNodeType_Element:
        {
            BOOL empty = reader->IsEmptyElement();
            reader->GetLocalName(&name, NULL);
            if (wcscmp(name, L"sheetData") == 0)
                inSheetData = !empty;
            else if (!inSheetData)
                break;
            else if (wcscmp(name, L"row") == 0)
            {
                DWORD r = 0;
                ForEachAttribute(reader, [&](const WCHAR* n, const WCHAR* v)
                                 {
                                     if (wcscmp(n, L"r") == 0)
                                         r = (DWORD)_wtoi(v); });
                row = r >= 1 && r <= XLSX_MAX_ROWS ? r : row + 1;
                col = 0;
            }
            else if (wcscmp(name, L"c") == 0)
            {
                cellType = ctNumber;
                style = 0;
                DWORD refCol = 0, refRow = 0;
                BOOL refOk = TRUE, hasRef = FALSE;
                ForEachAttribute(reader, [&](const WCHAR* n, const WCHAR* v)
                                 {
                                     if (wcscmp(n, L"r") == 0)
                                     {
                                         hasRef = TRUE;
                                         refOk = ParseCellRef(v, &refCol, &refRow);
                                     }
                                     else if (wcscmp(n, L"s") == 0)
                                     {
                                         int s = _wtoi(v);
                                         style = s > 0 ? (DWORD)s : 0;
                                     }
                                     else if (wcscmp(n, L"t") == 0)
                                     {
                                         if (wcscmp(v, L"s") == 0)
                                             cellType = ctShared;
                                         else if (wcscmp(v, L"inlineStr") == 0)
                                             cellType = ctInline;
                                         else if (wcscmp(v, L"str") == 0)
                                             cellType = ctString;
                                         else if (wcscmp(v, L"b") == 0)
                                             cellType = ctBool;
                                         else if (wcscmp(v, L"e") == 0)
                                             cellType = ctError;
                                         else if (wcscmp(v, L"d") == 0)
                                             cellType = ctDate;
                                     } });
                if (hasRef)
                {
                    col = refCol;
                    if (refRow != 0)
                        row = refRow;
                }
                else
                    col++;
                validCell = refOk && row >= 1 && row <= XLSX_MAX_ROWS && col >= 1 && col <= XLSX_MAX_COLUMNS;
                value.clear();
                inCell = TRUE;
                if (empty)
                    finishCell();
            }
            else if (!inCell || empty)
                break;
            else if (wcscmp(name, L"v") == 0)
                inValue = TRUE;
            else if (wcscmp(name, L"is") == 0)
                inInline = TRUE;
            else if (wcscmp(name, L"rPh") == 0)
                inPhonetic = TRUE;
            else if (wcscmp(name, L"t") == 0 && inInline && !inPhonetic)
                inText = TRUE;
            break;
        }

        case XmlNodeType_EndElement:
            reader->GetLocalName(&name, NULL);
            if (wcscmp(name, L"sheetData") == 0)
                inSheetData = FALSE;
            else if (wcscmp(name, L"c") == 0 && inCell)
                finishCell();
            else if (wcscmp(name, L"v") == 0)
                inValue = FALSE;
            else if (wcscmp(name, L"is") == 0)
                inInline = FALSE;
            else if (wcscmp(name, L"rPh") == 0)
                inPhonetic = FALSE;
            else if (wcscmp(name, L"t") == 0)
                inText = FALSE;
            break;

        case XmlNodeType_Text:
        case XmlNodeType_Whitespace:
        case XmlNodeType_CDATA:
            if (inValue || inText)
            {
                const WCHAR* text;
                UINT len;
                if (SUCCEEDED(reader->GetValue(&text, &len)) && value.size() < XLSX_MAX_CELL_CHARS)
                    value.append(text, min((size_t)len, XLSX_MAX_CELL_CHARS - value.size()));
            }
            break;
        }
    }
    reader->Release();
    if (FAILED(hr))
    {
        if (Cells.empty())
        {
            Error((Sheets[index].Part + ": damaged XML").c_str());
            return FALSE;
        }
        SheetTruncated = TRUE; // show what could be read
    }

    if (!sorted)
    {
        std::stable_sort(Cells.begin(), Cells.end(), [](const CCell& a, const CCell& b)
                         { return a.Row < b.Row || (a.Row == b.Row && a.Col < b.Col); });
    }
    RowStart.assign((size_t)RowCount + 1, 0);
    for (const CCell& c : Cells)
        RowStart[c.Row + 1]++;
    for (DWORD r = 0; r < RowCount; r++)
        RowStart[r + 1] += RowStart[r];
    if (ColumnCount == 0) // an empty sheet still shows column A
    {
        ColumnCount = 1;
        ColumnNumeric.assign(1, 0);
        ColumnTextMax.assign(1, 0);
    }
    CurrentSheet = index;
    return TRUE;
}

CParserStatusEnum
CParserInterfaceXLSX::SelectTable(int index)
{
    if (Zip == NULL || index < 0 || index >= (int)Sheets.size())
        return psCount;
    if (index == CurrentSheet)
        return psOK;
    return LoadSheet(index) ? psOK : psParserError;
}

BOOL CParserInterfaceXLSX::GetTableName(int index, wchar_t* name, int nameMax)
{
    if (index < 0 || index >= (int)Sheets.size() || nameMax <= 0)
        return FALSE;
    lstrcpynW(name, Sheets[index].Name.c_str(), nameMax);
    return TRUE;
}

CParserStatusEnum
CParserInterfaceXLSX::FetchRecord(DWORD index)
{
    if (index >= RowCount)
        return psSeekError;
    RowCells.assign(ColumnCount, std::wstring());
    for (DWORD i = RowStart[index]; i < RowStart[index + 1]; i++)
    {
        const CCell& cell = Cells[i];
        const char* text = (cell.Text & XLSX_SHARED_FLAG) ? SharedText.c_str() + SharedOffsets[cell.Text & ~XLSX_SHARED_FLAG]
                                                          : SheetText.c_str() + cell.Text;
        RowCells[cell.Col] = Utf8ToWideX(text, strlen(text));
    }
    return psOK;
}

const char*
CParserInterfaceXLSX::GetCellText(DWORD index, size_t* textLen)
{
    TRACE_E("Invalid call to CParserInterfaceXLSX::GetCellText: the parser is Unicode");
    *textLen = 0;
    return "";
}

const wchar_t*
CParserInterfaceXLSX::GetCellTextW(DWORD index, size_t* textLen)
{
    if (index >= RowCells.size())
    {
        *textLen = 0;
        return L"";
    }
    *textLen = RowCells[index].size();
    return RowCells[index].c_str();
}

BOOL CParserInterfaceXLSX::GetFieldInfo(DWORD index, CFieldInfo* info)
{
    if (index >= ColumnCount)
        return FALSE;
    std::wstring name = ColumnLetters(index);
    if (info->Name == NULL)
        info->NameMax = (int)((name.size() + 1) * sizeof(wchar_t));
    else
        lstrcpynW((LPWSTR)info->Name, name.c_str(), info->NameMax / (int)sizeof(wchar_t));
    info->LeftAlign = ColumnNumeric[index] != 1;
    info->TextMax = ColumnTextMax[index] > 0 ? ColumnTextMax[index] : -1;
    info->FieldLen = -1;
    info->Decimals = -1;
    if (info->Type != NULL)
        lstrcpyn(info->Type, LoadStr(ColumnNumeric[index] == 1 ? IDS_FTYPE_NUM : IDS_FTYPE_CHAR), 100);
    return TRUE;
}

static void AppendXlsxInfo(HWND hEdit, int labelID, const std::wstring& value)
{
    std::wstring line = AnsiToWideX(LoadStr(labelID));
    line += L":\t";
    line += value;
    line += L"\r\n";
    SendMessageW(hEdit, EM_REPLACESEL, FALSE, (LPARAM)line.c_str());
}

BOOL CParserInterfaceXLSX::GetFileInfo(HWND hEdit)
{
    if (CurrentSheet < 0)
        return FALSE;

    SetWindowText(hEdit, "");
    DWORD tab = 80;
    SendMessage(hEdit, EM_SETTABSTOPS, 1, (LPARAM)&tab);
    SendMessageW(hEdit, EM_REPLACESEL, FALSE, (LPARAM)(AnsiToWideX(FileName) + L"\r\n\r\n").c_str());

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
        AppendXlsxInfo(hEdit, IDS_FINFO_MODIFIED, AnsiToWideX(buff));
    }
    char size[100];
    SalGeneral->PrintDiskSize(size, CQuadWord().SetUI64(FileSize), 1);
    AppendXlsxInfo(hEdit, IDS_FINFO_SIZE, AnsiToWideX(size));
    AppendXlsxInfo(hEdit, IDS_FINFO_FORMAT, AnsiToWideX(LoadStr(IDS_XLSX_FORMAT)));
    AppendXlsxInfo(hEdit, IDS_FINFO_SHEETCOUNT, std::to_wstring(Sheets.size()));
    AppendXlsxInfo(hEdit, IDS_FINFO_SHEET, Sheets[CurrentSheet].Name);
    AppendXlsxInfo(hEdit, IDS_FINFO_RECCOUNT, std::to_wstring(RowCount));
    AppendXlsxInfo(hEdit, IDS_FINFO_FIELDCOUNT, std::to_wstring(ColumnCount));
    if (SheetTruncated)
    {
        std::wstring note = AnsiToWideX(LoadStr(IDS_XLSX_TRUNCATED)) + L"\r\n";
        SendMessageW(hEdit, EM_REPLACESEL, FALSE, (LPARAM)note.c_str());
    }
    return TRUE;
}
