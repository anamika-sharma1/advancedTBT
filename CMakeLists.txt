cmake_minimum_required(VERSION 3.16)
project(itch_feed_handler CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

set(CMAKE_CXX_FLAGS_RELEASE "-O3 -march=native -DNDEBUG")
set(CMAKE_CXX_FLAGS_DEBUG   "-O0 -g -fsanitize=address,undefined -fno-omit-frame-pointer")
set(CMAKE_EXE_LINKER_FLAGS_DEBUG "-fsanitize=address,undefined")
add_compile_options(-Wall -Wextra -Wpedantic -Wconversion)

add_library(feed INTERFACE)
target_include_directories(feed INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/include)

foreach(tool itch_gen itch_replay mold_publisher feed_receiver)
    add_executable(${tool} tools/${tool}.cpp)
    target_link_libraries(${tool} PRIVATE feed)
endforeach()

add_executable(feed_tests tests/test_feed.cpp)
target_link_libraries(feed_tests PRIVATE feed)

enable_testing()
add_test(NAME feed_tests COMMAND feed_tests)
