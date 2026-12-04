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

