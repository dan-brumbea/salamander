// SPDX-FileCopyrightText: 2023 Open Salamander Authors
// SPDX-License-Identifier: GPL-2.0-or-later

#include "precomp.h"

#include "data.h"
#include "parser.h"
#include "renderer.h"
#include "dialogs.h"
#include "dbviewer.h"
#include "dbviewer.rh"
#include "dbviewer.rh2"
#include "lang\lang.rh"

//****************************************************************************
//
// CDatabase
//

CDatabase::CDatabase()
    : Columns(50, 50), VisibleColumns(50, 50)
{
    FileName = NULL;
    Parser = NULL;
    Renderer = NULL;
    IsUnicode = IsUTF8 = FALSE;
}

CDatabase::~CDatabase()
{
    Close();
}

CParserInterfaceAbstract*
CDatabase::CreateParser(const char* fileName, CParserStatusEnum* status)
{
    // formats recognized by a signature at the start of the file
    BYTE header[64];
    int headerLen = 0;
    FILE* f = fopen(fileName, "rb");
    if (f != NULL)
    {
        headerLen = (int)fread(header, 1, sizeof(header), f);
        fclose(f);
    }

    CParserInterfaceAbstract* parser;
    if (CParserInterfaceSQLite::IsSQLiteFile(header, headerLen))
    {
        parser = new CParserInterfaceSQLite();
        if (parser != NULL)
            *status = parser->OpenFile(fileName);
        return parser;
    }

    // Parquet
    BOOL parquetExtension;
    if (CParserInterfaceParquet::IsParquetFile(fileName, header, headerLen, &parquetExtension) || parquetExtension)
    {
        parser = new CParserInterfaceParquet(SalGeneral->GetSalamanderZLIB());
        if (parser != NULL)
            *status = parser->OpenFile(fileName);
        return parser; // a .parquet file that fails shows why
    }

    // Excel workbooks (ZIP); other ZIP files fall through to the formats below
    BOOL xlsxExtension;
    if (CParserInterfaceXLSX::CheckFile(fileName, header, headerLen, &xlsxExtension) != 0)
    {
        parser = new CParserInterfaceXLSX(SalGeneral->GetSalamanderZLIB());
        if (parser == NULL)
            return NULL;
        *status = parser->OpenFile(fileName);
        if (*status == psOK || xlsxExtension) // a workbook that fails shows why
            return parser;
        delete parser;
    }

    // JSON: by extension, or by content starting with '{' or '['; text that only looks like JSON
    // falls through to the formats below
    BOOL jsonExtension;
    if (CParserInterfaceJSON::IsJSONCandidate(fileName, header, headerLen, &jsonExtension))
    {
        parser = new CParserInterfaceJSON();
        if (parser == NULL)
            return NULL;
        *status = parser->OpenFile(fileName);
        if (*status == psOK || jsonExtension) // a .json file that fails shows the JSON error
            return parser;
        delete parser;
    }

    // try to open the file as a DBF
    parser = new CParserInterfaceDBF();
    if (parser == NULL)
        return NULL;
    *status = parser->OpenFile(fileName);
    if (*status == psOK)
        return parser;
    delete parser;

    // if that failed, open it as a CSV
    parser = new CParserInterfaceCSV(&Renderer->Viewer->CfgCSV);
    if (parser != NULL)
        *status = parser->OpenFile(fileName);
    return parser;
}

BOOL CDatabase::Open(const char* fileName)
{
    if (IsOpened())
    {
        Close();
    }

    CParserStatusEnum status = psOOM;
    Parser = CreateParser(fileName, &status);
    if (Parser == NULL)
    {
        SalGeneral->SalMessageBox(Renderer->HWindow, LoadStr(IDS_DBFE_OOM),
                                  LoadStr(IDS_PLUGINNAME), MB_OK | MB_ICONEXCLAMATION);
        return FALSE;
    }
    if (status != psOK)
    {
        Parser->ShowParserError(Renderer->HWindow, status); // before Close, which deletes the parser
        Close();
        return FALSE;
    }
    IsUnicode = Parser->GetIsUnicode();
    IsUTF8 = Parser->GetIsUTF8();

    FileName = SalGeneral->DupStr(fileName);
    if (FileName == NULL)
    {
        Parser->ShowParserError(Renderer->HWindow, psOOM);
        Close();
        return FALSE;
    }

    if (!BuildColumns())
    {
        Close();
        return FALSE;
    }
    return TRUE;
}

