// SPDX-FileCopyrightText: 2023 Open Salamander Authors
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "csvlib/csvlib.h"

enum CParserStatusEnum
{
    psOK,
    psOOM, // out of memory
    psUnknownFile,
    psFileNotFound,
    psReadError,
    psWriteError,
    psSeekError,
    psNoMemoFile,
    psCorruptedMemo,
    psNoTables,       // the file is a database, but it contains no table or view to show
    psLibraryMissing, // a library needed for this format could not be loaded
    psParserError,    // a format-specific error; GetLastErrorText() describes it
    psCount,          // unknown error

    psMask = 0xF0000000,       // special flag bits
    psSystemError = 0x70000000 // lower 28 bits contain OS error
};

bool IsUTF8Encoded(const char* s, int cnt);

struct CFieldInfo
{
    char* Name;     // if Name is NULL, the required length is stored in NameMax
    int NameMax;    // if Name != NULL, specifies the buffer size (NameMax equals the number of characters plus the terminator)
    BOOL LeftAlign; // where the text should be aligned when displayed
    int TextMax;    // maximum number of characters shown in this column; -1 if unknown to the parser
    int FieldLen;   // # of bytes in the file used by this field
    char* Type;     // must point to a char[100] buffer where the column type will be written
    int Decimals;   // number of digits after the decimal point; -1 if unknown
};

//****************************************************************************
//
// CParserInterfaceAbstract
//

class CParserInterfaceAbstract
{
public:
    CParserInterfaceAbstract() : bShowingError(false) {};

    // identify the parser ("dbf", "csv", ...)
    virtual const char* GetParserName() = 0;

    // called to open the requested file
    virtual CParserStatusEnum OpenFile(const char* fileName) = 0;

    // called to close the currently opened file; pairs with OpenFile
    // after CloseFile is called, the interface is considered invalid
    virtual void CloseFile() = 0;

    //
    // the following methods are meaningful only when a file is open
    //

    // fill the provided edit control with database information
    virtual BOOL GetFileInfo(HWND hEdit) = 0;

    // return the number of rows
    virtual DWORD GetRecordCount() = 0;

    // return the number of columns
    virtual DWORD GetFieldCount() = 0;

    // retrieve column information
    virtual BOOL GetFieldInfo(DWORD index, CFieldInfo* info) = 0;

    // prepare the relevant row in the buffer; this function is called before GetCellText
    virtual CParserStatusEnum FetchRecord(DWORD index) = 0;

    // called after FetchRecord and returns the text and its length from the corresponding column
    virtual const char* GetCellText(DWORD index, size_t* textLen) = 0;
    virtual const wchar_t* GetCellTextW(DWORD index, size_t* textLen) = 0;

    // called after FetchRecord and returns TRUE if the row is marked as deleted
    virtual BOOL IsRecordDeleted() = 0;

    // Text encoding. A Unicode parser returns column names as wchar_t strings from GetFieldInfo
    // (NameMax in bytes) and cell text from GetCellTextW; otherwise GetCellText (8-bit) is used.
    virtual BOOL GetIsUnicode() { return FALSE; }
    // TRUE if the source text is UTF-8 (shown as the encoding of the file)
    virtual BOOL GetIsUTF8() { return FALSE; }

    // Sources with several tables (database tables and views, workbook sheets). Single-table
    // formats keep these defaults. After SelectTable succeeds, the record and field counts, the
    // field info and the cells refer to the newly selected table.
    virtual int GetTableCount() { return 1; }
    virtual BOOL GetTableName(int index, wchar_t* name, int nameMax) { return FALSE; }
    virtual int GetCurrentTable() { return 0; }
    virtual CParserStatusEnum SelectTable(int index) { return index == 0 ? psOK : psCount; }

    // describes the last psParserError (NULL if there is no description)
    virtual const char* GetLastErrorText() { return NULL; }

    void ShowParserError(HWND hParent, CParserStatusEnum status);

protected:
    bool bShowingError;
};

//****************************************************************************
//
// CParserInterfaceDBF
//

class cDBF;
struct _dbf_header;
struct _dbf_field;
enum tagDBFStatus;

class CParserInterfaceDBF : public CParserInterfaceAbstract
{
private:
    cDBF* Dbf; // interface to the DBF library

    // the following variables are valid if Dbf != NULL

