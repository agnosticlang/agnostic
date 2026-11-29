# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
add_library(agn_parser STATIC parser.cpp typechecker.cpp monomorphize.cpp moves.cpp termination.cpp exclusivity.cpp comptime_eval.cpp resolver.cpp)
target_include_directories(agn_parser PUBLIC ${PROJECT_SOURCE_DIR}/include)
target_link_libraries(agn_parser PUBLIC agn_ast agn_misc)
