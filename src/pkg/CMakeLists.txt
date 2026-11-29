# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
find_package(PkgConfig REQUIRED)
pkg_check_modules(LIBGIT2 REQUIRED IMPORTED_TARGET libgit2)

add_library(agn_pkg STATIC toml.cpp version.cpp manifest.cpp cache.cpp git.cpp lock.cpp store.cpp project.cpp edit.cpp temporary.cpp)
target_include_directories(agn_pkg PUBLIC ${PROJECT_SOURCE_DIR}/include)
target_link_libraries(agn_pkg PRIVATE PkgConfig::LIBGIT2)