    _dbf_header* DbfHdr;     // data extracted from the opened database
    _dbf_field* DbfFields;   // pointer to the list of columns
    char* Record;            // buffer used for retrieving records from the database
    char FileName[MAX_PATH]; // path to the opened file

public:
    // constructor
    CParserInterfaceDBF();

    // implementation of virtual-pure methods
    virtual const char* GetParserName() { return "dbf"; }

    virtual CParserStatusEnum OpenFile(const char* fileName);
    virtual void CloseFile();

    virtual BOOL GetFileInfo(HWND hEdit);
    virtual DWORD GetRecordCount();
    virtual DWORD GetFieldCount();
    virtual BOOL GetFieldInfo(DWORD index, CFieldInfo* info);
    virtual CParserStatusEnum FetchRecord(DWORD index);
    virtual const char* GetCellText(DWORD index, size_t* textLen);
    virtual const wchar_t* GetCellTextW(DWORD index, size_t* textLen);
    virtual BOOL IsRecordDeleted();

private:
    // helpers
    CParserStatusEnum TranslateDBFStatus(tagDBFStatus status);
};

//****************************************************************************
//
// CParserInterfaceCSV
//

enum CCSVParserStatus;
struct CCSVConfig;

class CParserInterfaceCSV : public CParserInterfaceAbstract
{
private:
    CCSVParserBase* Csv;     // interface to the CSV library
    char FileName[MAX_PATH]; // path to the opened file
    const CCSVConfig* Config;
    BOOL IsUnicode;
    BOOL IsUTF8;

public:
    // constructor
    CParserInterfaceCSV(CCSVConfig* config);

    // implementation of virtual-pure methods
    virtual const char* GetParserName() { return "csv"; }

    virtual CParserStatusEnum OpenFile(const char* fileName);
    virtual void CloseFile();

    virtual BOOL GetFileInfo(HWND hEdit);
    virtual BOOL GetIsUnicode() { return IsUnicode; };
    virtual BOOL GetIsUTF8() { return IsUTF8; };
    virtual DWORD GetRecordCount();
    virtual DWORD GetFieldCount();
    virtual BOOL GetFieldInfo(DWORD index, CFieldInfo* info);
    virtual CParserStatusEnum FetchRecord(DWORD index);
    virtual const char* GetCellText(DWORD index, size_t* textLen);
    virtual const wchar_t* GetCellTextW(DWORD index, size_t* textLen);
    virtual BOOL IsRecordDeleted();

private:
    // helpers
    CParserStatusEnum TranslateCSVStatus(CCSVParserStatus status);
};

//****************************************************************************
//
// CParserInterfaceSQLite
//
// SQLite databases, opened read-only through Salamander's utils\sqlite.dll. Every table and view is
// a selectable table. Rows are read in blocks of SQLITE_BLOCK_ROWS and cached as UTF-16 text.
// Tables with a rowid are paged by rowid through a sparse index (the rowid of every block's first
// row, extended lazily), so any block is reached directly; views and WITHOUT ROWID tables are paged
// with LIMIT/OFFSET, continuing the running query when blocks are read in order.
//

struct sqlite3;
struct sqlite3_stmt;
struct CSQLiteApi;

#define SQLITE_BLOCK_ROWS 256

class CParserInterfaceSQLite : public CParserInterfaceAbstract
{
private:
    struct CTable
    {
        std::wstring Name;
        std::string NameUTF8;
        BOOL IsView;
        std::wstring Sql; // CREATE statement
    };

    const CSQLiteApi* Api; // NULL if sqlite.dll could not be loaded
    sqlite3* Db;
    char FileName[MAX_PATH];
    std::string LastError;
    std::vector<CTable> Tables;
    int CurrentTable;

    // the selected table
    std::vector<std::wstring> ColumnNames;
    std::vector<std::string> ColumnTypes; // declared types (ANSI, for the Fields dialog)
    std::vector<BOOL> ColumnNumeric;      // numeric affinity -> right-aligned
    std::vector<int> ColumnTextMax;       // longest text in the first block (for the column width)
    DWORD RowCount;
    std::string RowidName;                // "rowid" / "_rowid_" / "oid", empty = page with OFFSET
    std::vector<__int64> BlockFirstRowid; // rowid of the first row of each block (rowid paging)
    sqlite3_stmt* RowidScan;              // running "SELECT rowid ... ORDER BY rowid" extending BlockFirstRowid
    DWORD RowidScanPos;                   // number of rowids RowidScan has returned
    sqlite3_stmt* BlockQuery;             // query reading one block
    DWORD OffsetQueryPos;                 // OFFSET paging: index of the next row BlockQuery returns, or -1

