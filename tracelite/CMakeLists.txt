cmake_minimum_required(VERSION 3.24)
project(tracelite VERSION 0.1.0 DESCRIPTION "Typed CAN and I2C trace checking" LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(TRACELITE_WERROR "Treat warnings as errors" ON)
option(TRACELITE_SANITIZE "Build with AddressSanitizer and UBSan" OFF)
option(TRACELITE_BUILD_TESTS "Build the unit tests (fetches doctest)" ON)
option(TRACELITE_BUILD_BENCH "Build the benchmark" ON)
option(TRACELITE_BUILD_FUZZ "Build the libFuzzer target (needs clang)" OFF)
set(TRACELITE_DOCTEST_HEADER "" CACHE FILEPATH
    "Path to doctest.h. Leave empty to download the pinned version.")

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

# ---- warnings and sanitizers, applied to our own targets only -----------------
add_library(tracelite_options INTERFACE)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(tracelite_options INTERFACE
    -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion -Wold-style-cast
    -Wnon-virtual-dtor -Woverloaded-virtual -Wnull-dereference -Wdouble-promotion
    -Wformat=2 -Wcast-align -Wunused -Wimplicit-fallthrough)
  if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    target_compile_options(tracelite_options INTERFACE -Wuseless-cast)
  endif()
  if(TRACELITE_WERROR)
    target_compile_options(tracelite_options INTERFACE -Werror)
  endif()
endif()
if(TRACELITE_SANITIZE)
  target_compile_options(tracelite_options INTERFACE
    -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer)
  target_link_options(tracelite_options INTERFACE -fsanitize=address,undefined)
endif()

if(TRACELITE_BUILD_FUZZ)
  # the library needs coverage instrumentation too, or the fuzzer cannot see inside it
  target_compile_options(tracelite_options INTERFACE -fsanitize=fuzzer-no-link,address,undefined)
  target_link_options(tracelite_options INTERFACE -fsanitize=address,undefined)
endif()

# ---- the library -----------------------------------------------------------------
add_library(tracelite STATIC
  src/events.cpp
  src/parse.cpp
  src/rules.cpp
  src/stats.cpp
  src/report.cpp
  src/dbc.cpp
  src/decode.cpp
  src/cli.cpp)
target_include_directories(tracelite PUBLIC include)
target_compile_features(tracelite PUBLIC cxx_std_20)
target_link_libraries(tracelite PRIVATE tracelite_options)

add_executable(tracelite_cli src/main.cpp)
set_target_properties(tracelite_cli PROPERTIES OUTPUT_NAME tracelite)
target_link_libraries(tracelite_cli PRIVATE tracelite tracelite_options)

# ---- tests -----------------------------------------------------------------------
if(TRACELITE_BUILD_TESTS)
  enable_testing()
  if(TRACELITE_DOCTEST_HEADER STREQUAL "")
    set(DOCTEST_DIR "${CMAKE_BINARY_DIR}/_deps/doctest")
    set(TRACELITE_DOCTEST_HEADER "${DOCTEST_DIR}/doctest.h")
    if(NOT EXISTS "${TRACELITE_DOCTEST_HEADER}")
      message(STATUS "Downloading doctest 2.4.11 (pinned by SHA-256)")
      file(DOWNLOAD
        "https://raw.githubusercontent.com/doctest/doctest/v2.4.11/doctest/doctest.h"
        "${TRACELITE_DOCTEST_HEADER}"
        EXPECTED_HASH SHA256=44faa038e9c3f9728efbda143748d01124ea0a27f4bf78f35a15d8fab2e039fb
        STATUS DOCTEST_STATUS)
      list(GET DOCTEST_STATUS 0 DOCTEST_CODE)
      if(NOT DOCTEST_CODE EQUAL 0)
        file(REMOVE "${TRACELITE_DOCTEST_HEADER}")
        message(FATAL_ERROR "Could not download doctest (${DOCTEST_STATUS}). "
                "Pass -DTRACELITE_DOCTEST_HEADER=/path/to/doctest.h or -DTRACELITE_BUILD_TESTS=OFF.")
      endif()
    endif()
  endif()
  get_filename_component(DOCTEST_INCLUDE_DIR "${TRACELITE_DOCTEST_HEADER}" DIRECTORY)

  file(GLOB TEST_SOURCES CONFIGURE_DEPENDS tests/*.cpp)
  add_executable(tracelite_tests ${TEST_SOURCES})
  target_include_directories(tracelite_tests SYSTEM PRIVATE "${DOCTEST_INCLUDE_DIR}")
  target_compile_definitions(tracelite_tests PRIVATE
    TRACELITE_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/data"
    TRACELITE_EXAMPLES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/examples")
  target_link_libraries(tracelite_tests PRIVATE tracelite tracelite_options)
  add_test(NAME tracelite_tests COMMAND tracelite_tests)
endif()

# ---- benchmark ---------------------------------------------------------------------
if(TRACELITE_BUILD_BENCH)
  add_executable(tracelite_bench bench/bench.cpp)
  target_link_libraries(tracelite_bench PRIVATE tracelite tracelite_options)
endif()

# ---- fuzz target -------------------------------------------------------------------
if(TRACELITE_BUILD_FUZZ)
  add_executable(tracelite_fuzz fuzz/fuzz_parse.cpp)
  target_compile_options(tracelite_fuzz PRIVATE -fsanitize=fuzzer,address,undefined)
  target_link_options(tracelite_fuzz PRIVATE -fsanitize=fuzzer,address,undefined)
  target_link_libraries(tracelite_fuzz PRIVATE tracelite)

  add_executable(tracelite_fuzz_dbc fuzz/fuzz_dbc.cpp)
  target_compile_options(tracelite_fuzz_dbc PRIVATE -fsanitize=fuzzer,address,undefined)
  target_link_options(tracelite_fuzz_dbc PRIVATE -fsanitize=fuzzer,address,undefined)
  target_link_libraries(tracelite_fuzz_dbc PRIVATE tracelite)
endif()
