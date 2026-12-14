cmake_minimum_required(VERSION 3.20)
project(orderbook_engine VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(OB_BUILD_TESTS "Build unit tests" ON)
option(OB_BUILD_BENCHMARKS "Build benchmark and latency harness" ON)
option(OB_BUILD_TOOLS "Build the CSV replay CLI" ON)

if(MSVC)
  set(OB_WARNINGS /W4 /permissive-)
else()
  set(OB_WARNINGS -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion)
endif()

# --- Core library ----------------------------------------------------------
add_library(orderbook src/order_book.cpp)
target_include_directories(orderbook PUBLIC include)
target_compile_options(orderbook PRIVATE ${OB_WARNINGS})

include(FetchContent)

# --- Tests -----------------------------------------------------------------
if(OB_BUILD_TESTS)
  FetchContent_Declare(
    googletest
    URL https://github.com/google/googletest/archive/refs/tags/v1.15.2.tar.gz
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
  set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
  set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
  FetchContent_MakeAvailable(googletest)

  enable_testing()
  add_executable(unit_tests
    tests/test_object_pool.cpp
    tests/test_order_id_map.cpp
    tests/test_order_book.cpp
    tests/test_randomized.cpp
    tests/test_spsc_queue.cpp)
  find_package(Threads REQUIRED)
  target_link_libraries(unit_tests PRIVATE orderbook GTest::gtest_main Threads::Threads)
  target_compile_options(unit_tests PRIVATE ${OB_WARNINGS})
  include(GoogleTest)
  gtest_discover_tests(unit_tests)
endif()

# --- Benchmarks ------------------------------------------------------------
if(OB_BUILD_BENCHMARKS)
  FetchContent_Declare(
    benchmark
    URL https://github.com/google/benchmark/archive/refs/tags/v1.9.1.tar.gz
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
  set(BENCHMARK_ENABLE_TESTING OFF CACHE BOOL "" FORCE)
  set(BENCHMARK_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
  set(BENCHMARK_ENABLE_WERROR OFF CACHE BOOL "" FORCE)
  set(BENCHMARK_ENABLE_GTEST_TESTS OFF CACHE BOOL "" FORCE)
  FetchContent_MakeAvailable(benchmark)

  add_executable(bench_orderbook bench/bench_order_book.cpp)
  target_link_libraries(bench_orderbook PRIVATE orderbook benchmark::benchmark)

  find_package(Threads REQUIRED)
  add_executable(bench_threads bench/bench_threads.cpp)
  target_link_libraries(bench_threads PRIVATE orderbook Threads::Threads)
  target_compile_options(bench_threads PRIVATE ${OB_WARNINGS})

  add_executable(latency_harness bench/latency_harness.cpp)
  target_link_libraries(latency_harness PRIVATE orderbook)
  target_compile_options(latency_harness PRIVATE ${OB_WARNINGS})
endif()

# --- Tools -----------------------------------------------------------------
if(OB_BUILD_TOOLS)
  add_executable(replay tools/replay.cpp)
  target_link_libraries(replay PRIVATE orderbook)
  target_compile_options(replay PRIVATE ${OB_WARNINGS})
endif()