    // cached block
    DWORD CachedBlock; // -1 = none
    DWORD CachedRows;
    std::vector<std::wstring> Cells; // CachedRows * ColumnNames.size()
    DWORD CurrentRow;                // row inside the cached block set by FetchRecord

public:
    CParserInterfaceSQLite();
    virtual ~CParserInterfaceSQLite();

    // TRUE if the file starts with the SQLite header
    static BOOL IsSQLiteFile(const BYTE* header, int headerLen);

    virtual const char* GetParserName() { return "sqlite"; }

    virtual CParserStatusEnum OpenFile(const char* fileName);
    virtual void CloseFile();

    virtual BOOL GetFileInfo(HWND hEdit);
    virtual DWORD GetRecordCount() { return RowCount; }
    virtual DWORD GetFieldCount() { return (DWORD)ColumnNames.size(); }
    virtual BOOL GetFieldInfo(DWORD index, CFieldInfo* info);
    virtual CParserStatusEnum FetchRecord(DWORD index);
    virtual const char* GetCellText(DWORD index, size_t* textLen);
    virtual const wchar_t* GetCellTextW(DWORD index, size_t* textLen);
    virtual BOOL IsRecordDeleted() { return FALSE; }

    virtual BOOL GetIsUnicode() { return TRUE; }
    virtual BOOL GetIsUTF8() { return TRUE; }

    virtual int GetTableCount() { return (int)Tables.size(); }
    virtual BOOL GetTableName(int index, wchar_t* name, int nameMax);
    virtual int GetCurrentTable() { return CurrentTable; }
    virtual CParserStatusEnum SelectTable(int index);

    virtual const char* GetLastErrorText() { return LastError.empty() ? NULL : LastError.c_str(); }

private:
    CParserStatusEnum SqlError(); // stores sqlite3_errmsg as LastError, returns psParserError
    void CloseTable();
    CParserStatusEnum LoadBlock(DWORD block);
    CParserStatusEnum ExtendRowidIndex(DWORD block); // makes BlockFirstRowid cover 'block'
    void ReadRowIntoCache(DWORD rowInBlock);
};

//****************************************************************************
//
// CParserInterfaceJSON
//
// JSON files, read as UTF-8:
// - JSON Lines (one value per line): each non-empty line is a record
// - a top-level array: each element is a record
// - a top-level object: each member whose value is an array is a table of records; an object
//   without such members is a single record
// Opening scans the file once, recording where each record starts and ends and collecting the
// columns (the union of the object keys, in first-seen order). Rows are parsed again when they are
// fetched. Non-object records (and invalid JSON Lines) are shown in a "(value)" column.
//

#define JSON_MAX_COLUMNS 1000

class CParserInterfaceJSON : public CParserInterfaceAbstract
{
public:
    enum CMode
    {
        jmLines,
        jmArray,
        jmObject,
    };

private:
    struct CSpan
    {
        unsigned __int64 Offset;
        DWORD Length;
    };
    struct CColumn
    {
        std::wstring Name;
        BOOL Numeric; // every non-null value seen is a number
        int TextMax;  // longest value seen (bytes, up to 50)
    };
    struct CTable
    {
        std::wstring Name;
        std::vector<CSpan> Rows;
        std::vector<CColumn> Columns;
        std::map<std::string, int> Keys; // key (UTF-8, as in the file) -> column index
        int ValueColumn;                 // index of the "(value)" column, or -1
        int SkippedColumns;              // keys beyond JSON_MAX_COLUMNS
    };

    HANDLE File;
    char FileName[MAX_PATH];
    unsigned __int64 FileSize;
    CMode Mode;
    std::string LastError;
    std::vector<CTable> Tables;
    int CurrentTable;

    // read-ahead buffer for fetching rows
    std::string ReadBuffer;
    unsigned __int64 ReadBufferOffset;

    std::string Record;              // bytes of the fetched record
    std::vector<std::wstring> Cells; // cells of the fetched record

public:
    CParserInterfaceJSON();
    virtual ~CParserInterfaceJSON();

    // TRUE if the file should be tried as JSON: a JSON extension, or content starting with '{' or '['
    static BOOL IsJSONCandidate(const char* fileName, const BYTE* header, int headerLen, BOOL* jsonExtension);

