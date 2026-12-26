// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: The cache of unpacked archives and inline data, source

#include "cache.h"
#include "platform/checked_file.h"
#include "platform/host_dir.h"

#include <ctime>

namespace {

// Only descend into real directories. A busy file keeps its parent around
// until a later cleanup.
void remove_entry(const std::string &dir, const HostDirEntry &entry)
{
    if (entry.dir && !entry.link) {
        const std::string child = dir + entry.name + "/";
        for (const auto &item : host_dir_list(child))
            remove_entry(child, item);
    }
    host_remove_entry(dir, entry);
}

void clean(const std::string &dir, time_t older_than)
{
    for (const auto &item : host_dir_list(dir))
        if (item.modified < older_than) remove_entry(dir, item);
}

} // namespace

void cache_cleanup(const std::string &cache_path, unsigned int max_age_days)
{
    if (cache_path.empty()) return;
    const time_t older_than = time(nullptr) - static_cast<time_t>(max_age_days) * 24 * 60 * 60;
    clean(cache_path + "ext/", older_than);
    clean(cache_path + "inline/", older_than);
    clean(cache_path + "launch/", older_than);
}

bool cache_write(const std::string &path, const uint8_t * data, size_t size)
{
    if (file_matches(path, data, size)) return true;
    StagedFile output;
    if (!output.stage(path, data, size)) return false;
    // Another instance may have published and opened the same entry while
    // we were writing, preventing replacement on Windows.
    return output.publish() || file_matches(path, data, size);
}
