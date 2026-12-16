cmake_minimum_required(VERSION 3.20)
project(doomsday VERSION 1.0.0 LANGUAGES CXX C)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

option(DOOMSDAY_BUILD_GUI "Build the Qt 6 Widgets desktop application" ON)
option(DOOMSDAY_BUILD_TESTS "Build automated tests" ON)

# ---------------------------------------------------------------------------
# Pinned llama.cpp (vendored source snapshot in third_party/llama.cpp)
# ---------------------------------------------------------------------------
if(MSVC)
  add_compile_options(/Zc:char8_t-)
endif()

set(LLAMA_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(LLAMA_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(LLAMA_BUILD_SERVER OFF CACHE BOOL "" FORCE)
set(LLAMA_BUILD_TOOLS OFF CACHE BOOL "" FORCE)
set(LLAMA_BUILD_APP OFF CACHE BOOL "" FORCE)
set(LLAMA_CURL OFF CACHE BOOL "" FORCE)
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
if(NOT DEFINED GGML_NATIVE)
  set(GGML_NATIVE ON CACHE BOOL "Use -march=native SIMD for the build machine")
endif()
add_subdirectory(third_party/llama.cpp EXCLUDE_FROM_ALL)

# ---------------------------------------------------------------------------
# Core library (no Qt, no network code)
# ---------------------------------------------------------------------------
add_library(doomsday_core STATIC
  src/core/util.cpp
  src/core/json.cpp
  src/core/sha256.cpp
  src/core/gguf.cpp
  src/core/config.cpp
  src/core/registry.cpp
  src/core/conversation.cpp
  src/core/inference.cpp
  src/core/network_guard.cpp
  src/core/diagnostics.cpp
  src/core/knowledge.cpp
  src/core/kb_extract.cpp
  src/core/kb_chunk.cpp
  src/core/kb_embed.cpp
  src/core/kb_store.cpp
  src/core/kb_ingest.cpp
  src/core/kb_retrieve.cpp
  src/core/kb_rag.cpp
  src/core/kb_acquire.cpp
)
if(WIN32)
  target_sources(doomsday_core PRIVATE third_party/sqlite/sqlite-amalgamation-3450100/sqlite3.c)
  target_include_directories(doomsday_core PUBLIC third_party/sqlite/sqlite-amalgamation-3450100)
else()
  target_link_libraries(doomsday_core PUBLIC sqlite3)
endif()
target_include_directories(doomsday_core PUBLIC src/core third_party/llama.cpp/include)
target_compile_options(doomsday_core PRIVATE $<$<NOT:$<CXX_COMPILER_ID:MSVC>>:-Wall;-Wextra>)
target_link_libraries(doomsday_core PUBLIC llama)
if(NOT WIN32)
  target_link_libraries(doomsday_core PRIVATE pthread dl m z)
endif()

# ---------------------------------------------------------------------------
# CLI (independent from Qt)
# ---------------------------------------------------------------------------
add_executable(doomsday src/cli/main.cpp)
target_link_libraries(doomsday PRIVATE doomsday_core)
target_compile_options(doomsday PRIVATE $<$<NOT:$<CXX_COMPILER_ID:MSVC>>:-Wall;-Wextra>)
if(UNIX AND NOT APPLE)
  # Resolve bundled docs relative to the executable's directory (../documentation).
  set_target_properties(doomsday PROPERTIES BUILD_RPATH "$ORIGIN" INSTALL_RPATH "$ORIGIN")
endif()

# ---------------------------------------------------------------------------
# GUI (Qt 6 Widgets; QtNetwork is deliberately not linked)
# ---------------------------------------------------------------------------
if(DOOMSDAY_BUILD_GUI)
  find_package(Qt6 REQUIRED COMPONENTS Widgets Concurrent)
  set(CMAKE_AUTOMOC ON)
  add_executable(doomsday-gui
    src/gui/main.cpp
    src/gui/mainwindow.cpp
    src/gui/mainwindow.h
    src/gui/chatworker.cpp
    src/gui/chatworker.h
  )
  target_link_libraries(doomsday-gui PRIVATE doomsday_core Qt6::Widgets Qt6::Concurrent)
  target_include_directories(doomsday-gui PRIVATE src/core)
  target_compile_options(doomsday-gui PRIVATE $<$<NOT:$<CXX_COMPILER_ID:MSVC>>:-Wall;-Wextra>)
  if(UNIX AND NOT APPLE)
    # Find bundled Qt libraries next to the binary when packaged in DOOMSDAY.
    set_target_properties(doomsday-gui PROPERTIES BUILD_RPATH "$ORIGIN;$ORIGIN/lib" INSTALL_RPATH "$ORIGIN;$ORIGIN/lib")
  endif()
endif()

# ---------------------------------------------------------------------------
# Tests
# ---------------------------------------------------------------------------
if(DOOMSDAY_BUILD_TESTS)
  enable_testing()
  add_executable(doomsday-tests tests/test_core.cpp)
  target_link_libraries(doomsday-tests PRIVATE doomsday_core)
  target_compile_options(doomsday-tests PRIVATE $<$<NOT:$<CXX_COMPILER_ID:MSVC>>:-Wall;-Wextra>)
  target_compile_definitions(doomsday-tests PRIVATE DOOMSDAY_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
  add_test(NAME core COMMAND doomsday-tests)
  add_test(NAME cli COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/tests/run_cli_tests.sh
           $<TARGET_FILE:doomsday> ${CMAKE_CURRENT_SOURCE_DIR})
  set_tests_properties(cli PROPERTIES ENVIRONMENT "DOOMSDAY_TEST_ROOT=${CMAKE_CURRENT_SOURCE_DIR}" SKIP_RETURN_CODE 77)
endif()

install(TARGETS doomsday RUNTIME DESTINATION bin)
if(DOOMSDAY_BUILD_GUI)
  install(TARGETS doomsday-gui RUNTIME DESTINATION bin)
endif()