    virtual const char* GetParserName() { return "json"; }

    virtual CParserStatusEnum OpenFile(const char* fileName);
    virtual void CloseFile();

    virtual BOOL GetFileInfo(HWND hEdit);
    virtual DWORD GetRecordCount();
    virtual DWORD GetFieldCount();
    virtual BOOL GetFieldInfo(DWORD index, CFieldInfo* info);
    virtual CParserStatusEnum FetchRecord(DWORD index);
    virtual const char* GetCellText(DWORD index, size_t* textLen);
    virtual const wchar_t* GetCellTextW(DWORD index, size_t* textLen);
    virtual BOOL IsRecordDeleted() { return FALSE; }

    virtual BOOL GetIsUnicode() { return TRUE; }
    virtual BOOL GetIsUTF8() { return TRUE; }

    virtual int GetTableCount() { return (int)Tables.size(); }
    virtual BOOL GetTableName(int index, wchar_t* name, int nameMax);
    virtual int GetCurrentTable() { return CurrentTable; }
    virtual CParserStatusEnum SelectTable(int index);

    virtual const char* GetLastErrorText() { return LastError.empty() ? NULL : LastError.c_str(); }

private:
    CParserStatusEnum Scan(unsigned __int64 dataStart, BOOL jsonLinesExtension);
    CParserStatusEnum ScanLines(unsigned __int64 dataStart);
    CParserStatusEnum ScanStructure(unsigned __int64 dataStart);
    // registers a record: its span, and its keys as columns; 'bytes' holds the record, or only its
    // start if it is longer than JSON_MAX_RECORD_SIZE (then it is shown as a raw value)
    void AddRecord(CTable& table, unsigned __int64 offset, unsigned __int64 length, const std::string& bytes);
    int FindOrAddColumn(CTable& table, const char* key, size_t keyLen);
    BOOL ReadSpan(const CSpan& span, std::string& out);
    CParserStatusEnum SyntaxError(unsigned __int64 offset);
};

//****************************************************************************
//
// CParserInterfaceXLSX
//
// Excel workbooks (.xlsx, .xlsm): a ZIP of XML parts, read with CZipReader and XmlLite. Every
// worksheet is a table; columns are named A, B, C, ... and row numbers match the sheet. The
// selected sheet is parsed completely into a compact store (one record per non-empty cell plus
// UTF-8 text); shared strings and number formats are read when the file is opened. Numbers are
// shown with up to 15 significant digits, cells with a date/time format as ISO dates/times.
//

class CZipReader;
class CSalamanderZLIBAbstract;
struct IXmlReader;

class CParserInterfaceXLSX : public CParserInterfaceAbstract
{
private:
    struct CSheet
    {
        std::wstring Name;
        std::string Part; // ZIP entry name of the worksheet XML
    };
    struct CCell
    {
        DWORD Row;  // 0-based
        DWORD Col;  // 0-based
        DWORD Text; // offset into SheetText, or (shared string index | XLSX_SHARED_FLAG)
    };

    CSalamanderZLIBAbstract* ZLib;
    HANDLE File;
    char FileName[MAX_PATH];
    unsigned __int64 FileSize;
    CZipReader* Zip;
    std::string LastError;
    std::vector<CSheet> Sheets;
    int CurrentSheet;

    BOOL Date1904;               // dates count from 1904 instead of 1900
    std::vector<BYTE> StyleKind; // per cell style (cellXfs index): 0 number, 1 date, 2 time, 3 date and time
    std::string SharedText;      // shared strings, UTF-8, each 0-terminated
    std::vector<DWORD> SharedOffsets;

    // the selected sheet
    std::string SheetText; // cell texts that are not shared strings, UTF-8, each 0-terminated
    std::vector<CCell> Cells;
    std::vector<DWORD> RowStart; // index of each row's first cell in Cells (RowCount + 1 entries)
    DWORD RowCount;
    DWORD ColumnCount;
    std::vector<BYTE> ColumnNumeric; // 0 = no value yet, 1 = only numbers/dates, 2 = other values
    std::vector<int> ColumnTextMax;
    BOOL SheetTruncated; // the sheet exceeded the size limits and was read only partly

    std::vector<std::wstring> RowCells; // cells of the fetched row

public:
    CParserInterfaceXLSX(CSalamanderZLIBAbstract* zlib);
    virtual ~CParserInterfaceXLSX();

