# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
add_library(agn_parser STATIC checker/types.cpp checker/checker.cpp checker/declarations.cpp checker/scopes.cpp checker/statements.cpp checker/match.cpp checker/generics.cpp checker/containers.cpp checker/operators.cpp checker/expressions.cpp checker/calls.cpp monomorphize.cpp moves.cpp termination.cpp exclusivity.cpp comptime_eval.cpp resolver.cpp layout.cpp)
target_include_directories(agn_parser PUBLIC ${PROJECT_SOURCE_DIR}/include)
target_link_libraries(agn_parser PUBLIC agn_ast agn_misc)

add_library(agn_syntax_bootstrap STATIC EXCLUDE_FROM_ALL ${PROJECT_SOURCE_DIR}/old/parser/parser.cpp)
target_include_directories(agn_syntax_bootstrap PUBLIC ${PROJECT_SOURCE_DIR}/include)
target_link_libraries(agn_syntax_bootstrap PUBLIC agn_ast agn_misc)

if(AGNOSTIC_BOOTSTRAP)
  add_library(agn_syntax ALIAS agn_syntax_bootstrap)
else()
  if(AGNOSTIC_BOOTSTRAP_COMPILER)
    set(STAGE0_COMPILER ${AGNOSTIC_BOOTSTRAP_COMPILER})
    set(STAGE0_TARGET "")
  else()
    set(STAGE0_COMPILER $<TARGET_FILE:agnostic_stage0>)
    set(STAGE0_TARGET agnostic_stage0)
  endif()

  set(PARSER_AGN_OBJ ${CMAKE_CURRENT_BINARY_DIR}/parser_agn.o)
  add_custom_command(
    OUTPUT ${PARSER_AGN_OBJ}
    COMMAND ${STAGE0_COMPILER} ${CMAKE_CURRENT_SOURCE_DIR}/parser.agn
            --backend=llvm -c --output=${CMAKE_CURRENT_BINARY_DIR}/parser_agn
    WORKING_DIRECTORY ${PROJECT_SOURCE_DIR}
    DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/parser.agn ${CMAKE_CURRENT_SOURCE_DIR}/tree/tree.agn ${STAGE0_TARGET}
    COMMENT "Self-hosting: compiling parser.agn with the stage 0 compiler"
    VERBATIM
  )
  add_custom_target(agn_parser_agn_obj DEPENDS ${PARSER_AGN_OBJ})
  set_source_files_properties(${PARSER_AGN_OBJ} PROPERTIES EXTERNAL_OBJECT TRUE GENERATED TRUE)

  add_library(agn_syntax STATIC syntax.cpp tree.cpp ${PARSER_AGN_OBJ})
  add_dependencies(agn_syntax agn_parser_agn_obj)
  target_include_directories(agn_syntax PUBLIC ${PROJECT_SOURCE_DIR}/include)
  target_link_libraries(agn_syntax PUBLIC agn_ast agn_misc agn_lexer)
endif()
