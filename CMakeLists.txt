cmake_minimum_required(VERSION 3.15)
project(KVstorage VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# ── Core library (shared between targets) ──
add_library(kvstore_core STATIC
    src/kv_store.cpp
)
target_include_directories(kvstore_core PUBLIC include)

# ── Main REPL executable ──
add_executable(kvstore src/main.cpp)
target_link_libraries(kvstore PRIVATE kvstore_core)

# ── Benchmark executable ──
add_executable(kvbench src/benchmark.cpp)
target_link_libraries(kvbench PRIVATE kvstore_core)

# ── Test Suite executable ──
add_executable(kvtest tests/test_kvstore.cpp)
target_link_libraries(kvtest PRIVATE kvstore_core)

# ── TCP Server executable (Mini-Redis) ──
add_executable(kvserver src/server.cpp)
target_link_libraries(kvserver PRIVATE kvstore_core ws2_32)
