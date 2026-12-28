cmake_minimum_required(VERSION 3.20)
project(ReplayDelta VERSION 0.10.0 LANGUAGES C CXX)

include(CTest)
include(GNUInstallDirs)

find_package(Threads REQUIRED)

option(REPLAYDELTA_ENABLE_SANITIZERS "Enable AddressSanitizer and UndefinedBehaviorSanitizer on GCC/Clang" OFF)
option(REPLAYDELTA_ENABLE_ORDERBOOK "Build OrderBook and MCAP adapter" ON)
option(REPLAYDELTA_ENABLE_RECOVERY "Build SQLite WAL recovery suite (requires ORDERBOOK)" ON)

if(REPLAYDELTA_ENABLE_RECOVERY AND NOT REPLAYDELTA_ENABLE_ORDERBOOK)
  message(FATAL_ERROR "REPLAYDELTA_ENABLE_RECOVERY requires REPLAYDELTA_ENABLE_ORDERBOOK=ON")
endif()

set(_rd_has_orderbook 0)
if(REPLAYDELTA_ENABLE_ORDERBOOK)
  set(_rd_has_orderbook 1)
endif()
set(_rd_has_recovery 0)
if(REPLAYDELTA_ENABLE_RECOVERY)
  set(_rd_has_recovery 1)
endif()

if(REPLAYDELTA_ENABLE_SANITIZERS)
  if(MSVC)
    message(FATAL_ERROR "REPLAYDELTA_ENABLE_SANITIZERS is supported on GCC/Clang only.")
  endif()
  if(NOT CMAKE_C_COMPILER_ID STREQUAL CMAKE_CXX_COMPILER_ID)
    message(FATAL_ERROR "REPLAYDELTA_ENABLE_SANITIZERS requires matching C and C++ compilers.")
  endif()
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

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

include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/Dependencies.cmake")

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
    if(REPLAYDELTA_ENABLE_SANITIZERS)
      target_compile_options(${target} PRIVATE
        -fsanitize=address,undefined
        -fno-omit-frame-pointer
        -fno-sanitize-recover=all
      )
      get_target_property(_rd_target_type ${target} TYPE)
      if(_rd_target_type STREQUAL "EXECUTABLE")
        target_link_options(${target} PRIVATE -fsanitize=address,undefined)
      endif()
    endif()
  endif()
  target_compile_definitions(${target} PRIVATE
    "REPLAYDELTA_VERSION=\"${PROJECT_VERSION}\""
    "REPLAYDELTA_GIT_COMMIT=\"${REPLAYDELTA_GIT_COMMIT}\""
    "REPLAYDELTA_BUILD_CONFIG=\"$<CONFIG>\""
  )
endfunction()

# ---------------------------------------------------------------------------
# Core domain-agnostic engine
# ---------------------------------------------------------------------------
add_library(replaydelta_core STATIC
  src/core/src/util/decimal.cpp
  src/core/src/util/exact_json.cpp
  src/core/src/util/sha256.cpp
  src/core/src/util/utf8_path.cpp
  src/core/src/process/external_process.cpp
  src/core/src/trace/trace_record.cpp
  src/core/src/trace/rule_engine.cpp
  src/core/src/trace/diff_engine.cpp
  src/core/src/trace/trace_reducer.cpp
  src/core/src/report/diff_report.cpp
  src/core/src/report/html_report.cpp
)
target_include_directories(replaydelta_core PUBLIC
  "${CMAKE_CURRENT_SOURCE_DIR}/src/core/include"
)
target_link_libraries(replaydelta_core PUBLIC
  replaydelta_nlohmann_json
  Threads::Threads
)
replaydelta_apply_strict_flags(replaydelta_core)

# ---------------------------------------------------------------------------
# OrderBook + MCAP adapter (optional)
# ---------------------------------------------------------------------------
if(REPLAYDELTA_ENABLE_ORDERBOOK)
  add_library(replaydelta_orderbook STATIC
    src/adapters/orderbook/src/types.cpp
    src/adapters/orderbook/src/json_codecs.cpp
    src/adapters/orderbook/src/mcap_archive_reader.cpp
    src/adapters/orderbook/src/mcap_fixture_writer.cpp
    src/adapters/orderbook/src/liquibook_adapter.cpp
    src/adapters/orderbook/src/reference_adapter.cpp
    src/adapters/orderbook/src/orderbook_invariants.cpp
    src/adapters/orderbook/src/trace_aligner.cpp
    src/adapters/orderbook/src/verdict_engine.cpp
    src/adapters/orderbook/src/runner_orchestrator.cpp
    src/adapters/orderbook/src/orderbook_runner.cpp
  )
  target_include_directories(replaydelta_orderbook PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/src/adapters/orderbook/include"
  )
  target_link_libraries(replaydelta_orderbook
    PUBLIC
      replaydelta_core
    PRIVATE
      liquibook_simple
      replaydelta_mcap_headers
  )
  target_compile_definitions(replaydelta_orderbook PRIVATE
    MCAP_COMPRESSION_NO_ZSTD
    MCAP_COMPRESSION_NO_LZ4
  )
  set_source_files_properties(src/adapters/orderbook/src/mcap_archive_reader.cpp PROPERTIES
    COMPILE_DEFINITIONS "MCAP_IMPLEMENTATION"
  )
  if(MSVC)
    set_source_files_properties(src/adapters/orderbook/src/liquibook_adapter.cpp PROPERTIES
      COMPILE_OPTIONS "/wd4834"
    )
  else()
    set_source_files_properties(src/adapters/orderbook/src/liquibook_adapter.cpp PROPERTIES
      COMPILE_OPTIONS "-Wno-unused-result"
    )
  endif()
  replaydelta_apply_strict_flags(replaydelta_orderbook)
