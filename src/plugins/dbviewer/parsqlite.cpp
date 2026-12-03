// SPDX-FileCopyrightText: 2026 Open Salamander Authors
// SPDX-License-Identifier: GPL-2.0-or-later

#include "precomp.h"

#include "sqlite/sqlite3.h"
#include "csvlib/csvlib.h"
#include "parser.h"
#include "dbviewer.rh"
#include "dbviewer.rh2"
#include "lang\lang.rh"

//****************************************************************************
//
// sqlite.dll
//
// Salamander ships SQLite as utils\sqlite.dll (also used by the core). It exports the whole API, so
// the plugin loads it at run time instead of linking its own copy of the engine.
//

struct CSQLiteApi
{
    decltype(&sqlite3_open_v2) open_v2;
    decltype(&sqlite3_close) close;
    decltype(&sqlite3_busy_timeout) busy_timeout;
    decltype(&sqlite3_prepare_v2) prepare_v2;
    decltype(&sqlite3_step) step;
    decltype(&sqlite3_reset) reset;
    decltype(&sqlite3_finalize) finalize;
    decltype(&sqlite3_bind_int64) bind_int64;
    decltype(&sqlite3_column_count) column_count;
    decltype(&sqlite3_column_type) column_type;
    decltype(&sqlite3_column_int64) column_int64;
    decltype(&sqlite3_column_text) column_text;
    decltype(&sqlite3_column_text16) column_text16;
    decltype(&sqlite3_column_bytes) column_bytes;
    decltype(&sqlite3_column_bytes16) column_bytes16;
    decltype(&sqlite3_column_name16) column_name16;
    decltype(&sqlite3_column_decltype) column_decltype;
    decltype(&sqlite3_errmsg) errmsg;
    decltype(&sqlite3_libversion) libversion;
    BOOL Ok;

    CSQLiteApi()
    {
        memset(this, 0, sizeof(*this));
        char path[MAX_PATH];
        DWORD len = GetModuleFileName(NULL, path, MAX_PATH); // salamand.exe
        char* slash = len > 0 && len < MAX_PATH ? strrchr(path, '\\') : NULL;
        if (slash == NULL || (slash - path) + sizeof("\\utils\\sqlite.dll") > MAX_PATH)
            return;
        strcpy(slash, "\\utils\\sqlite.dll");
        // never freed: other viewer windows may still use it, and FreeLibrary must not be called
        // while the plugin DLL itself is being unloaded
        HMODULE module = LoadLibrary(path);
        if (module == NULL)
        {
            TRACE_E("Cannot load " << path);
            return;
        }
#define LOAD_SQLITE_FUNC(name) name = (decltype(name))GetProcAddress(module, "sqlite3_" #name)
        LOAD_SQLITE_FUNC(open_v2);
        LOAD_SQLITE_FUNC(close);
        LOAD_SQLITE_FUNC(busy_timeout);
        LOAD_SQLITE_FUNC(prepare_v2);
        LOAD_SQLITE_FUNC(step);
        LOAD_SQLITE_FUNC(reset);
        LOAD_SQLITE_FUNC(finalize);
        LOAD_SQLITE_FUNC(bind_int64);
        LOAD_SQLITE_FUNC(column_count);
        LOAD_SQLITE_FUNC(column_type);
        LOAD_SQLITE_FUNC(column_int64);
        LOAD_SQLITE_FUNC(column_text);
        LOAD_SQLITE_FUNC(column_text16);
        LOAD_SQLITE_FUNC(column_bytes);
        LOAD_SQLITE_FUNC(column_bytes16);
        LOAD_SQLITE_FUNC(column_name16);
        LOAD_SQLITE_FUNC(column_decltype);
        LOAD_SQLITE_FUNC(errmsg);
        LOAD_SQLITE_FUNC(libversion);
#undef LOAD_SQLITE_FUNC
        Ok = open_v2 && close && busy_timeout && prepare_v2 && step && reset && finalize && bind_int64 &&
             column_count && column_type && column_int64 && column_text && column_text16 &&
             column_bytes && column_bytes16 && column_name16 && column_decltype && errmsg && libversion;
        if (!Ok)
            TRACE_E("sqlite.dll does not export all needed functions");
    }
};

