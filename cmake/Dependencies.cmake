include(FetchContent)

set(REPLAYDELTA_LOCAL_DEPS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/deps"
    CACHE PATH "Optional local cache directory for sqlite3 and catch2")
option(REPLAYDELTA_USE_SYSTEM_SQLITE "Use system SQLite3 via find_package(SQLite3) instead of amalgamation" OFF)

# ---------------------------------------------------------------------------
# 1. Vendored lightweight third-party targets (nlohmann/json, mcap, liquibook)
# ---------------------------------------------------------------------------
add_library(replaydelta_nlohmann_json INTERFACE)
target_include_directories(replaydelta_nlohmann_json SYSTEM INTERFACE
  "${CMAKE_CURRENT_SOURCE_DIR}/third_party"
)

if(REPLAYDELTA_ENABLE_ORDERBOOK)
  add_library(replaydelta_mcap_headers INTERFACE)
  target_include_directories(replaydelta_mcap_headers SYSTEM INTERFACE
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party"
  )

  add_library(liquibook_simple STATIC
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/liquibook/simple/simple_order.cpp"
  )
  target_include_directories(liquibook_simple SYSTEM PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/liquibook"
  )
  target_compile_features(liquibook_simple PUBLIC cxx_std_20)
  if(MSVC)
    target_compile_options(liquibook_simple PRIVATE /w /utf-8 /Zc:__cplusplus /EHsc)
  else()
    target_compile_options(liquibook_simple PRIVATE -w)
  endif()
endif()

# ---------------------------------------------------------------------------
# 2. SQLite3 (only when REPLAYDELTA_ENABLE_RECOVERY=ON)
# ---------------------------------------------------------------------------
if(REPLAYDELTA_ENABLE_RECOVERY)
  if(REPLAYDELTA_USE_SYSTEM_SQLITE)
    find_package(SQLite3 REQUIRED)
    add_library(replaydelta_sqlite3 INTERFACE)
    target_link_libraries(replaydelta_sqlite3 INTERFACE SQLite::SQLite3)
  else()
    set(_rd_sqlite_dir "")
    if(EXISTS "${REPLAYDELTA_LOCAL_DEPS_DIR}/sqlite3/sqlite3.c" AND
       EXISTS "${REPLAYDELTA_LOCAL_DEPS_DIR}/sqlite3/sqlite3.h")
      set(_rd_sqlite_dir "${REPLAYDELTA_LOCAL_DEPS_DIR}/sqlite3")
      message(STATUS "ReplayDelta: using local SQLite3 amalgamation at ${_rd_sqlite_dir}")
    else()
      message(STATUS "ReplayDelta: fetching SQLite3 amalgamation 3.50.4 via FetchContent")
      FetchContent_Declare(
        sqlite3_amalgamation_src
        URL "https://www.sqlite.org/2025/sqlite-amalgamation-3500400.zip"
        URL_HASH "SHA256=1d3049dd0f830a025a53105fc79fd2ab9431aea99e137809d064d8ee8356b032"
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
      )
      FetchContent_MakeAvailable(sqlite3_amalgamation_src)
      set(_rd_sqlite_dir "${sqlite3_amalgamation_src_SOURCE_DIR}")
    endif()

    add_library(sqlite3_amalgamation STATIC
      "${_rd_sqlite_dir}/sqlite3.c"
    )
    target_include_directories(sqlite3_amalgamation SYSTEM PUBLIC
      "${_rd_sqlite_dir}"
    )
    target_link_libraries(sqlite3_amalgamation PUBLIC
      Threads::Threads
      ${CMAKE_DL_LIBS}
    )
    target_compile_definitions(sqlite3_amalgamation PRIVATE
      SQLITE_THREADSAFE=1
      SQLITE_DEFAULT_WAL_SYNCHRONOUS=2
    )
    if(MSVC)
      target_compile_options(sqlite3_amalgamation PRIVATE /w /utf-8)
    else()
      target_compile_options(sqlite3_amalgamation PRIVATE -w)
    endif()
    if(REPLAYDELTA_ENABLE_SANITIZERS)
      target_compile_options(sqlite3_amalgamation PRIVATE -fsanitize=address -fno-omit-frame-pointer)
    endif()

    add_library(replaydelta_sqlite3 ALIAS sqlite3_amalgamation)
  endif()
