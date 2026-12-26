// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: Checked whole-file I/O for machine descriptions, snapshots and cache entries.

#include "checked_file.h"

#include <cstdio>
#include <cstring>
#include <limits>
#include "dsk_tools/core.h"
#include "libs/dsk_tools/src/utils.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cstdlib>
#include <unistd.h>
#endif

void remove_empty_directory(const std::string &path)
{
#ifdef _WIN32
    RemoveDirectoryW(dsk_tools::utf8_to_wide(path).c_str());
#else
    rmdir(path.c_str());
#endif
}

static bool write_and_close(std::FILE *file, const void *data, size_t size)
{
    const bool written = !size || (std::fwrite(data, 1, size, file) == size && !std::ferror(file));
    return std::fclose(file) == 0 && written;
}

// MinGW's UTF-8 stream wrapper does not report short writes or close errors.
WriteResult write_file_checked(const std::string &path, const void *data, size_t size)
{
#ifdef _WIN32
    std::FILE *file = _wfopen(dsk_tools::utf8_to_wide(path).c_str(), L"wb");
#else
    std::FILE *file = std::fopen(path.c_str(), "wb");
#endif
    if (!file) return WriteResult::OpenError;
    return write_and_close(file, data, size) ? WriteResult::Ok : WriteResult::WriteError;
}

bool read_file_exact(const std::string &path, long long size, std::string &data)
{
    data.clear();
    if (size < 0 || size > (std::numeric_limits<std::streamsize>::max)()
        || static_cast<unsigned long long>(size) > data.max_size()) return false;
    dsk_tools::UTF8_ifstream file(path, std::ios::binary);
    if (!file.good()) return false;
    data.resize(static_cast<size_t>(size));
    if (size) file.read(&data[0], static_cast<std::streamsize>(size));
    if (file.good()) return true;
    data.clear();
    return false;
}

bool file_matches(const std::string &path, const void *data, size_t size)
{
    const long long length = dsk_tools::utf8_file_size(path);
    std::string old;
    return length >= 0 && static_cast<unsigned long long>(length) == size
        && read_file_exact(path, length, old)
        && (!size || std::memcmp(old.data(), data, size) == 0);
}

StagedFile::~StagedFile()
{
    if (temp.empty()) return;
#ifdef _WIN32
    DeleteFileW(dsk_tools::utf8_to_wide(temp).c_str());
#else
    std::remove(temp.c_str());
#endif
}

bool StagedFile::stage(const std::string &target, const void *data, size_t size)
{
    path = target;
#ifdef _WIN32
    HANDLE f = INVALID_HANDLE_VALUE;
    for (unsigned i = 0; i < 100; ++i) {
        const std::string candidate = path + ".tmp-" + std::to_string(GetCurrentProcessId())
                                    + "-" + std::to_string(i);
        f = CreateFileW(dsk_tools::utf8_to_wide(candidate).c_str(), GENERIC_WRITE, 0,
                        nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (f != INVALID_HANDLE_VALUE) {
            temp = candidate;
            break;
        }
        if (GetLastError() != ERROR_FILE_EXISTS) return false;
    }
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    const bool ok = size <= MAXDWORD && (!size ||
        (WriteFile(f, data, static_cast<DWORD>(size), &written, nullptr) && written == size));
    return CloseHandle(f) && ok;
#else
    std::string candidate = path + ".tmp-XXXXXX";
    const int fd = mkstemp(&candidate[0]);
    if (fd < 0) return false;
    temp = candidate;
    std::FILE *f = fdopen(fd, "wb");
    if (!f) {
        close(fd);
        return false;
    }
    return write_and_close(f, data, size);
#endif
}

emulator::Result StagedFile::publish()
{
#ifdef _WIN32
    const bool ok = MoveFileExW(dsk_tools::utf8_to_wide(temp).c_str(),
        dsk_tools::utf8_to_wide(path).c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
#else
    const bool ok = std::rename(temp.c_str(), path.c_str()) == 0;
#endif
    if (!ok) return emulator::Result::error(emulator::ErrorCode::FileError,
        "{MachineState|Error writing file} " + path);
    temp.clear();
    return emulator::Result::ok();
}
