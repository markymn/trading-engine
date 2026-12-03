cmake_minimum_required(VERSION 3.25)
project(trading_engine VERSION 0.1.0 LANGUAGES CXX)

# Use standard C++20, without compiler-specific extensions.
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(ENGINE_SANITIZE "Enable address and undefined-behavior sanitizers" OFF)
option(ENGINE_SANITIZE_THREADS "Enable the thread sanitizer" OFF)
option(ENGINE_BUILD_BENCHMARKS "Build the benchmark programs" OFF)

# Download GoogleTest at a fixed version so every machine builds the same code.
include(FetchContent)
set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
  googletest
  GIT_REPOSITORY https://github.com/google/googletest.git
  GIT_TAG v1.18.0
  GIT_SHALLOW TRUE
)
FetchContent_MakeAvailable(googletest)

# The engine is header-only for now. INTERFACE means there is nothing to compile
# here; anything linking to `engine` inherits its include path.
add_library(engine INTERFACE)
target_include_directories(engine INTERFACE include)
find_package(Threads REQUIRED)
target_link_libraries(engine INTERFACE Threads::Threads)

# Warnings and sanitizers for our own programs, not for GoogleTest.
add_library(engine_options INTERFACE)
target_compile_options(engine_options INTERFACE
  -Wall -Wextra -Wpedantic -Wconversion -Wshadow -Werror)
if(ENGINE_SANITIZE)
  target_compile_options(engine_options INTERFACE
    -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer)
  target_link_options(engine_options INTERFACE -fsanitize=address,undefined)
endif()

if(ENGINE_SANITIZE_THREADS)
  # -O1 matters: at -O0 the sanitizer missed a deliberately broken SpscRing.
  target_compile_options(engine_options INTERFACE -O1 -fsanitize=thread -fno-omit-frame-pointer)
  target_link_options(engine_options INTERFACE -fsanitize=thread)
endif()

add_executable(demo src/main.cpp)
target_link_libraries(demo PRIVATE engine engine_options)

enable_testing()
include(GoogleTest)
add_executable(engine_tests
  tests/types_test.cpp
  tests/order_book_test.cpp
  tests/fast_book_test.cpp
  tests/differential_test.cpp
  tests/price_bitmap_test.cpp
  tests/spsc_ring_test.cpp
  tests/itch_test.cpp
  tests/matching_engine_test.cpp
  tests/workload_test.cpp)
target_include_directories(engine_tests PRIVATE bench)
target_link_libraries(engine_tests PRIVATE engine engine_options GTest::gtest_main)
gtest_discover_tests(engine_tests)

# Separate program, because it replaces the global operator new. Sanitizers replace
# it too, and the two clash on Linux, so sanitizer builds leave this program out.
if(NOT ENGINE_SANITIZE AND NOT ENGINE_SANITIZE_THREADS)
  add_executable(allocation_tests tests/allocation_test.cpp)
  target_include_directories(allocation_tests PRIVATE bench)
  target_link_libraries(allocation_tests PRIVATE engine engine_options GTest::gtest_main)
  gtest_discover_tests(allocation_tests)
endif()

if(ENGINE_BUILD_BENCHMARKS)
  set(BENCHMARK_ENABLE_TESTING OFF CACHE BOOL "" FORCE)
  set(BENCHMARK_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
  FetchContent_Declare(
    benchmark
    GIT_REPOSITORY https://github.com/google/benchmark.git
    GIT_TAG v1.10.0
    GIT_SHALLOW TRUE
  )
  FetchContent_MakeAvailable(benchmark)

  add_executable(throughput bench/throughput.cpp)
  target_link_libraries(throughput PRIVATE engine engine_options benchmark::benchmark_main)

  add_executable(latency bench/latency.cpp)
  target_link_libraries(latency PRIVATE engine engine_options)

  add_executable(pipeline bench/pipeline.cpp)
  target_link_libraries(pipeline PRIVATE engine engine_options)

  add_executable(itch_replay bench/itch_replay.cpp)
  target_link_libraries(itch_replay PRIVATE engine engine_options)
endif()