BOOL CDatabase::BuildColumns()
{
    FreeColumns();

    CDatabaseColumn column;
    CFieldInfo fieldInfo;

    char type[100];
    fieldInfo.Type = type;

    HDC hDC = GetDC(NULL);
    HFONT oldFont = (HFONT)SelectObject(hDC, Renderer->HFont);
    SIZE sz;

    BOOL ok = TRUE;
    DWORD i;
    for (i = 0; i < Parser->GetFieldCount(); i++)
    {
        // retrieve the required buffer size for the column name
        fieldInfo.Name = NULL;
        if (!Parser->GetFieldInfo(i, &fieldInfo))
            break;

        fieldInfo.Name = (char*)malloc(fieldInfo.NameMax);
        if (fieldInfo.Name == NULL)
        {
            Parser->ShowParserError(Renderer->HWindow, psOOM);
            ok = FALSE;
            break;
        }

        // retrieve the column name and the type
        Parser->GetFieldInfo(i, &fieldInfo);
        column.Type = SalGeneral->DupStr(type);
        if (column.Type == NULL)
        {
            free(fieldInfo.Name);
            Parser->ShowParserError(Renderer->HWindow, psOOM);
            ok = FALSE;
            break;
        }

        column.Name = fieldInfo.Name;
        column.LeftAlign = fieldInfo.LeftAlign;
        column.Length = fieldInfo.TextMax;
        column.FieldLen = fieldInfo.FieldLen;
        column.Decimals = fieldInfo.Decimals;

        // compute the column width from the number of characters in the column
        // if the column header is wider, use that instead
        if (!IsUnicode)
            GetTextExtentPoint32A(hDC, column.Name, (int)strlen(column.Name), &sz);
        else
            GetTextExtentPoint32W(hDC, (LPWSTR)column.Name, (int)wcslen((LPWSTR)column.Name), &sz);
        column.Width = sz.cx;

        // if the parser can estimate the maximum number of characters, estimate the column width
        if (fieldInfo.TextMax > 0)
        {
            int width = Renderer->CharAvgWidth * fieldInfo.TextMax;
            if (width > column.Width)
                column.Width = width;
        }
        column.Width += 2 * Renderer->LeftTextMargin + 1;

        column.OriginalIndex = i;
        column.Visible = TRUE;

        Columns.Add(column);
        if (!Columns.IsGood())
        {
            Columns.ResetState();
            free(column.Name);
            SalGeneral->Free(column.Type);
            Parser->ShowParserError(Renderer->HWindow, psOOM);
            ok = FALSE;
            break;
        }
        ColumnsDirty = TRUE;
    }

    SelectObject(hDC, oldFont);
    ReleaseDC(NULL, hDC);

    if (ok && Columns.Count == 0)
    {
        SalGeneral->SalMessageBox(Renderer->HWindow, LoadStr(IDS_NOVALIDCOLUMN),
                                  LoadStr(IDS_PLUGINNAME), MB_OK | MB_ICONEXCLAMATION);
        ok = FALSE;
    }
    return ok;
}

void CDatabase::FreeColumns()
{
    int i;
    for (i = 0; i < Columns.Count; i++)
    {
        if (Columns[i].Name != NULL)
            free(Columns[i].Name);
        if (Columns[i].Type != NULL)
            SalGeneral->Free(Columns[i].Type);
    }
    Columns.DestroyMembers();
    ColumnsDirty = FALSE;
    VisibleColumns.DestroyMembers();
    VisibleColumnCount = 0;
    VisibleColumnsWidth = 0;
}

void CDatabase::Close()
{
    if (FileName != NULL)
    {
        SalGeneral->Free(FileName);
        FileName = NULL;
    }
    if (Parser != NULL)
    {
        Parser->CloseFile();
        delete Parser;
        Parser = NULL;
    }
    FreeColumns();
}

int CDatabase::GetTableCount()
{
    return Parser != NULL ? Parser->GetTableCount() : 0;
}

