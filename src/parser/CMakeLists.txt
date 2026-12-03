# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
add_library(agn_parser STATIC parser.cpp checker/types.cpp checker/checker.cpp checker/declarations.cpp checker/scopes.cpp checker/statements.cpp checker/match.cpp checker/generics.cpp checker/containers.cpp checker/operators.cpp checker/expressions.cpp checker/calls.cpp monomorphize.cpp moves.cpp termination.cpp exclusivity.cpp comptime_eval.cpp resolver.cpp layout.cpp)
target_include_directories(agn_parser PUBLIC ${PROJECT_SOURCE_DIR}/include)
target_link_libraries(agn_parser PUBLIC agn_ast agn_misc)
