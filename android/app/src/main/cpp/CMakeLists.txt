cmake_minimum_required(VERSION 3.22.1)
project("doomsday" VERSION 1.0.0 LANGUAGES C CXX)
set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED true)

if(DEFINED ANDROID_ABI)
    if(ANDROID_ABI STREQUAL "arm64-v8a")
        set(GGML_SYSTEM_ARCH "ARM")
        set(GGML_CPU_KLEIDIAI ON)
        set(GGML_OPENMP ON)
    elseif(ANDROID_ABI STREQUAL "x86_64")
        set(GGML_SYSTEM_ARCH "x86")
        set(GGML_CPU_KLEIDIAI OFF)
        set(GGML_OPENMP OFF)
    endif()
endif()

set(LLAMA_SRC ${CMAKE_CURRENT_LIST_DIR}/../../../../..//third_party/llama.cpp)
set(DOOMSDAY_SRC ${CMAKE_CURRENT_LIST_DIR}/../../../../..)

set(LLAMA_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(LLAMA_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(LLAMA_BUILD_SERVER OFF CACHE BOOL "" FORCE)
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(GGML_NATIVE OFF CACHE BOOL "" FORCE)

add_subdirectory(${LLAMA_SRC} build-llama)

set(SQLITE_SRC ${DOOMSDAY_SRC}/third_party/sqlite/sqlite-amalgamation-3450100)
set(DOOMSDAY_CORE_SOURCES
    ${SQLITE_SRC}/sqlite3.c
    ${DOOMSDAY_SRC}/src/core/util.cpp
    ${DOOMSDAY_SRC}/src/core/json.cpp
    ${DOOMSDAY_SRC}/src/core/sha256.cpp
    ${DOOMSDAY_SRC}/src/core/gguf.cpp
    ${DOOMSDAY_SRC}/src/core/config.cpp
    ${DOOMSDAY_SRC}/src/core/registry.cpp
    ${DOOMSDAY_SRC}/src/core/conversation.cpp
    ${DOOMSDAY_SRC}/src/core/inference.cpp
    ${DOOMSDAY_SRC}/src/core/network_guard.cpp
    ${DOOMSDAY_SRC}/src/core/diagnostics.cpp
    ${DOOMSDAY_SRC}/src/core/knowledge.cpp
    ${DOOMSDAY_SRC}/src/core/kb_extract.cpp
    ${DOOMSDAY_SRC}/src/core/kb_chunk.cpp
    ${DOOMSDAY_SRC}/src/core/kb_embed.cpp
    ${DOOMSDAY_SRC}/src/core/kb_store.cpp
    ${DOOMSDAY_SRC}/src/core/kb_ingest.cpp
    ${DOOMSDAY_SRC}/src/core/kb_retrieve.cpp
    ${DOOMSDAY_SRC}/src/core/kb_rag.cpp
    ${DOOMSDAY_SRC}/src/core/kb_acquire.cpp
)

add_library(doomsday_core STATIC ${DOOMSDAY_CORE_SOURCES})
target_compile_definitions(doomsday_core PRIVATE SQLITE_ENABLE_FTS5=1 SQLITE_THREADSAFE=1)
target_include_directories(doomsday_core PUBLIC ${DOOMSDAY_SRC}/src/core ${LLAMA_SRC}/include ${LLAMA_SRC}/ggml/include ${SQLITE_SRC})
target_link_libraries(doomsday_core PUBLIC llama)
target_link_libraries(doomsday_core PRIVATE z m)

add_library(doomsday SHARED doomsday_jni.cpp)
target_include_directories(doomsday PRIVATE ${DOOMSDAY_SRC}/src/core ${LLAMA_SRC}/include ${LLAMA_SRC}/ggml/include)
target_link_libraries(doomsday doomsday_core llama android log)
