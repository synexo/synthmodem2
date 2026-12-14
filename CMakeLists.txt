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
  src/audio.c
  src/bench.c
  src/bridge.c
  src/callerid.c
  src/config.c
  src/cli.c
  src/conn.c
  src/dash.c
  src/dtmf.c
  src/dte_dev.c
  src/dte_stdio.c
  src/exchange.c
  src/far.c
  src/g711.c
  src/impair.c
  src/jbuf.c
  src/log.c
  src/menu.c
  src/lookup.c
  src/loop.c
  src/md5.c
  src/nat.c
  src/net.c
  src/peer.c
  src/phonebook.c
  src/plat.c
  src/port.c
  src/ppp.c
  src/record.c
  src/resamp.c
  src/sip.c
  src/sipmsg.c
  src/sound.c
  src/speaker.c
  src/ssh.c
  src/tls.c
  src/tones.c)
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

# ---- sound output: miniaudio (third_party/miniaudio), or none -------------
# miniaudio finds the system's sound API when it runs (WASAPI, ALSA,
# PulseAudio, Core Audio), so nothing extra is needed to build.
option(SM2_AUDIO "Play calls on a sound device" ON)
find_package(Threads REQUIRED)
target_link_libraries(sm2core PUBLIC Threads::Threads)     # name lookups (lookup.c)
if(SM2_AUDIO)
  add_library(sm2audio STATIC src/audio_ma.c)
  target_include_directories(sm2audio PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src
                                              ${CMAKE_CURRENT_SOURCE_DIR}/third_party/miniaudio)
  # third-party code, unmodified: its warnings are not ours to fix
  if(MSVC)
    target_compile_options(sm2audio PRIVATE /w)
    target_compile_definitions(sm2audio PRIVATE _CRT_SECURE_NO_WARNINGS)
  else()
    target_compile_options(sm2audio PRIVATE -w)
  endif()
  target_link_libraries(sm2audio PUBLIC Threads::Threads ${CMAKE_DL_LIBS})
  if(NOT WIN32 AND NOT APPLE)
    target_link_libraries(sm2audio PUBLIC m)
    include(CheckCSourceCompiles)
    # 32-bit ARM needs libatomic for miniaudio's 64-bit atomics
    set(CMAKE_REQUIRED_LIBRARIES atomic)
    check_c_source_compiles("int main(void){return 0;}" SM2_HAVE_LIBATOMIC)
    unset(CMAKE_REQUIRED_LIBRARIES)
    if(SM2_HAVE_LIBATOMIC)
      target_link_libraries(sm2audio PUBLIC atomic)
    endif()
  endif()
