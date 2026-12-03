// SPDX-FileCopyrightText: 2026 Open Salamander Authors
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

class CSalamanderZLIBAbstract;
struct ISequentialStream;

//****************************************************************************
//
// CZipReader
//
// Minimal read-only ZIP reader for container formats (xlsx). Supports stored and deflated entries
// and ZIP64. The input is untrusted: all offsets and sizes are checked against the file, and a
// stream fails after ZIP_MAX_ENTRY_OUTPUT bytes, so a "zip bomb" cannot make the caller read
// unbounded data.
//

#define ZIP_MAX_ENTRY_OUTPUT ((unsigned __int64)4 * 1024 * 1024 * 1024) // uncompressed bytes per entry

class CZipReader
{
public:
    struct CEntry
    {
        std::string Name; // as stored ('/' separators)
        unsigned __int64 CompressedSize;
        unsigned __int64 UncompressedSize;
        unsigned __int64 LocalHeaderOffset;
        WORD Method;
        WORD Flags;
    };

private:
    HANDLE File;
    unsigned __int64 FileSize;
    CSalamanderZLIBAbstract* ZLib;
    std::vector<CEntry> Entries;

public:
    CZipReader(CSalamanderZLIBAbstract* zlib);

    // reads the central directory of an open file (the handle stays owned by the caller)
    BOOL Open(HANDLE file, unsigned __int64 fileSize, std::string& error);

    int GetEntryCount() { return (int)Entries.size(); }
    const CEntry& GetEntry(int index) { return Entries[index]; }
    // index of the entry with the name (compared case-insensitively, '\' and '/' equal), or -1
    int Find(const char* name);

    // Creates a stream returning the uncompressed data of the entry (the caller releases it).
    // Returns FALSE and sets 'error' if the entry cannot be read.
    BOOL OpenEntry(int index, ISequentialStream** stream, std::string& error);

private:
    BOOL ReadAt(unsigned __int64 offset, void* buffer, DWORD size);
};
