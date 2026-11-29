// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#include "pkg/git.hpp"

#include "pkg/cache.hpp"
#include "pkg/error.hpp"

#include <git2.h>

#include <algorithm>
#include <cctype>
#include <fstream>
#include <memory>

namespace fs = std::filesystem;

namespace agn::pkg {

namespace {

constexpr int kMaxTreeDepth = 64;

struct Library {
    Library() { git_libgit2_init(); }
    ~Library() { git_libgit2_shutdown(); }
};

void ensureLibrary() { static Library library; }

template <typename T, void (*Free)(T*)>
struct Handle {
    T* pointer = nullptr;
    Handle() = default;
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    ~Handle() { Free(pointer); }
};

void require(int status, const std::string& action) {
    if (status >= 0) return;
    const git_error* error = git_error_last();
    throw Error(action + ": " + (error && error->message ? error->message : "libgit2 error"));
}

std::string hex(const git_oid& id) {
    char text[GIT_OID_MAX_HEXSIZE + 1];
    git_oid_tostr(text, sizeof(text), &id);
    return text;
}

bool isSafeName(const std::string& name) {
    std::string lower = name;
    std::transform(lower.begin(), lower.end(), lower.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return !name.empty() && name != "." && name != ".." && lower != ".git" &&
           name.find_first_of("/\\") == std::string::npos;
}

void extract(git_repository* repository, const git_tree* tree, const fs::path& directory, int depth) {
    if (depth > kMaxTreeDepth) throw Error("the repository folders are nested too deeply");
    fs::create_directory(directory);
    for (size_t i = 0; i < git_tree_entrycount(tree); i++) {
        const git_tree_entry* entry = git_tree_entry_byindex(tree, i);
        std::string name = git_tree_entry_name(entry);
        if (!isSafeName(name)) throw Error("the repository has a file with the unsafe name '" + name + "'");
        git_filemode_t mode = git_tree_entry_filemode(entry);
        if (mode == GIT_FILEMODE_TREE) {
            Handle<git_tree, git_tree_free> child;
            require(git_tree_lookup(&child.pointer, repository, git_tree_entry_id(entry)), "could not read a folder");
            extract(repository, child.pointer, directory / name, depth + 1);
        } else if (mode == GIT_FILEMODE_BLOB || mode == GIT_FILEMODE_BLOB_EXECUTABLE) {
            Handle<git_blob, git_blob_free> blob;
            require(git_blob_lookup(&blob.pointer, repository, git_tree_entry_id(entry)), "could not read a file");
            std::ofstream out(directory / name, std::ios::binary);
            out.write(static_cast<const char*>(git_blob_rawcontent(blob.pointer)),
                      static_cast<std::streamsize>(git_blob_rawsize(blob.pointer)));
            out.close();
            if (!out) throw Error("could not write " + (directory / name).string());
        } else {
            throw Error("the repository contains a symbolic link or submodule ('" + name +
                        "'), which packages cannot use");
        }
    }
}

} // namespace

std::map<Version, std::string> listVersions(const std::string& url) {
    ensureLibrary();
    Handle<git_remote, git_remote_free> remote;
    require(git_remote_create_detached(&remote.pointer, url.c_str()), "invalid repository URL '" + url + "'");
    git_remote_callbacks callbacks = GIT_REMOTE_CALLBACKS_INIT;
    git_proxy_options proxy = GIT_PROXY_OPTIONS_INIT;
    proxy.type = GIT_PROXY_AUTO;
    require(git_remote_connect(remote.pointer, GIT_DIRECTION_FETCH, &callbacks, &proxy, nullptr),
            "could not connect to " + url);
    const git_remote_head** heads = nullptr;
    size_t count = 0;
    require(git_remote_ls(&heads, &count, remote.pointer), "could not list the tags of " + url);

    std::map<Version, std::string> versions;
    std::map<Version, std::string> peeled;
    const std::string prefix = "refs/tags/v";
    for (size_t i = 0; i < count; i++) {
        std::string name = heads[i]->name;
        if (name.rfind(prefix, 0) != 0) continue;
        name.erase(0, prefix.size());
        bool isPeeled = name.ends_with("^{}");
        if (isPeeled) name.resize(name.size() - 3);
        if (auto version = Version::parse(name)) (isPeeled ? peeled : versions)[*version] = hex(heads[i]->oid);
    }
    for (auto& [version, commit] : peeled) versions[version] = commit;
    return versions;
}

void checkout(const std::string& url, const Version& version, const std::string& commit, const fs::path& destination,
              const fs::path& temporary) {
    ensureLibrary();
    struct Scratch {
        fs::path path;
        ~Scratch() {
            std::error_code ec;
            fs::remove_all(path, ec);
        }
    } scratch{makeTemporaryDirectory(temporary)};

    Handle<git_repository, git_repository_free> repository;
    require(git_repository_init(&repository.pointer, (scratch.path / "git").c_str(), 1),
            "could not create a repository in the cache");
    Handle<git_remote, git_remote_free> remote;
    require(git_remote_create_anonymous(&remote.pointer, repository.pointer, url.c_str()),
            "invalid repository URL '" + url + "'");

    std::string reference = "refs/tags/" + version.tag();
    std::string spec = "+" + reference + ":" + reference;
    char* specs[] = {spec.data()};
    git_strarray refspecs = {specs, 1};
    git_fetch_options options = GIT_FETCH_OPTIONS_INIT;
    options.download_tags = GIT_REMOTE_DOWNLOAD_TAGS_NONE;
    options.proxy_opts.type = GIT_PROXY_AUTO;
    if (url.rfind("http://", 0) == 0 || url.rfind("https://", 0) == 0) options.depth = 1;
    require(git_remote_fetch(remote.pointer, &refspecs, &options, nullptr),
            "could not download " + version.tag() + " of " + url);

    Handle<git_object, git_object_free> found;
    require(git_revparse_single(&found.pointer, repository.pointer, (reference + "^{commit}").c_str()),
            "tag " + version.tag() + " of " + url + " does not point to a commit");
    if (hex(*git_object_id(found.pointer)) != commit) {
        throw Error("tag " + version.tag() + " of " + url + " changed while it was being downloaded");
    }
    Handle<git_tree, git_tree_free> tree;
    require(git_commit_tree(&tree.pointer, reinterpret_cast<git_commit*>(found.pointer)),
            "could not read " + version.tag() + " of " + url);

    extract(repository.pointer, tree.pointer, scratch.path / "files", 0);
    fs::create_directories(destination.parent_path());
    std::error_code ec;
    fs::rename(scratch.path / "files", destination, ec);
    if (ec && !fs::is_directory(destination)) {
        throw Error("could not store " + destination.string() + ": " + ec.message());
    }
}

std::string contentHash(const std::string& data) {
    ensureLibrary();
    git_oid id;
    require(git_odb_hash(&id, data.data(), data.size(), GIT_OBJECT_BLOB), "could not hash data");
    return hex(id);
}

} // namespace agn::pkg
