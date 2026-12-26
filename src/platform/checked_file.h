// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: Checked whole-file I/O for machine descriptions, snapshots and cache entries.

#pragma once

#include <cstddef>
#include <string>
#include "emulator/result.h"

void remove_empty_directory(const std::string &path);
enum class WriteResult { Ok, OpenError, WriteError };
WriteResult write_file_checked(const std::string &path, const void *data, size_t size);

// The Windows stream can return a short count even on a successful ReadFile.
// A pre-sized string on its own is no evidence that all bytes arrived.
bool read_file_exact(const std::string &path, long long size, std::string &data);

bool file_matches(const std::string &path, const void *data, size_t size);

// Stage beside the destination so replacement needs only one rename.
// Never truncate a previous snapshot, even on a short write or close error.
class StagedFile
{
    std::string path, temp;
public:
    StagedFile() = default;
    StagedFile(const StagedFile &) = delete;
    StagedFile &operator=(const StagedFile &) = delete;

    ~StagedFile();
    bool stage(const std::string &target, const void *data, size_t size);
    emulator::Result publish();
};
