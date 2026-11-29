// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#include "pkg/store.hpp"

#include "pkg/cache.hpp"
#include "pkg/error.hpp"
#include "pkg/git.hpp"
#include "pkg/manifest.hpp"

#include <iostream>

namespace fs = std::filesystem;

namespace agn::pkg {

Store::Store(Lock lock, FetchOptions options) : lock_(std::move(lock)), options_(std::move(options)) {}

const std::map<Version, std::string>& Store::versions(const std::string& url) {
    auto found = versions_.find(url);
    if (found != versions_.end()) return found->second;
    if (options_.offline) throw Error("cannot list the versions of " + url + " with --offline");
    return versions_.emplace(url, listVersions(url)).first->second;
}

Checkout Store::get(const std::string& url, const Version& version) {
    auto found = done_.find({url, version});
    if (found != done_.end()) return found->second;
    return done_.emplace(std::make_pair(url, version), obtain(url, version)).first->second;
}

Checkout Store::obtain(const std::string& url, const Version& version) {
    auto entry = lock_.find({url, version});
    bool refresh = options_.refreshAll || options_.refresh.count(url);
    std::string locked = entry == lock_.end() ? "" : entry->second.commit;
    fs::path sources = cacheDirectory() / "src" / contentHash(url);
    if (!locked.empty() && !refresh && fs::is_directory(sources / locked)) return {sources / locked, locked};
    if (options_.offline) {
        throw Error(version.tag() + " of " + url +
                    (locked.empty() ? " is not in agnostic.lock" : " is not in the cache") +
                    ", run 'agnostic fetch' without --offline");
    }

    auto& available = versions(url);
    auto tag = available.find(version);
    if (tag == available.end()) {
        std::string list;
        for (auto& [known, commit] : available) list += (list.empty() ? "" : ", ") + known.tag();
        throw Error(url + " has no tag " + version.tag() +
                    (list.empty() ? " (it has no version tags)" : " (it has " + list + ")"));
    }
    const std::string& commit = tag->second;
    if (!locked.empty() && locked != commit) {
        std::string moved = "tag " + version.tag() + " of " + url + " now points to commit " + commit + ", " +
                            kLockName + " has " + locked;
        if (!refresh) throw Error(moved + ". If the change is expected, run 'agnostic update'");
        std::cerr << "warning: " << moved << "\n";
    }
    if (!fs::is_directory(sources / commit)) {
        std::cerr << "Downloading " << url << " " << version.tag() << "\n";
        checkout(url, version, commit, sources / commit, cacheDirectory() / "tmp");
    }
    if (!fs::exists(sources / commit / kManifestName)) {
        throw Error(version.tag() + " of " + url + " has no " + kManifestName + ", it is not an Agnostic package");
    }
    return {sources / commit, commit};
}

} // namespace agn::pkg
