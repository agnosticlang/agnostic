# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
add_library(agn_parser STATIC checker/types.cpp checker/checker.cpp checker/declarations.cpp checker/scopes.cpp checker/statements.cpp checker/match.cpp checker/generics.cpp checker/containers.cpp checker/operators.cpp checker/expressions.cpp checker/calls.cpp moves.cpp termination.cpp exclusivity.cpp comptime_eval.cpp layout.cpp)
target_include_directories(agn_parser PUBLIC ${PROJECT_SOURCE_DIR}/include)
target_link_libraries(agn_parser PUBLIC agn_ast agn_misc)

add_library(agn_syntax_bootstrap STATIC EXCLUDE_FROM_ALL ${PROJECT_SOURCE_DIR}/old/parser/parser.cpp
                                                     ${PROJECT_SOURCE_DIR}/old/parser/resolver.cpp
                                                     ${PROJECT_SOURCE_DIR}/old/parser/monomorphize.cpp)
target_include_directories(agn_syntax_bootstrap PUBLIC ${PROJECT_SOURCE_DIR}/include)
target_link_libraries(agn_syntax_bootstrap PUBLIC agn_ast agn_misc agn_parser)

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

  set(SELF_HOSTED_OBJECTS "")
  foreach(part parser resolver mono)
    set(object ${CMAKE_CURRENT_BINARY_DIR}/${part}_agn.o)
    add_custom_command(
      OUTPUT ${object}
      COMMAND ${STAGE0_COMPILER} ${CMAKE_CURRENT_SOURCE_DIR}/${part}.agn
              --backend=llvm -c --output=${CMAKE_CURRENT_BINARY_DIR}/${part}_agn
      WORKING_DIRECTORY ${PROJECT_SOURCE_DIR}
      DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/${part}.agn ${CMAKE_CURRENT_SOURCE_DIR}/tree/tree.agn
              ${CMAKE_CURRENT_SOURCE_DIR}/consteval/consteval.agn ${STAGE0_TARGET}
      COMMENT "Self-hosting: compiling ${part}.agn with the stage 0 compiler"
      VERBATIM
    )
    set_source_files_properties(${object} PROPERTIES EXTERNAL_OBJECT TRUE GENERATED TRUE)
    list(APPEND SELF_HOSTED_OBJECTS ${object})
  endforeach()
  add_custom_target(agn_parser_agn_obj DEPENDS ${SELF_HOSTED_OBJECTS})

  add_library(agn_syntax STATIC syntax.cpp tree.cpp resolver.cpp monomorphize.cpp ${SELF_HOSTED_OBJECTS})
  add_dependencies(agn_syntax agn_parser_agn_obj)
  target_include_directories(agn_syntax PUBLIC ${PROJECT_SOURCE_DIR}/include)
  target_link_libraries(agn_syntax PUBLIC agn_ast agn_misc agn_lexer)
endif()
