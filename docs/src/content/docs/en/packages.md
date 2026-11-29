---
title: Packages
description: Projects, dependencies, the lock file, C++ in modules, and build scripts.
---

A package is a folder with an `agnostic.toml` file. The compiler builds projects and downloads their dependencies itself; there is no separate tool.

A single file still builds with `agnostic main.agn` and needs no manifest. That mode ignores `agnostic.toml`.

## Commands

```
agnostic init [--lib] [name]       create a project in the current folder
agnostic build                     build the project
agnostic run [-- arguments]        build the project and run it
agnostic add <url>[@1.2.0]         add a dependency from a git repository
agnostic add --path <folder>       add a dependency from a local folder
agnostic remove <name>             remove a dependency
agnostic update [name]             raise dependencies to their latest compatible versions
agnostic fetch                     download dependencies and write agnostic.lock
agnostic clean                     clear the shared cache
```

All commands except `init` and `clean` look for `agnostic.toml` in the current folder and its parents.

`build` writes the program to the project folder, under the package name. If that path is a folder, pass another one with `-o`. `build` accepts `--backend=`, `--target-os=`, and `-o`. `build`, `run`, `add`, `remove`, and `fetch` accept `--offline`. `build`, `run`, and `fetch` accept `--locked`.

## Manifest

```toml
[package]
name = "app"
version = "0.1.0"
allow-build = ["json"]

[dependencies]
json = { git = "https://example.com/json.git", version = "1.2.0" }
local = { path = "../local" }
```

