cmake_minimum_required(VERSION 3.20)
project(ReplayDelta VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(REPLAYDELTA_DEPS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/deps" CACHE PATH "Path to verified dependencies")

set(_replaydelta_required_deps
  "${REPLAYDELTA_DEPS_DIR}/s0/cpp/mcap/include/mcap/mcap.hpp"
  "${REPLAYDELTA_DEPS_DIR}/s6/src/simple/simple_order_book.h"
  "${REPLAYDELTA_DEPS_DIR}/s6/src/simple/simple_order.cpp"
  "${REPLAYDELTA_DEPS_DIR}/nlohmann_json/include/nlohmann/json.hpp"
  "${REPLAYDELTA_DEPS_DIR}/catch2/catch_amalgamated.hpp"
  "${REPLAYDELTA_DEPS_DIR}/catch2/catch_amalgamated.cpp"
)
foreach(_dep_path IN LISTS _replaydelta_required_deps)
  if(NOT EXISTS "${_dep_path}")
    message(FATAL_ERROR "Missing dependency: ${_dep_path}. Run scripts/prepare_deps.py first.")
  endif()
endforeach()

find_package(Git QUIET)
set(REPLAYDELTA_GIT_COMMIT "unknown")
if(GIT_FOUND)
  execute_process(
    COMMAND "${GIT_EXECUTABLE}" rev-parse HEAD
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
    OUTPUT_VARIABLE _rd_git_commit
    OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_QUIET
    RESULT_VARIABLE _rd_git_res
  )
  if(_rd_git_res EQUAL 0 AND NOT "${_rd_git_commit}" STREQUAL "")
    set(REPLAYDELTA_GIT_COMMIT "${_rd_git_commit}")
  endif()
endif()

# Third-party isolated targets (SYSTEM includes + suppressed warnings)
add_library(replaydelta_nlohmann_json INTERFACE)
target_include_directories(replaydelta_nlohmann_json SYSTEM INTERFACE
  "${REPLAYDELTA_DEPS_DIR}/nlohmann_json/include"
)

add_library(replaydelta_mcap_headers INTERFACE)
target_include_directories(replaydelta_mcap_headers SYSTEM INTERFACE
  "${REPLAYDELTA_DEPS_DIR}/s0/cpp/mcap/include"
)

add_library(liquibook_simple STATIC
  "${REPLAYDELTA_DEPS_DIR}/s6/src/simple/simple_order.cpp"
)
target_include_directories(liquibook_simple SYSTEM PUBLIC
  "${REPLAYDELTA_DEPS_DIR}/s6/src"
)
target_compile_features(liquibook_simple PUBLIC cxx_std_20)
if(MSVC)
  target_compile_options(liquibook_simple PRIVATE /w /utf-8 /Zc:__cplusplus /EHsc)
else()
  target_compile_options(liquibook_simple PRIVATE -w)
endif()

add_library(Catch2WithMain STATIC
  "${REPLAYDELTA_DEPS_DIR}/catch2/catch_amalgamated.cpp"
)
target_include_directories(Catch2WithMain SYSTEM PUBLIC
  "${REPLAYDELTA_DEPS_DIR}/catch2"
)
target_compile_features(Catch2WithMain PUBLIC cxx_std_20)
if(MSVC)
  target_compile_options(Catch2WithMain PRIVATE /w /utf-8 /Zc:__cplusplus /EHsc)
else()
  target_compile_options(Catch2WithMain PRIVATE -w)
endif()

function(replaydelta_apply_strict_flags target)
  target_compile_features(${target} PRIVATE cxx_std_20)
  if(MSVC)
    target_compile_options(${target} PRIVATE
      /W4
      /WX
      /utf-8
      /Zc:__cplusplus
      /EHsc
      /external:anglebrackets
      /external:W0
    )
  else()
    target_compile_options(${target} PRIVATE -Wall -Wextra -Werror)
  endif()
  target_compile_definitions(${target} PRIVATE
    "REPLAYDELTA_GIT_COMMIT=\"${REPLAYDELTA_GIT_COMMIT}\""
    "REPLAYDELTA_BUILD_CONFIG=\"$<CONFIG>\""
  )
endfunction()

# Self-written targets (strictly layered DAG)
add_library(replaydelta_core STATIC
  src/core/src/model/types.cpp
  src/core/src/model/json_codecs.cpp
  src/core/src/util/sha256.cpp
  src/core/src/pipeline/execution_stream.cpp
  src/core/src/pipeline/runner_orchestrator.cpp
  src/core/src/pipeline/trace_aligner.cpp
  src/core/src/pipeline/verdict_engine.cpp
  src/core/src/report/report_json_serializer.cpp
  src/core/src/report/report_markdown_renderer.cpp
)
target_include_directories(replaydelta_core PUBLIC
  "${CMAKE_CURRENT_SOURCE_DIR}/src/core/include"
)
target_link_libraries(replaydelta_core PUBLIC
  replaydelta_nlohmann_json
)
replaydelta_apply_strict_flags(replaydelta_core)

add_library(replaydelta_mcap_io STATIC
  src/io/mcap/src/mcap_archive_reader.cpp
  src/io/mcap/src/mcap_fixture_writer.cpp
)
target_include_directories(replaydelta_mcap_io PUBLIC
  "${CMAKE_CURRENT_SOURCE_DIR}/src/io/mcap/include"
)
target_link_libraries(replaydelta_mcap_io
  PUBLIC
    replaydelta_core
  PRIVATE
    replaydelta_mcap_headers
    replaydelta_nlohmann_json
)
target_compile_definitions(replaydelta_mcap_io PRIVATE
  MCAP_COMPRESSION_NO_ZSTD
  MCAP_COMPRESSION_NO_LZ4
)
set_source_files_properties(src/io/mcap/src/mcap_archive_reader.cpp PROPERTIES
  COMPILE_DEFINITIONS "MCAP_IMPLEMENTATION"
)
replaydelta_apply_strict_flags(replaydelta_mcap_io)

add_library(replaydelta_orderbook STATIC
  src/adapters/orderbook/src/orderbook_invariants.cpp
  src/adapters/orderbook/src/liquibook_adapter.cpp
  src/adapters/orderbook/src/reference_adapter.cpp
)
target_include_directories(replaydelta_orderbook PUBLIC
  "${CMAKE_CURRENT_SOURCE_DIR}/src/adapters/orderbook/include"
)
target_link_libraries(replaydelta_orderbook
  PUBLIC
    replaydelta_core
  PRIVATE
    liquibook_simple
)
if(MSVC)
  set_source_files_properties(src/adapters/orderbook/src/liquibook_adapter.cpp PROPERTIES
    COMPILE_OPTIONS "/wd4834"
  )
endif()
replaydelta_apply_strict_flags(replaydelta_orderbook)

add_executable(replaydelta_cli
  src/cli/process_runner.cpp
  src/cli/main.cpp
)
set_target_properties(replaydelta_cli PROPERTIES OUTPUT_NAME "replaydelta")
target_link_libraries(replaydelta_cli PRIVATE
  replaydelta_core
  replaydelta_mcap_io
  replaydelta_orderbook
)
replaydelta_apply_strict_flags(replaydelta_cli)

add_executable(replaydelta_tests
  tests/test_sha256_and_manifest.cpp
  tests/test_alignment_endmarker.cpp
  tests/test_invariants_accounting.cpp
  tests/test_three_baseline_cases.cpp
  tests/test_counterexamples_regression.cpp
)
target_include_directories(replaydelta_tests PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/tests"
)
target_link_libraries(replaydelta_tests PRIVATE
  replaydelta_core
  replaydelta_mcap_io
  replaydelta_orderbook
  Catch2WithMain
)
target_compile_definitions(replaydelta_tests PRIVATE
  "REPLAYDELTA_SOURCE_DIR=\"${CMAKE_CURRENT_SOURCE_DIR}\""
  "REPLAYDELTA_CLI_PATH=\"$<TARGET_FILE:replaydelta_cli>\""
)
add_dependencies(replaydelta_tests replaydelta_cli)
replaydelta_apply_strict_flags(replaydelta_tests)

enable_testing()
add_test(NAME replaydelta.sha256 COMMAND replaydelta_tests "[sha256]")
add_test(NAME replaydelta.alignment COMMAND replaydelta_tests "[alignment]")
add_test(NAME replaydelta.invariants COMMAND replaydelta_tests "[invariants]")
add_test(NAME replaydelta.baseline COMMAND replaydelta_tests "[baseline]")
add_test(NAME replaydelta.counterexamples COMMAND replaydelta_tests "[counterexamples]")
add_test(NAME replaydelta.all COMMAND replaydelta_tests)