endif()

# ---------------------------------------------------------------------------
# SQLite WAL durable recovery (optional; requires OrderBook)
# ---------------------------------------------------------------------------
if(REPLAYDELTA_ENABLE_RECOVERY)
  add_library(replaydelta_recovery STATIC
    src/recovery/src/journal_store.cpp
    src/recovery/src/recovery_coordinator.cpp
    src/recovery/src/recovery_suite.cpp
  )
  target_include_directories(replaydelta_recovery PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/src/recovery/include"
  )
  target_link_libraries(replaydelta_recovery
    PUBLIC
      replaydelta_orderbook
    PRIVATE
      replaydelta_sqlite3
  )
  replaydelta_apply_strict_flags(replaydelta_recovery)
endif()

# ---------------------------------------------------------------------------
# Generalized Genesis plugin
# ---------------------------------------------------------------------------
add_library(replaydelta_genesis STATIC
  src/adapters/genesis/src/genesis_plugin.cpp
)
target_include_directories(replaydelta_genesis PUBLIC
  "${CMAKE_CURRENT_SOURCE_DIR}/src/adapters/genesis/include"
)
target_link_libraries(replaydelta_genesis PUBLIC
  replaydelta_core
)
replaydelta_apply_strict_flags(replaydelta_genesis)

# ---------------------------------------------------------------------------
# Lean TraceDesk exporter
# ---------------------------------------------------------------------------
add_library(replaydelta_tracedesk STATIC
  src/protocols/tracedesk/src/tracedesk_exporter.cpp
)
target_include_directories(replaydelta_tracedesk PUBLIC
  "${CMAKE_CURRENT_SOURCE_DIR}/src/protocols/tracedesk/include"
)
target_link_libraries(replaydelta_tracedesk PUBLIC
  replaydelta_core
)
replaydelta_apply_strict_flags(replaydelta_tracedesk)