- `name` is required and may contain letters, digits, and `_`.
- `version` is required and has the form `1.2.3`.
- `allow-build` is optional, see [Build scripts](#build-scripts).
- A dependency has either `git` and `version`, or `path`. A relative `path` starts at the folder of the manifest. A dependency can also be written as a `[dependencies.name]` table.

Unknown keys are errors.

The compiler reads a subset of TOML: tables, arrays of tables, one-line strings, integers, booleans, arrays, inline tables, and comments. Floating-point numbers, dates, multi-line strings, and dotted keys are errors.

`add`, `remove`, and `update` change only the lines of the affected dependency.

## Layout of a package

The folder with the manifest is the root module of the package.

- In a program, the `.agn` files of the root folder declare `package main`. There can be several.
- In a library, they declare `package` with the package name. `build` checks the library, including its C++, and produces no program.

Subfolders are [modules](/en/modules/). `build.agn` in the root folder is not part of any module.

## Importing a dependency

```agn
import "json"
import "json/parse"
```

The first part of the path is the name in the `[dependencies]` of the package that contains the import. It does not have to match the name the dependency gives itself, but the files of its root module declare `package` with their own package name. Code refers to the module by the last part of the import path, or by the name given with `as`.

```agn
import "j"             // [dependencies] j = { ... }
                       // use: j.Value
```

A package sees only its own dependencies, not the dependencies of its dependencies. A dependency name must not match a standard library module or a folder of the package.

## Versions

A version of a git dependency is a tag of the form `v1.2.3`. The `version` of the package at that tag must be the same.

The `version` in a manifest is a minimum. For each repository, the compiler takes the largest minimum required anywhere in the dependency graph. It never picks a newer version on its own. Two different major versions of one repository are an error. Repositories are told apart by their address, with trailing `/` removed.

`agnostic update` raises the versions in your manifest to the latest tag with the same major version. With a name, it updates only that dependency.

## The lock file

`agnostic.lock` records the name, address, version, and commit of each git dependency, and marks the packages whose build scripts are allowed. The `[[required]]` entries are older versions whose manifests were read while selecting versions. Commit the file to your repository.

A locked commit that is in the cache is used without a network connection. When the compiler contacts a repository and a locked tag points to another commit, the build stops. `agnostic update` accepts the new commit and prints a warning.

- `--locked` fails if the lock file would change.
- `--offline` fails if something is not in the cache.

For a build without network access, run `agnostic fetch` first, then `agnostic build --locked --offline`.

## Repositories

Public repositories over `https://` are supported. `http://`, `file://`, and absolute paths also work. SSH addresses and repositories that need a password are not supported. A package downloaded from a remote repository cannot depend on a local one.

Symbolic links and submodules in a package are errors. A `path` dependency of a git package must stay inside its repository.

## Disk use

A project folder holds your sources, `agnostic.lock`, and the program you build. Intermediate files go to a temporary folder and are removed after the build.

Downloaded packages are stored in `$XDG_CACHE_HOME/agnostic`, or `~/.cache/agnostic`. Each version is stored once for all projects, without git history; over HTTP the compiler downloads only the tagged commit. Compiled C++ objects are cached there too, up to 512 MB; the least recently used ones are removed first. `agnostic clean` clears the cache.

## C++ in modules

The `.cpp` files of a module folder are part of the module. Agnostic code declares their functions with `extern`:

```agn
// hash/hash.agn
package hash

extern func hash_raw(data string) -> u64

pub func Hash(data string) -> u64 {
    unsafe {
        return hash_raw(data)
    }
}
```

```cpp
// hash/hash.cpp
#include "agnostic.h"

AGN_EXPORT uint64_t AGN_FUNC(hash_raw)(agn_string data) {
    uint64_t value = 14695981039346656037ull;
    for (size_t i = 0; i < agn_string_length(data); i++) {
        value = (value ^ static_cast<unsigned char>(data[i])) * 1099511628211ull;
    }
    return value;
}
```

`AGN_FUNC` adds a prefix made from the module name, so two modules can declare functions with the same name. `AGN_EXPORT` gives the function C linkage. The compiler does not check that the C++ signature matches the `extern` declaration. A missing function is a link error; a wrong signature is not detected.

An `extern func` is an `unsafe func`: calls need an `unsafe` block or an `unsafe func`. It can have these parameter and result types:

| Agnostic | C++ |
|---|---|
| `int`, `i64` | `int64_t` |
| `u64` | `uint64_t` |
| `i32`, `u32` | `int32_t`, `uint32_t` |
| `i8`, `u8` | `int8_t`, `uint8_t` |
| `f64` | `double` |
| `bool` | `bool` |
| `string` | `agn_string` parameter, `char*` result |
| `*T` | pointer to the matching type |

It cannot be a method, and its parameters cannot be `mut` or `own`.

A `string` parameter is borrowed: do not change, free, or keep it. A returned string must come from `agn_string_new` or `agn_string_copy`, because Agnostic frees it. `agn_alloc` and `agn_free` use the allocator of the runtime. `agnostic.h` is installed in `share/agnostic/include`.

Agnostic programs do not use the C or C++ standard libraries, so the C++ of a module cannot either. There are no `std::` types, no system headers except the ones of the compiler such as `<stdint.h>` and `<stddef.h>`, no exceptions, no RTTI, and no global constructors. Linking external libraries is not supported.

C++ files are compiled with `clang++` as C++20. `AGNOSTIC_CXX` names another clang binary. `#include "..."` can use paths relative to the package root. `-c` cannot be used with modules that contain C++.

## Build scripts

An optional `build.agn` in the package root is a program that runs on your machine before the package is compiled. It declares `package main`. It runs with the package root as the current folder, and `os.Arg(1)` is a temporary folder for the files it creates. It prints instructions to standard output, one per line:

| Line | Effect |
|---|---|
| `agn:cxx-flag=<flag>` | adds a flag to the C++ compiler for this package |
| `agn:define=NAME=VALUE` | adds `-DNAME=VALUE` for this package |
| `agn:file=<module>:<file>` | adds a `.agn` or `.cpp` file from the temporary folder to a module; `<module>` is a folder relative to the package root, or `.` |

Other lines are printed to standard error. Any other line starting with `agn:` is an error, and so is a non-zero exit code. A script cannot import the dependencies of its package.

The script of your own project always runs. Scripts of dependencies, including `path` dependencies, run only if the project allows them:

```toml
[package]
name = "app"
version = "0.1.0"
allow-build = ["json", "https://example.com/deep.git"]
```

An entry is the name of one of your direct dependencies, or the address of a git package used anywhere in the graph. Without permission, the build stops and prints the entry to add. `allow-build` in dependencies is ignored. `add`, `update`, and `fetch` never run scripts.

Permission is not a sandbox. An allowed script can do anything a program run by you can do. Read it before you allow it, and again after you update the package.
