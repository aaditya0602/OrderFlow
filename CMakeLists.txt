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