else()
  add_library(sm2audio STATIC src/audio_none.c)
  target_include_directories(sm2audio PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
  target_compile_options(sm2audio PRIVATE ${SM2_WARN})
endif()
target_link_libraries(sm2core PUBLIC sm2audio)

# ---- dialling out over TLS (OpenSSL) and SSH (libssh): each optional ------
# Without them the server still builds, and refuses telnets:, tls: and ssh:
# targets with a line that says why.
option(SM2_TLS "Dial out over TLS, with OpenSSL if it is found" ON)
option(SM2_SSH "Dial out over SSH, with libssh if it is found" ON)
if(SM2_TLS)
  find_package(OpenSSL 1.1.1 QUIET)
  if(OPENSSL_FOUND)
    target_link_libraries(sm2core PUBLIC OpenSSL::SSL OpenSSL::Crypto)
    target_compile_definitions(sm2core PUBLIC SM2_HAVE_OPENSSL)
    if(WIN32)
      target_link_libraries(sm2core PUBLIC crypt32)
    endif()
    message(STATUS "TLS: OpenSSL ${OPENSSL_VERSION}")
  else()
    message(STATUS "TLS: OpenSSL not found; telnets: and tls: targets will be refused")
  endif()
endif()
if(SM2_SSH)
  find_package(libssh CONFIG QUIET)
  if(libssh_FOUND AND TARGET ssh)
    target_link_libraries(sm2core PUBLIC ssh)
    target_compile_definitions(sm2core PUBLIC SM2_HAVE_LIBSSH)
    message(STATUS "SSH: libssh ${libssh_VERSION}")
  else()
    find_package(PkgConfig QUIET)
    if(PKG_CONFIG_FOUND)
      pkg_check_modules(LIBSSH QUIET IMPORTED_TARGET libssh>=0.9)
    endif()
    if(LIBSSH_FOUND)
      target_link_libraries(sm2core PUBLIC PkgConfig::LIBSSH)
      target_compile_definitions(sm2core PUBLIC SM2_HAVE_LIBSSH)
      message(STATUS "SSH: libssh ${LIBSSH_VERSION}")
    else()
      message(STATUS "SSH: libssh not found; ssh: targets will be refused")
    endif()
  endif()
endif()

add_executable(synthmodem2 src/main.c)
target_link_libraries(synthmodem2 PRIVATE sm2core)
set_target_properties(synthmodem2 PROPERTIES C_STANDARD 99 C_STANDARD_REQUIRED ON)
target_compile_options(synthmodem2 PRIVATE ${SM2_WARN})

# ---- tests -----------------------------------------------------------------
include(CTest)
if(BUILD_TESTING)
  foreach(t config phonebook echo net dte exchange listen peer jbuf sip sound ppp impair secure dash cli menu)
    add_executable(test_${t} tests/test_${t}.c)
    target_link_libraries(test_${t} PRIVATE sm2core)
    set_target_properties(test_${t} PROPERTIES C_STANDARD 99 C_STANDARD_REQUIRED ON)
    target_compile_options(test_${t} PRIVATE ${SM2_WARN})
    add_test(NAME ${t} COMMAND test_${t})
    set_tests_properties(${t} PROPERTIES TIMEOUT 300)
  endforeach()

  add_test(NAME cli_version COMMAND synthmodem2 --version)
  set_tests_properties(cli_version PROPERTIES PASS_REGULAR_EXPRESSION "synthmodem2 [0-9]")
  add_test(NAME cli_bench COMMAND synthmodem2 --bench 2,V22B,2)
  set_tests_properties(cli_bench PROPERTIES PASS_REGULAR_EXPRESSION "one core keeps up with about [0-9]+ such calls")
  add_test(NAME cli_check COMMAND synthmodem2 --check -c ${CMAKE_CURRENT_SOURCE_DIR}/synthmodem2.ini)
  add_test(NAME cli_check_dashboard COMMAND synthmodem2 --check --dashboard 9090 -c ${CMAKE_CURRENT_SOURCE_DIR}/synthmodem2.ini)
  set_tests_properties(cli_check_dashboard PROPERTIES PASS_REGULAR_EXPRESSION "dashboard: http://127.0.0.1:9090/")
  add_test(NAME cli_check_dashboard_open COMMAND synthmodem2 --check --dashboard 0.0.0.0:9090 -c ${CMAKE_CURRENT_SOURCE_DIR}/synthmodem2.ini)
  set_tests_properties(cli_check_dashboard_open PROPERTIES WILL_FAIL TRUE)
  add_test(NAME cli_check_args COMMAND synthmodem2 --check --port vcom=tcp:127.0.0.1:0 -n 1=echo --listen 2001=port:vcom,raw)
  set_tests_properties(cli_check_args PROPERTIES PASS_REGULAR_EXPRESSION "listener 2001: 2001 calls port:vcom")
  add_test(NAME cli_check_clash COMMAND synthmodem2 --check -c ${CMAKE_CURRENT_SOURCE_DIR}/synthmodem2.ini --log debug)
  set_tests_properties(cli_check_clash PROPERTIES WILL_FAIL TRUE)
  add_test(NAME cli_check_external COMMAND synthmodem2 --check -c ${CMAKE_CURRENT_SOURCE_DIR}/contrib/external-modem.ini)
  set_tests_properties(cli_check cli_check_external PROPERTIES PASS_REGULAR_EXPRESSION "configuration OK")

  # End-to-end: the real program in real time, with the programs around it
  # (terminals, BBSes, a SIP provider, a PPP client) played by tests/e2e/e2e.py.
  option(SM2_E2E "run the end-to-end tests (needs Python 3)" ON)
  find_package(Python3 COMPONENTS Interpreter QUIET)
  if(SM2_E2E AND Python3_Interpreter_FOUND AND NOT CMAKE_CROSSCOMPILING)
    foreach(s pipe terminal sip_direct sip_provider bbs_network ppp ppp_sip dosbox config_clash menu)
      add_test(NAME e2e_${s} COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/e2e/e2e.py
               $<TARGET_FILE:synthmodem2> ${s})
      # one at a time: their modems run in real time and need the CPU
      set_tests_properties(e2e_${s} PROPERTIES TIMEOUT 200 RESOURCE_LOCK e2e LABELS e2e SKIP_RETURN_CODE 77)
    endforeach()
  endif()
endif()