endif()

# ---------------------------------------------------------------------------
# 3. Catch2 v3.16.1 amalgamated (only when BUILD_TESTING=ON)
# ---------------------------------------------------------------------------
if(BUILD_TESTING)
  set(_rd_catch2_dir "")
  if(EXISTS "${REPLAYDELTA_LOCAL_DEPS_DIR}/catch2/catch_amalgamated.cpp" AND
     EXISTS "${REPLAYDELTA_LOCAL_DEPS_DIR}/catch2/catch_amalgamated.hpp")
    set(_rd_catch2_dir "${REPLAYDELTA_LOCAL_DEPS_DIR}/catch2")
    message(STATUS "ReplayDelta: using local Catch2 at ${_rd_catch2_dir}")
  else()
    set(_rd_catch2_dir "${CMAKE_BINARY_DIR}/_deps/catch2-v3.16.1")
    file(MAKE_DIRECTORY "${_rd_catch2_dir}")

    if(NOT EXISTS "${_rd_catch2_dir}/catch_amalgamated.hpp")
      message(STATUS "ReplayDelta: downloading Catch2 v3.16.1 catch_amalgamated.hpp")
      file(DOWNLOAD
        "https://github.com/catchorg/Catch2/releases/download/v3.16.1/catch_amalgamated.hpp"
        "${_rd_catch2_dir}/catch_amalgamated.hpp"
        EXPECTED_HASH "SHA256=f354576b9fe94f110dc4cc2210e6288c8d4915132f9ff97a57e61798eb9ad541"
        STATUS _catch_hpp_status
      )
      list(GET _catch_hpp_status 0 _catch_hpp_code)
      if(NOT _catch_hpp_code EQUAL 0)
        file(REMOVE "${_rd_catch2_dir}/catch_amalgamated.hpp")
        message(FATAL_ERROR "Failed to download Catch2 catch_amalgamated.hpp: ${_catch_hpp_status}")
      endif()
    endif()

    if(NOT EXISTS "${_rd_catch2_dir}/catch_amalgamated.cpp")
      message(STATUS "ReplayDelta: downloading Catch2 v3.16.1 catch_amalgamated.cpp")
      file(DOWNLOAD
        "https://github.com/catchorg/Catch2/releases/download/v3.16.1/catch_amalgamated.cpp"
        "${_rd_catch2_dir}/catch_amalgamated.cpp"
        EXPECTED_HASH "SHA256=51cbc6feeb16cdc8f37d757161526983409b4a82f96463f886e65528a2eff39b"
        STATUS _catch_cpp_status
      )
      list(GET _catch_cpp_status 0 _catch_cpp_code)
      if(NOT _catch_cpp_code EQUAL 0)
        file(REMOVE "${_rd_catch2_dir}/catch_amalgamated.cpp")
        message(FATAL_ERROR "Failed to download Catch2 catch_amalgamated.cpp: ${_catch_cpp_status}")
      endif()
    endif()
  endif()

  add_library(Catch2WithMain STATIC
    "${_rd_catch2_dir}/catch_amalgamated.cpp"
  )
  target_include_directories(Catch2WithMain SYSTEM PUBLIC
    "${_rd_catch2_dir}"
  )
  target_compile_features(Catch2WithMain PUBLIC cxx_std_20)
  if(MSVC)
    target_compile_options(Catch2WithMain PRIVATE /w /utf-8 /Zc:__cplusplus /EHsc)
  else()
    target_compile_options(Catch2WithMain PRIVATE -w)
  endif()
  if(REPLAYDELTA_ENABLE_SANITIZERS)
    target_compile_options(Catch2WithMain PRIVATE -fsanitize=address -fno-omit-frame-pointer)
  endif()
endif()

if(REPLAYDELTA_ENABLE_SANITIZERS AND REPLAYDELTA_ENABLE_ORDERBOOK)
  target_compile_options(liquibook_simple PRIVATE -fsanitize=address -fno-omit-frame-pointer)
endif()