static const CSQLiteApi* GetSQLiteApi()
{
    static CSQLiteApi api; // loaded once (thread-safe static initialization)
    return api.Ok ? &api : NULL;
}

//****************************************************************************
//
// helpers
//

static std::wstring ToWide(const char* s, UINT codePage)
{
    std::wstring out;
    int len = MultiByteToWideChar(codePage, 0, s, -1, NULL, 0);
    if (len > 1)
    {
        out.resize(len - 1);
        MultiByteToWideChar(codePage, 0, s, -1, &out[0], len);
    }
    return out;
}

static std::string FromWide(const wchar_t* s, UINT codePage)
{
    std::string out;
    int len = WideCharToMultiByte(codePage, 0, s, -1, NULL, 0, NULL, NULL);
    if (len > 1)
    {
        out.resize(len - 1);
        WideCharToMultiByte(codePage, 0, s, -1, &out[0], len, NULL, NULL);
    }
    return out;
}

// "name" with embedded quotes doubled, for use as an SQL identifier
static std::string QuoteIdentifier(const std::string& name)
{
    std::string out = "\"";
    for (char c : name)
    {
        if (c == '"')
            out += '"';
        out += c;
    }
    out += '"';
    return out;
}

// SQLite type affinity of a declared column type (https://sqlite.org/datatype3.html, 3.1):
// TRUE for INTEGER, REAL and NUMERIC affinity (shown right-aligned)
static BOOL HasNumericAffinity(const char* declType)
{
    if (declType == NULL || *declType == 0)
        return FALSE; // BLOB affinity
    std::string t = declType;
    for (char& c : t) // ASCII only: declared types may contain UTF-8 bytes
    {
        if (c >= 'a' && c <= 'z')
            c = c - 'a' + 'A';
    }
    if (t.find("INT") != std::string::npos)
        return TRUE;
    if (t.find("CHAR") != std::string::npos || t.find("CLOB") != std::string::npos || t.find("TEXT") != std::string::npos)
        return FALSE;
    if (t.find("BLOB") != std::string::npos)
        return FALSE;
    return TRUE; // REAL or NUMERIC
}

static void AppendText(HWND hEdit, const wchar_t* text)
{
    SendMessageW(hEdit, EM_REPLACESEL, FALSE, (LPARAM)text);
}

static void AppendLine(HWND hEdit, int labelID, const wchar_t* value)
{
    std::wstring line = ToWide(LoadStr(labelID), CP_ACP);
    line += L":\t";
    line += value;
    line += L"\r\n";
    AppendText(hEdit, line.c_str());
}

//****************************************************************************
//
// CParserInterfaceSQLite
//

CParserInterfaceSQLite::CParserInterfaceSQLite()
{
    Api = NULL;
    Db = NULL;
    FileName[0] = 0;
    CurrentTable = -1;
    RowCount = 0;
    RowidScan = NULL;
    RowidScanPos = 0;
    BlockQuery = NULL;
    OffsetQueryPos = (DWORD)-1;
    CachedBlock = (DWORD)-1;
    CachedRows = 0;
    CurrentRow = 0;
}

CParserInterfaceSQLite::~CParserInterfaceSQLite()
{
    CloseFile();
}

BOOL CParserInterfaceSQLite::IsSQLiteFile(const BYTE* header, int headerLen)
{
    return headerLen >= 16 && memcmp(header, "SQLite format 3", 16) == 0; // including the terminating 0
}

CParserStatusEnum
CParserInterfaceSQLite::SqlError()
{
    LastError.clear();
    if (Api != NULL && Db != NULL)
    {
        std::wstring msg = ToWide(Api->errmsg(Db), CP_UTF8);
        LastError = FromWide(msg.c_str(), CP_ACP);
    }
    return psParserError;
}