add_library(replaydelta_acceptance STATIC
  src/acceptance/src/verify.cpp
  src/acceptance/src/checks.cpp
  src/acceptance/src/html.cpp
  src/adapters/approval/approval.cpp
)
target_include_directories(replaydelta_acceptance
  PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src/acceptance/include"
  PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(replaydelta_acceptance PUBLIC replaydelta_core)
replaydelta_apply_strict_flags(replaydelta_acceptance)

# ---------------------------------------------------------------------------
# CLI executable
# ---------------------------------------------------------------------------
add_executable(replaydelta_cli
  src/cli/cli_platform.cpp
  src/cli/cmd_diff.cpp
  src/cli/cmd_run.cpp
  src/cli/cmd_reduce.cpp
  src/cli/cmd_orderbook.cpp
  src/cli/cmd_genesis.cpp
  src/cli/cmd_export.cpp
  src/cli/cmd_verify.cpp
  src/cli/main.cpp
)
set_target_properties(replaydelta_cli PROPERTIES OUTPUT_NAME "replaydelta")
target_link_libraries(replaydelta_cli PRIVATE
  replaydelta_acceptance
  replaydelta_core
  replaydelta_genesis
  replaydelta_tracedesk
)
if(REPLAYDELTA_ENABLE_ORDERBOOK)
  target_link_libraries(replaydelta_cli PRIVATE replaydelta_orderbook)
endif()
if(REPLAYDELTA_ENABLE_RECOVERY)
  target_link_libraries(replaydelta_cli PRIVATE replaydelta_recovery)
endif()
target_compile_definitions(replaydelta_cli PRIVATE
  "REPLAYDELTA_HAS_ORDERBOOK=${_rd_has_orderbook}"
  "REPLAYDELTA_HAS_RECOVERY=${_rd_has_recovery}"
)
replaydelta_apply_strict_flags(replaydelta_cli)

# ---------------------------------------------------------------------------
# Install rules
# ---------------------------------------------------------------------------
install(TARGETS replaydelta_cli
  RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}"
)
# Package the latest collector sources at install time, including Python-only edits.
find_package(Python3 3.10 QUIET COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
  # These paths are expanded here and parsed again by cmake_install.cmake.
  # Bracket arguments preserve literal Windows backslashes on the second pass.
  install(CODE "
    execute_process(
      COMMAND [==[${Python3_EXECUTABLE}]==] -I -S -B [==[${CMAKE_CURRENT_SOURCE_DIR}/integrations/pack.py]==]
              [==[${CMAKE_CURRENT_BINARY_DIR}/rdflow.pyz]==]
      COMMAND_ERROR_IS_FATAL ANY
    )")
  install(FILES "${CMAKE_CURRENT_BINARY_DIR}/rdflow.pyz" DESTINATION "${CMAKE_INSTALL_BINDIR}")
endif()
install(DIRECTORY cases
  DESTINATION "${CMAKE_INSTALL_DATADIR}/replaydelta"
)
install(DIRECTORY integrations/langgraph integrations/rdflow
  DESTINATION "${CMAKE_INSTALL_DATADIR}/replaydelta/integrations"
  FILES_MATCHING PATTERN "*.py" PATTERN "*.txt" PATTERN "*.md" PATTERN "__pycache__" EXCLUDE)
install(DIRECTORY docs DESTINATION "${CMAKE_INSTALL_DATADIR}/replaydelta"
  FILES_MATCHING PATTERN "*.md")
install(FILES LICENSE README.md CHANGELOG.md
  DESTINATION "${CMAKE_INSTALL_DOCDIR}"
)
install(FILES
  third_party/nlohmann/LICENSE.MIT
  DESTINATION "${CMAKE_INSTALL_DOCDIR}/licenses"
  RENAME "nlohmann_json-LICENSE.MIT"
)
if(REPLAYDELTA_ENABLE_ORDERBOOK)
  install(FILES
    third_party/mcap/LICENSE
    DESTINATION "${CMAKE_INSTALL_DOCDIR}/licenses"
    RENAME "mcap-LICENSE"
  )
  install(FILES
    third_party/liquibook/license.txt
    DESTINATION "${CMAKE_INSTALL_DOCDIR}/licenses"
    RENAME "liquibook-license.txt"
  )
endif()

# ---------------------------------------------------------------------------
# Tests (only when BUILD_TESTING=ON)
# ---------------------------------------------------------------------------
if(BUILD_TESTING)
  add_executable(replaydelta_dummy_target
    tests/dummy_target.cpp
  )
  target_link_libraries(replaydelta_dummy_target PRIVATE
    replaydelta_nlohmann_json
  )
  replaydelta_apply_strict_flags(replaydelta_dummy_target)

  set(_rd_test_sources
    tests/test_decimal_and_util.cpp
    tests/test_diff_and_rules.cpp
    tests/test_external_process_and_reduce.cpp
    tests/test_html_and_report.cpp
    tests/test_genesis_and_tracedesk.cpp
    tests/test_cli_smoke.cpp
    tests/test_acceptance.cpp
    tests/test_acceptance_html.cpp
    tests/test_decisions.cpp
    tests/test_incident_reduction.cpp
  )
  if(REPLAYDELTA_ENABLE_ORDERBOOK)
    list(APPEND _rd_test_sources tests/test_orderbook_and_recovery.cpp)
  endif()

  add_executable(replaydelta_tests ${_rd_test_sources})
  target_include_directories(replaydelta_tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/tests"
  )
  target_link_libraries(replaydelta_tests PRIVATE
    replaydelta_acceptance
    replaydelta_core
    replaydelta_genesis
    replaydelta_tracedesk
    Catch2WithMain
  )
  if(REPLAYDELTA_ENABLE_ORDERBOOK)
    target_link_libraries(replaydelta_tests PRIVATE replaydelta_orderbook)
  endif()
  if(REPLAYDELTA_ENABLE_RECOVERY)
    target_link_libraries(replaydelta_tests PRIVATE replaydelta_recovery)
  endif()
  target_compile_definitions(replaydelta_tests PRIVATE
    "REPLAYDELTA_SOURCE_DIR=\"${CMAKE_CURRENT_SOURCE_DIR}\""
    "REPLAYDELTA_CLI_PATH=\"$<TARGET_FILE:replaydelta_cli>\""
    "REPLAYDELTA_DUMMY_PATH=\"$<TARGET_FILE:replaydelta_dummy_target>\""
    "REPLAYDELTA_HAS_ORDERBOOK=${_rd_has_orderbook}"
    "REPLAYDELTA_HAS_RECOVERY=${_rd_has_recovery}"
  )
  replaydelta_apply_strict_flags(replaydelta_tests)

  add_test(NAME decimal_and_util COMMAND replaydelta_tests "[decimal_util]")
  add_test(NAME diff_and_rules COMMAND replaydelta_tests "[diff_rules]")
  add_test(NAME external_process_and_reduce COMMAND replaydelta_tests "[process_reduce]")
  add_test(NAME html_and_report COMMAND replaydelta_tests "[html_report]")
  if(REPLAYDELTA_ENABLE_ORDERBOOK)
    add_test(NAME orderbook_and_recovery COMMAND replaydelta_tests "[orderbook_recovery]")
  endif()
  add_test(NAME genesis_and_tracedesk COMMAND replaydelta_tests "[genesis_tracedesk]")
  add_test(NAME cli_smoke COMMAND replaydelta_tests "[cli_smoke]")
  add_test(NAME independent_acceptance COMMAND replaydelta_tests "[acceptance]")
endif()
