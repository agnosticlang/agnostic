// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#include "pkg/cache.hpp"

#include "pkg/error.hpp"

#include <algorithm>
#include <cstdlib>
#include <vector>

#include <stdlib.h>

namespace fs = std::filesystem;

namespace agn::pkg {

fs::path cacheDirectory() {
    const char* xdg = std::getenv("XDG_CACHE_HOME");
    if (xdg && fs::path(xdg).is_absolute()) return fs::path(xdg) / "agnostic";
    const char* home = std::getenv("HOME");
    if (home && fs::path(home).is_absolute()) return fs::path(home) / ".cache" / "agnostic";
    throw Error("no cache folder: set XDG_CACHE_HOME or HOME to an absolute path");
}

fs::path makeTemporaryDirectory(const fs::path& parent) {
    fs::create_directories(parent);
    std::string pattern = (parent / "agnostic-XXXXXX").string();
    if (!mkdtemp(pattern.data())) throw Error("could not create a temporary folder in " + parent.string());
    return pattern;
}

void pruneOldest(const fs::path& directory, uintmax_t limit) {
    struct File {
        fs::file_time_type used;
        uintmax_t size;
        fs::path path;
    };
    std::vector<File> files;
    uintmax_t total = 0;
    std::error_code ec;
    for (auto& entry : fs::directory_iterator(directory, ec)) {
        std::error_code failed;
        auto size = entry.file_size(failed);
        auto used = entry.last_write_time(failed);
        if (failed) continue;
        files.push_back({used, size, entry.path()});
        total += size;
    }
    std::sort(files.begin(), files.end(), [](const File& a, const File& b) { return a.used < b.used; });
    for (auto& file : files) {
        if (total <= limit) break;
        fs::remove(file.path, ec);
        total -= file.size;
    }
}

bool cleanCache(const fs::path& cache) {
    bool removed = false;
    for (const char* name : {"src", "obj", "tmp"}) {
        if (fs::remove_all(cache / name) > 0) removed = true;
    }
    std::error_code ec;
    if (fs::is_empty(cache, ec)) fs::remove(cache, ec);
    return removed;
}

} // namespace agn::pkg
