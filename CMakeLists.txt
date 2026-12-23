cmake_minimum_required(VERSION 3.24)
project(OrderFlow VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release)
endif()

option(ORDERFLOW_SANITIZE "Build with AddressSanitizer and UndefinedBehaviorSanitizer" OFF)
option(ORDERFLOW_BUILD_TESTS "Build unit tests" ON)
option(ORDERFLOW_BUILD_BENCHMARKS "Build benchmarks" ON)

add_library(orderflow_options INTERFACE)
target_include_directories(orderflow_options INTERFACE include)
target_compile_options(orderflow_options INTERFACE -Wall -Wextra -Wpedantic -Wconversion -Wshadow)
if(ORDERFLOW_SANITIZE)
  target_compile_options(orderflow_options INTERFACE
    -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer)
  target_link_options(orderflow_options INTERFACE -fsanitize=address,undefined)
endif()

function(orderflow_library name)
  add_library(orderflow_${name} STATIC src/${name}.cpp)
  target_link_libraries(orderflow_${name} PUBLIC orderflow_options ${ARGN})
endfunction()

orderflow_library(order_book)
orderflow_library(fast_order_book)
orderflow_library(matching_engine orderflow_order_book orderflow_fast_order_book)
orderflow_library(itch_parser)
orderflow_library(replay_engine orderflow_order_book orderflow_fast_order_book orderflow_itch_parser)

add_executable(orderflow apps/orderflow_cli.cpp)
target_link_libraries(orderflow PRIVATE orderflow_replay_engine orderflow_matching_engine)

include(FetchContent)

if(ORDERFLOW_BUILD_TESTS)
  FetchContent_Declare(googletest
    URL https://github.com/google/googletest/archive/refs/tags/v1.17.0.tar.gz)
  FetchContent_MakeAvailable(googletest)
  enable_testing()
  include(GoogleTest)

  function(orderflow_test name)
    add_executable(${name}_tests tests/${name}_tests.cpp)
    target_link_libraries(${name}_tests PRIVATE ${ARGN} GTest::gtest_main)
    gtest_discover_tests(${name}_tests)
  endfunction()

  orderflow_test(order_book orderflow_order_book)
  orderflow_test(fast_order_book orderflow_fast_order_book orderflow_order_book)
  orderflow_test(matching orderflow_matching_engine)
  orderflow_test(parser orderflow_itch_parser)
  orderflow_test(replay orderflow_replay_engine)
endif()

# ---- Benchmarks ----
if(ORDERFLOW_BUILD_BENCHMARKS)
  set(BENCHMARK_ENABLE_TESTING OFF CACHE BOOL "" FORCE)
  set(BENCHMARK_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
  FetchContent_Declare(googlebenchmark
    URL https://github.com/google/benchmark/archive/refs/tags/v1.9.4.tar.gz)
  FetchContent_MakeAvailable(googlebenchmark)
  find_package(Threads REQUIRED)

  # Recorded in every result file.
  string(TOUPPER "${CMAKE_BUILD_TYPE}" orderflow_build_type)
  string(STRIP "${CMAKE_CXX_FLAGS} ${CMAKE_CXX_FLAGS_${orderflow_build_type}}" orderflow_bench_flags)
  if(ORDERFLOW_SANITIZE)
    string(APPEND orderflow_bench_flags " -fsanitize=address,undefined")
  endif()

  function(orderflow_benchmark name)
    add_executable(${name}_bench benchmarks/${name}_bench.cpp)
    target_link_libraries(${name}_bench PRIVATE
      orderflow_order_book orderflow_fast_order_book ${ARGN})
    target_compile_definitions(${name}_bench PRIVATE
      ORDERFLOW_BENCH_COMPILER="${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}"
      ORDERFLOW_BENCH_FLAGS="${orderflow_bench_flags}")
  endfunction()

  orderflow_benchmark(order_book benchmark::benchmark)
  orderflow_benchmark(replay orderflow_itch_parser benchmark::benchmark Threads::Threads)
  orderflow_benchmark(latency)
endif()
# ---- End benchmarks ----
