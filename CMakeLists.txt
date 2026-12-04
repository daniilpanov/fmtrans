cmake_minimum_required(VERSION 3.16)
project(fmtrans LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Debug)
endif()

if(MSVC)
  add_compile_options(/W4 /utf-8)
  # getenv() and friends trigger C4996 "unsafe" warnings in every TU that
  # reads the environment (core.cpp, main_cli.cpp); silence them globally.
  add_compile_definitions(_CRT_SECURE_NO_WARNINGS)
else()
  add_compile_options(-Wall -Wextra -Wno-unused-parameter)
endif()

find_package(Threads REQUIRED)

# Platform layer: exactly one implementation is compiled per OS. The
# FMTRANS_PLATFORM_WIN constant (PUBLIC) drives compile-time selection in
# include/fmtrans/platform.hpp; the header falls back to _WIN32 when the
# constant is absent (IDE builds without CMake).
if(WIN32)
  add_library(fmtrans_platform-win OBJECT src/platform_win.cpp)
  target_compile_definitions(fmtrans_platform-win
    PUBLIC FMTRANS_PLATFORM_WIN=1
    PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
  # winsock: PUBLIC so fmtrans_core and every executable/test link it too.
  target_link_libraries(fmtrans_platform-win PUBLIC ws2_32)
  set(FMTRANS_PLATFORM_TARGET fmtrans_platform-win)
else()
  add_library(fmtrans_platform-unix OBJECT src/platform_unix.cpp)
  target_compile_definitions(fmtrans_platform-unix PUBLIC FMTRANS_PLATFORM_WIN=0)
  set(FMTRANS_PLATFORM_TARGET fmtrans_platform-unix)
endif()
target_include_directories(${FMTRANS_PLATFORM_TARGET} PUBLIC include)

add_library(fmtrans_core STATIC
  src/sha1.cpp
  src/net.cpp
  src/core.cpp
  src/state.cpp
  src/daemon.cpp
)
target_include_directories(fmtrans_core PUBLIC include third_party)
target_link_libraries(fmtrans_core PUBLIC Threads::Threads
                                          ${FMTRANS_PLATFORM_TARGET})

add_executable(fmtransd src/main_daemon.cpp)
target_link_libraries(fmtransd PRIVATE fmtrans_core)

add_executable(fmtrans src/main_cli.cpp)
target_link_libraries(fmtrans PRIVATE fmtrans_core)

enable_testing()

add_executable(unit_tests tests/unit.cpp)
target_link_libraries(unit_tests PRIVATE fmtrans_core)
add_test(NAME unit COMMAND unit_tests)

add_executable(integration_tests tests/integration.cpp)
target_link_libraries(integration_tests PRIVATE fmtrans_core)
target_compile_definitions(integration_tests PRIVATE FMTRANSD_PATH="$<TARGET_FILE:fmtransd>")
add_test(NAME integration COMMAND integration_tests)
if(WIN32)
  add_test(NAME cli COMMAND powershell -NoProfile -ExecutionPolicy Bypass
           -File ${CMAKE_CURRENT_SOURCE_DIR}/tests/cli_test.ps1
           $<TARGET_FILE:fmtrans>)
else()
  add_test(NAME cli COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/tests/cli_test.sh
           $<TARGET_FILE:fmtrans>)
endif()
set_tests_properties(cli PROPERTIES TIMEOUT 180)