CParserStatusEnum
CParserInterfaceSQLite::OpenFile(const char* fileName)
{
    CloseFile();

    Api = GetSQLiteApi();
    if (Api == NULL)
        return psLibraryMissing;

    std::string pathUTF8 = FromWide(ToWide(fileName, CP_ACP).c_str(), CP_UTF8);
    if (Api->open_v2(pathUTF8.c_str(), &Db, SQLITE_OPEN_READONLY, NULL) != SQLITE_OK)
    {
        CParserStatusEnum status = SqlError();
        CloseFile();
        return status;
    }
    Api->busy_timeout(Db, 2000); // wait a little if another program is writing to the database

    // tables first, then views; SQLite's own tables (sqlite_sequence, sqlite_stat1, ...) are left out
    sqlite3_stmt* stmt = NULL;
    if (Api->prepare_v2(Db,
                        "SELECT name, type, sql FROM sqlite_master WHERE type IN ('table', 'view') "
                        "AND name NOT LIKE 'sqlite\\_%' ESCAPE '\\' ORDER BY type = 'view', name COLLATE NOCASE",
                        -1, &stmt, NULL) != SQLITE_OK)
    {
        CParserStatusEnum status = SqlError();
        CloseFile();
        return status;
    }
    int rc;
    while ((rc = Api->step(stmt)) == SQLITE_ROW)
    {
        CTable table;
        const char* name = (const char*)Api->column_text(stmt, 0);
        const char* type = (const char*)Api->column_text(stmt, 1);
        const char* sql = (const char*)Api->column_text(stmt, 2);
        table.NameUTF8 = name != NULL ? name : "";
        table.Name = ToWide(table.NameUTF8.c_str(), CP_UTF8);
        table.IsView = type != NULL && strcmp(type, "view") == 0;
        table.Sql = sql != NULL ? ToWide(sql, CP_UTF8) : L"";
        Tables.push_back(table);
    }
    Api->finalize(stmt);
    if (rc != SQLITE_DONE)
    {
        CParserStatusEnum status = SqlError();
        CloseFile();
        return status;
    }
    if (Tables.empty())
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

void CParserInterfaceSQLite::CloseTable()
{
    if (Api != NULL)
    {
        if (RowidScan != NULL)
            Api->finalize(RowidScan);
        if (BlockQuery != NULL)
            Api->finalize(BlockQuery);
    }
    RowidScan = NULL;
    BlockQuery = NULL;
    RowidScanPos = 0;
    OffsetQueryPos = (DWORD)-1;
    ColumnNames.clear();
    ColumnTypes.clear();
    ColumnNumeric.clear();
    ColumnTextMax.clear();
    RowCount = 0;
    RowidName.clear();
    BlockFirstRowid.clear();
    CachedBlock = (DWORD)-1;
    CachedRows = 0;
    Cells.clear();
    CurrentRow = 0;
    CurrentTable = -1;
}

void CParserInterfaceSQLite::CloseFile()
{
    CloseTable();
    if (Db != NULL && Api != NULL)
        Api->close(Db);
    Db = NULL;
    Tables.clear();
    FileName[0] = 0;
}

BOOL CParserInterfaceSQLite::GetTableName(int index, wchar_t* name, int nameMax)
{
    if (index < 0 || index >= (int)Tables.size() || nameMax <= 0)
        return FALSE;
    lstrcpynW(name, Tables[index].Name.c_str(), nameMax);
    return TRUE;
}

CParserStatusEnum
CParserInterfaceSQLite::SelectTable(int index)
{
    if (Db == NULL || index < 0 || index >= (int)Tables.size())
        return psCount;
    CloseTable();

    const CTable& table = Tables[index];
    std::string from = " FROM " + QuoteIdentifier(table.NameUTF8);

    // columns
    sqlite3_stmt* stmt = NULL;
    if (Api->prepare_v2(Db, ("SELECT *" + from).c_str(), -1, &stmt, NULL) != SQLITE_OK)
        return SqlError();
    int columns = Api->column_count(stmt);
    int i;
    for (i = 0; i < columns; i++)
    {
        const wchar_t* name = (const wchar_t*)Api->column_name16(stmt, i);
        const char* declType = Api->column_decltype(stmt, i);
        ColumnNames.push_back(name != NULL ? name : L"");
        ColumnTypes.push_back(declType != NULL ? FromWide(ToWide(declType, CP_UTF8).c_str(), CP_ACP) : "");
        ColumnNumeric.push_back(HasNumericAffinity(declType));
    }
    Api->finalize(stmt);

    // Page by rowid when the table has one. A column may shadow a rowid name, so use the first of
    // SQLite's three names that is not also a column name; views and WITHOUT ROWID tables have none.
    if (!table.IsView)
    {
        static const char* const rowidNames[] = {"rowid", "_rowid_", "oid"};
        for (const char* candidate : rowidNames)
        {
            BOOL shadowed = FALSE;
            for (i = 0; i < columns; i++)
            {
                if (_wcsicmp(ColumnNames[i].c_str(), ToWide(candidate, CP_ACP).c_str()) == 0)
                    shadowed = TRUE;
            }
            if (shadowed)
                continue;
            if (Api->prepare_v2(Db, ("SELECT " + std::string(candidate) + from + " LIMIT 0").c_str(), -1, &stmt, NULL) == SQLITE_OK)
            {
                Api->finalize(stmt);
                RowidName = candidate;
            }
            break; // the table either has a rowid under this name or none at all
        }
    }

    // row count
    if (Api->prepare_v2(Db, ("SELECT count(*)" + from).c_str(), -1, &stmt, NULL) != SQLITE_OK)
        return SqlError();
    int rc = Api->step(stmt);
    if (rc == SQLITE_ROW)
    {
        __int64 count = Api->column_int64(stmt, 0);
        RowCount = count > 0xFFFFFFFE ? 0xFFFFFFFE : (DWORD)count; // the viewer counts rows in a DWORD
    }
    Api->finalize(stmt);
    if (rc != SQLITE_ROW)
        return SqlError();

    // queries reading the rows
    std::string blockSql;
    if (!RowidName.empty())
    {
        if (Api->prepare_v2(Db, ("SELECT " + RowidName + from + " ORDER BY " + RowidName).c_str(), -1, &RowidScan, NULL) != SQLITE_OK)
            return SqlError();
        blockSql = "SELECT *" + from + " WHERE " + RowidName + " >= ?1 ORDER BY " + RowidName +
                   " LIMIT " + std::to_string(SQLITE_BLOCK_ROWS);
    }
    else
        blockSql = "SELECT *" + from + " LIMIT -1 OFFSET ?1";
    if (Api->prepare_v2(Db, blockSql.c_str(), -1, &BlockQuery, NULL) != SQLITE_OK)
        return SqlError();

    CurrentTable = index;

    // column widths: the longest text in the first block (up to 50 characters)
    ColumnTextMax.assign(columns, 0);
    if (RowCount > 0 && LoadBlock(0) == psOK)
    {
        DWORD row;
        for (row = 0; row < CachedRows; row++)
        {
            for (i = 0; i < columns; i++)
            {
                int len = (int)Cells[row * columns + i].size();
                if (len > ColumnTextMax[i])
                    ColumnTextMax[i] = min(len, 50);
            }
        }
    }
    return psOK;
}

CParserStatusEnum
CParserInterfaceSQLite::ExtendRowidIndex(DWORD block)
{
    while (BlockFirstRowid.size() <= block)
    {
        int rc = Api->step(RowidScan);
        if (rc == SQLITE_ROW)
        {
            if (RowidScanPos % SQLITE_BLOCK_ROWS == 0)
                BlockFirstRowid.push_back(Api->column_int64(RowidScan, 0));
            RowidScanPos++;
        }
        else if (rc == SQLITE_DONE)
            break; // fewer rows than counted (the table changed meanwhile)
        else
            return SqlError();
    }
    return psOK;
}

void CParserInterfaceSQLite::ReadRowIntoCache(DWORD rowInBlock)
{
    sqlite3_stmt* stmt = BlockQuery;
    size_t columns = ColumnNames.size();
    size_t base = rowInBlock * columns;
    if (Cells.size() < base + columns)
        Cells.resize(base + columns);
    for (size_t i = 0; i < columns; i++)
    {
        std::wstring& cell = Cells[base + i];
        switch (Api->column_type(stmt, (int)i))
        {
        case SQLITE_NULL:
            cell.clear();
            break;

        case SQLITE_BLOB:
        {
            char text[100];
            sprintf(text, LoadStr(IDS_SQLITE_BLOB), Api->column_bytes(stmt, (int)i));
            cell = ToWide(text, CP_ACP);
            break;
        }

        default: // integer, float, text: SQLite converts to text
        {
            const wchar_t* text = (const wchar_t*)Api->column_text16(stmt, (int)i);
            int bytes = Api->column_bytes16(stmt, (int)i);
            if (text != NULL)
                cell.assign(text, bytes / sizeof(wchar_t));
            else
                cell.clear();
            break;
        }
        }
    }
}

CParserStatusEnum
CParserInterfaceSQLite::LoadBlock(DWORD block)
{
    if (block == CachedBlock)
        return psOK;
    if (BlockQuery == NULL)
        return psCount;

    CachedBlock = (DWORD)-1;
    CachedRows = 0;
    DWORD first = block * SQLITE_BLOCK_ROWS;
    int rc = SQLITE_DONE;

    if (!RowidName.empty())
    {
        CParserStatusEnum status = ExtendRowidIndex(block);
        if (status != psOK)
            return status;
        if (block >= BlockFirstRowid.size())
            return psSeekError; // fewer rows than counted
        Api->reset(BlockQuery);
        Api->bind_int64(BlockQuery, 1, BlockFirstRowid[block]);
        while (CachedRows < SQLITE_BLOCK_ROWS && (rc = Api->step(BlockQuery)) == SQLITE_ROW)
            ReadRowIntoCache(CachedRows++);
    }
    else
    {
        // continue the running query when the blocks are read in order
        if (OffsetQueryPos != first)
        {
            Api->reset(BlockQuery);
            Api->bind_int64(BlockQuery, 1, first);
            OffsetQueryPos = first;
        }
        while (CachedRows < SQLITE_BLOCK_ROWS && (rc = Api->step(BlockQuery)) == SQLITE_ROW)
        {
            ReadRowIntoCache(CachedRows++);
            OffsetQueryPos++;
        }
        if (rc != SQLITE_ROW)
            OffsetQueryPos = (DWORD)-1; // finished or failed: start over next time
    }

    if (rc != SQLITE_ROW && rc != SQLITE_DONE)
        return SqlError();
    CachedBlock = block;
    return psOK;
}

CParserStatusEnum
CParserInterfaceSQLite::FetchRecord(DWORD index)
{
    if (index >= RowCount)
        return psSeekError;
    CParserStatusEnum status = LoadBlock(index / SQLITE_BLOCK_ROWS);
    if (status != psOK)
        return status;
    DWORD row = index % SQLITE_BLOCK_ROWS;
    if (row >= CachedRows)
        return psReadError; // fewer rows than counted (the table changed meanwhile)
    CurrentRow = row;
    return psOK;
}

const char*
CParserInterfaceSQLite::GetCellText(DWORD index, size_t* textLen)
{
    TRACE_E("Invalid call to CParserInterfaceSQLite::GetCellText: the parser is Unicode");
    *textLen = 0;
    return "";
}

const wchar_t*
CParserInterfaceSQLite::GetCellTextW(DWORD index, size_t* textLen)
{
    size_t columns = ColumnNames.size();
    if (index >= columns || (CurrentRow + 1) * columns > Cells.size())
    {
        *textLen = 0;
        return L"";
    }
    const std::wstring& cell = Cells[CurrentRow * columns + index];
    *textLen = cell.size();
    return cell.c_str();
}

BOOL CParserInterfaceSQLite::GetFieldInfo(DWORD index, CFieldInfo* info)
{
    if (index >= ColumnNames.size())
        return FALSE;

    const std::wstring& name = ColumnNames[index];
    if (info->Name == NULL)
        info->NameMax = (int)((name.size() + 1) * sizeof(wchar_t));
    else
        lstrcpynW((LPWSTR)info->Name, name.c_str(), info->NameMax / (int)sizeof(wchar_t));

    info->LeftAlign = !ColumnNumeric[index];
    info->TextMax = ColumnTextMax[index] > 0 ? ColumnTextMax[index] : -1;
    info->FieldLen = -1;
    info->Decimals = -1;
    if (info->Type != NULL)
        lstrcpyn(info->Type, ColumnTypes[index].empty() ? LoadStr(IDS_FTYPE_UNKOWN) : ColumnTypes[index].c_str(), 100);
    return TRUE;
}

BOOL CParserInterfaceSQLite::GetFileInfo(HWND hEdit)
{
    if (Db == NULL || CurrentTable < 0)
        return FALSE;

    SetWindowText(hEdit, "");
    DWORD tab = 80;
    SendMessage(hEdit, EM_SETTABSTOPS, 1, (LPARAM)&tab);

    AppendText(hEdit, (ToWide(FileName, CP_ACP) + L"\r\n\r\n").c_str());

    HANDLE file = CreateFile(FileName, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                             OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file != INVALID_HANDLE_VALUE)
    {
        FILETIME fileTime, localTime;
        SYSTEMTIME st;
        CQuadWord fileSize;
        DWORD err;
        GetFileTime(file, NULL, NULL, &fileTime);
        SalGeneral->SalGetFileSize(file, fileSize, err); // ignore errors
        CloseHandle(file);

        char buff[200];
        FileTimeToLocalFileTime(&fileTime, &localTime);
        FileTimeToSystemTime(&localTime, &st);
        GetDateFormat(LOCALE_USER_DEFAULT, DATE_LONGDATE, &st, NULL, buff, 100);
        strcat(buff, ", ");
        GetTimeFormat(LOCALE_USER_DEFAULT, LOCALE_NOUSEROVERRIDE, &st, NULL, buff + strlen(buff), 90);
        AppendLine(hEdit, IDS_FINFO_MODIFIED, ToWide(buff, CP_ACP).c_str());
        SalGeneral->PrintDiskSize(buff, fileSize, 1);
        AppendLine(hEdit, IDS_FINFO_SIZE, ToWide(buff, CP_ACP).c_str());
    }

    AppendLine(hEdit, IDS_FINFO_VERSION, (L"SQLite " + ToWide(Api->libversion(), CP_ACP)).c_str());
    AppendLine(hEdit, IDS_FINFO_TABLECOUNT, std::to_wstring(Tables.size()).c_str());
    AppendText(hEdit, L"\r\n");

    const CTable& table = Tables[CurrentTable];
    AppendLine(hEdit, table.IsView ? IDS_FINFO_VIEW : IDS_FINFO_TABLE, table.Name.c_str());
    AppendLine(hEdit, IDS_FINFO_RECCOUNT, std::to_wstring(RowCount).c_str());
    AppendLine(hEdit, IDS_FINFO_FIELDCOUNT, std::to_wstring(ColumnNames.size()).c_str());

    if (!table.Sql.empty())
    {
        std::wstring sql = L"\r\n";
        for (wchar_t c : table.Sql) // the edit control needs CR LF line ends
        {
            if (c == L'\n')
                sql += L'\r';
            if (c != L'\r')
                sql += c;
        }
        sql += L"\r\n";
        AppendText(hEdit, sql.c_str());
    }
    return TRUE;
}
