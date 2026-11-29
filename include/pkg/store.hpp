// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#pragma once

#include "pkg/lock.hpp"

#include <filesystem>
#include <map>
#include <set>
#include <string>

namespace agn::pkg {

struct FetchOptions {
    bool offline = false;
    bool refreshAll = false;
    std::set<std::string> refresh;
};

struct Checkout {
    std::filesystem::path directory;
    std::string commit;
};

class Store {
public:
    Store(Lock lock, FetchOptions options);

    Checkout get(const std::string& url, const Version& version);
    const std::map<Version, std::string>& versions(const std::string& url);

private:
    Lock lock_;
    FetchOptions options_;
    std::map<std::string, std::map<Version, std::string>> versions_;
    std::map<std::pair<std::string, Version>, Checkout> done_;

    Checkout obtain(const std::string& url, const Version& version);
};

} // namespace agn::pkg