    // 1 = ZIP that may be a workbook, 2 = OLE compound file with a workbook extension (encrypted
    // workbook or legacy .xls), 0 = neither; *xlsxExtension is set for .xlsx/.xlsm/.xls names
    static int CheckFile(const char* fileName, const BYTE* header, int headerLen, BOOL* xlsxExtension);

    virtual const char* GetParserName() { return "xlsx"; }

    virtual CParserStatusEnum OpenFile(const char* fileName);
    virtual void CloseFile();

    virtual BOOL GetFileInfo(HWND hEdit);
    virtual DWORD GetRecordCount() { return RowCount; }
    virtual DWORD GetFieldCount() { return ColumnCount; }
    virtual BOOL GetFieldInfo(DWORD index, CFieldInfo* info);
    virtual CParserStatusEnum FetchRecord(DWORD index);
    virtual const char* GetCellText(DWORD index, size_t* textLen);
    virtual const wchar_t* GetCellTextW(DWORD index, size_t* textLen);
    virtual BOOL IsRecordDeleted() { return FALSE; }

    virtual BOOL GetIsUnicode() { return TRUE; }
    virtual BOOL GetIsUTF8() { return TRUE; }

    virtual int GetTableCount() { return (int)Sheets.size(); }
    virtual BOOL GetTableName(int index, wchar_t* name, int nameMax);
    virtual int GetCurrentTable() { return CurrentSheet; }
    virtual CParserStatusEnum SelectTable(int index);

    virtual const char* GetLastErrorText() { return LastError.empty() ? NULL : LastError.c_str(); }

private:
    CParserStatusEnum Error(const char* reason);
    // opens a ZIP part for reading with XmlLite; returns NULL (and sets LastError) on failure
    IXmlReader* OpenXmlPart(const std::string& part);
    // reads a .rels part: relationship Id -> (Type, resolved target part name)
    BOOL ReadRelationships(const std::string& relsPart, const std::string& baseDir,
                           std::map<std::wstring, std::pair<std::wstring, std::string>>& rels);
    BOOL ReadWorkbook(const std::string& workbookPart);
    BOOL ReadSharedStrings(const std::string& part);
    BOOL ReadStyles(const std::string& part);
    BOOL LoadSheet(int index);
    void FreeSheet();
};

//****************************************************************************
//
// CParserInterfaceParquet
//
// Apache Parquet files. The footer (schema, row groups, column chunks) is read when the file is
// opened; row groups are decoded one at a time when their rows are fetched (the last one is kept).
// Leaf columns are shown with dotted names; columns inside repeated groups (lists, maps) are
// shown as "(nested)". Codecs: uncompressed, Snappy, GZIP, ZSTD, LZ4_RAW. Encodings: PLAIN,
// dictionary, RLE/bit-packed, DELTA_BINARY_PACKED, DELTA_LENGTH_BYTE_ARRAY, DELTA_BYTE_ARRAY,
// BYTE_STREAM_SPLIT; data pages v1 and v2.
//

struct CParquetState; // defined in parparquet.cpp

class CParserInterfaceParquet : public CParserInterfaceAbstract
{
private:
    CParquetState* S;

public:
    CParserInterfaceParquet(CSalamanderZLIBAbstract* zlib);
    virtual ~CParserInterfaceParquet();

    // TRUE if the file starts with the Parquet magic; *parquetExtension is set for .parquet names
    static BOOL IsParquetFile(const char* fileName, const BYTE* header, int headerLen, BOOL* parquetExtension);

    virtual const char* GetParserName() { return "parquet"; }

    virtual CParserStatusEnum OpenFile(const char* fileName);
    virtual void CloseFile();

    virtual BOOL GetFileInfo(HWND hEdit);
    virtual DWORD GetRecordCount();
    virtual DWORD GetFieldCount();
    virtual BOOL GetFieldInfo(DWORD index, CFieldInfo* info);
    virtual CParserStatusEnum FetchRecord(DWORD index);
    virtual const char* GetCellText(DWORD index, size_t* textLen);
    virtual const wchar_t* GetCellTextW(DWORD index, size_t* textLen);
    virtual BOOL IsRecordDeleted() { return FALSE; }

    virtual BOOL GetIsUnicode() { return TRUE; }
    virtual BOOL GetIsUTF8() { return TRUE; }

    virtual const char* GetLastErrorText();
};