BOOL CDatabase::GetTableName(int index, wchar_t* name, int nameMax)
{
    return Parser != NULL && Parser->GetTableName(index, name, nameMax);
}

int CDatabase::GetCurrentTable()
{
    return Parser != NULL ? Parser->GetCurrentTable() : -1;
}

BOOL CDatabase::SelectTable(int index)
{
    if (Parser == NULL)
        return FALSE;
    if (index == Parser->GetCurrentTable())
        return TRUE;
    CParserStatusEnum status = Parser->SelectTable(index);
    if (status != psOK)
    {
        Parser->ShowParserError(Renderer->HWindow, status);
        Close();
        return FALSE;
    }
    if (!BuildColumns())
    {
        Close();
        return FALSE;
    }
    return TRUE;
}

const char*
CDatabase::GetParserName()
{
    return Parser == NULL ? "" : Parser->GetParserName();
}

BOOL CDatabase::GetFileInfo(HWND hEdit)
{
    if (Parser == NULL)
    {
        TRACE_E("Invalid call to CDatabase::GetFileInfo: Parser == NULL");
        return 0;
    }
    return Parser->GetFileInfo(hEdit);
}

int CDatabase::GetRowCount()
{
    if (Parser == NULL)
    {
        TRACE_E("Invalid call to CDatabase::GetRowCount: Parser == NULL");
        return 0;
    }
    return Parser->GetRecordCount();
}

void CDatabase::UpdateColumnsInfo()
{
    if (ColumnsDirty)
    {
        VisibleColumnsWidth = 0;
        VisibleColumnCount = 0;
        VisibleColumns.DestroyMembers();
        int i;
        for (i = 0; i < Columns.Count; i++)
        {
            CDatabaseColumn* column = &Columns[i];
            if (column->Visible)
            {
                VisibleColumns.Add(i);
                VisibleColumnsWidth += column->Width;
                VisibleColumnCount++;
            }
        }
        ColumnsDirty = FALSE;
    }
}

const CDatabaseColumn*
CDatabase::GetVisibleColumn(int index)
{
    if (ColumnsDirty)
        UpdateColumnsInfo();
    return &Columns[VisibleColumns[index]];
}

int CDatabase::GetVisibleColumnsWidth()
{
    if (ColumnsDirty)
        UpdateColumnsInfo();
    return VisibleColumnsWidth;
}

int CDatabase::GetVisibleColumnCount()
{
    if (ColumnsDirty)
        UpdateColumnsInfo();
    return VisibleColumnCount;
}

int CDatabase::GetVisibleColumnX(int colIndex)
{
    int x = 0;
    int j = 0;
    int i;
    for (i = 0; i < Columns.Count; i++)
    {
        CDatabaseColumn* column = &Columns[i];
        if (column->Visible)
        {
            if (colIndex == j)
                return x;
            x += column->Width;
            j++;
        }
    }
    return -1;
}

BOOL CDatabase::FetchRecord(HWND hParent, DWORD rowIndex)
{
    if (Parser == NULL)
    {
        TRACE_E("Invalid call to CDatabase::FetchRecord");
        return FALSE;
    }

    if (rowIndex >= Parser->GetRecordCount())
        return FALSE;

    CParserStatusEnum status = Parser->FetchRecord(rowIndex);
    if (status != psOK)
    {
        Parser->ShowParserError(hParent, status);
        return FALSE;
    }

    return TRUE;
}

const char*
CDatabase::GetCellText(const CDatabaseColumn* column, size_t* textLen)
{
    if (Parser == NULL)
    {
        TRACE_E("Invalid call to CDatabase::GetCellText");
        return FALSE;
    }
    return Parser->GetCellText(column->OriginalIndex, textLen);
}

const wchar_t*
CDatabase::GetCellTextW(const CDatabaseColumn* column, size_t* textLen)
{
    if (Parser == NULL)
    {
        TRACE_E("Invalid call to CDatabase::GetCellTextW");
        return FALSE;
    }
    return Parser->GetCellTextW(column->OriginalIndex, textLen);
}

BOOL CDatabase::IsRecordDeleted()
{
    if (Parser == NULL)
    {
        TRACE_E("Invalid call to CDatabase::IsRecordDeleted()");
        return FALSE;
    }
    return Parser->IsRecordDeleted();
}
