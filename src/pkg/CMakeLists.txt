# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
add_library(agn_pkg STATIC toml.cpp version.cpp manifest.cpp project.cpp)
target_include_directories(agn_pkg PUBLIC ${PROJECT_SOURCE_DIR}/include)
