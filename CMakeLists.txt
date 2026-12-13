# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Joseph Quinn
#
# synthmodem2: Windows (MSVC, MinGW) and Linux.
#
#   cmake -B build && cmake --build build && ctest --test-dir build
#
# The library keeps its own makefiles in libsynthmodem/ for DOS and for its
# own tests; this file builds it as a plain static library.
cmake_minimum_required(VERSION 3.13)
project(synthmodem2 C)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release)
endif()
# -O2, as the library's own makefile builds and tests it (GCC's -O3 also
# raises false string-overflow warnings in v90map.c).
if(NOT MSVC)
  set(CMAKE_C_FLAGS_RELEASE "-O2 -DNDEBUG")
endif()

# ---- libsynthmodem: C89, as its own rules require -------------------------
file(GLOB SM_LIB_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/libsynthmodem/src/*.c)
add_library(synthmodem STATIC ${SM_LIB_SOURCES})
target_include_directories(synthmodem
  PUBLIC  ${CMAKE_CURRENT_SOURCE_DIR}/libsynthmodem/include
  PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/libsynthmodem/src)
set_target_properties(synthmodem PROPERTIES C_STANDARD 90 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
if(MSVC)
  target_compile_definitions(synthmodem PRIVATE _CRT_SECURE_NO_WARNINGS)
else()
  target_link_libraries(synthmodem PUBLIC m)
endif()

# ---- the server ------------------------------------------------------------
set(SM2_WARN)
if(MSVC)
  set(SM2_WARN /W3)
else()
  set(SM2_WARN -Wall -Wextra -Wno-unused-parameter)
endif()

add_library(sm2core STATIC
  src/bridge.c
  src/config.c
  src/conn.c
  src/dte_dev.c
  src/dte_stdio.c
  src/exchange.c
  src/far.c
  src/log.c
  src/loop.c
  src/net.c
  src/phonebook.c
  src/plat.c
  src/port.c)
target_include_directories(sm2core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(sm2core PUBLIC synthmodem)
set_target_properties(sm2core PROPERTIES C_STANDARD 99 C_STANDARD_REQUIRED ON)
target_compile_options(sm2core PRIVATE ${SM2_WARN})
if(WIN32)
  target_compile_definitions(sm2core PUBLIC _WIN32_WINNT=0x0600 WIN32_LEAN_AND_MEAN)
  target_link_libraries(sm2core PUBLIC ws2_32)
endif()
if(MSVC)
  target_compile_definitions(sm2core PUBLIC _CRT_SECURE_NO_WARNINGS)
endif()

add_executable(synthmodem2 src/main.c)
target_link_libraries(synthmodem2 PRIVATE sm2core)
set_target_properties(synthmodem2 PROPERTIES C_STANDARD 99 C_STANDARD_REQUIRED ON)
target_compile_options(synthmodem2 PRIVATE ${SM2_WARN})

# ---- tests -----------------------------------------------------------------
include(CTest)
if(BUILD_TESTING)
  foreach(t config phonebook echo net dte exchange)
    add_executable(test_${t} tests/test_${t}.c)
    target_link_libraries(test_${t} PRIVATE sm2core)
    set_target_properties(test_${t} PROPERTIES C_STANDARD 99 C_STANDARD_REQUIRED ON)
    target_compile_options(test_${t} PRIVATE ${SM2_WARN})
    add_test(NAME ${t} COMMAND test_${t})
  endforeach()

  add_test(NAME cli_version COMMAND synthmodem2 --version)
  set_tests_properties(cli_version PROPERTIES PASS_REGULAR_EXPRESSION "synthmodem2 [0-9]")
  add_test(NAME cli_check COMMAND synthmodem2 --check -c ${CMAKE_CURRENT_SOURCE_DIR}/synthmodem2.ini)
  add_test(NAME cli_check_external COMMAND synthmodem2 --check -c ${CMAKE_CURRENT_SOURCE_DIR}/contrib/external-modem.ini)
  set_tests_properties(cli_check cli_check_external PROPERTIES PASS_REGULAR_EXPRESSION "configuration OK")
endif()
