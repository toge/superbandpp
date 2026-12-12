cmake_minimum_required(VERSION 3.25)
project(superbandpp_package_consumer LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 26)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(superbandpp REQUIRED)

add_executable(package_consumer main.cpp)
target_link_libraries(package_consumer PRIVATE superband::superbandpp)
target_compile_options(package_consumer PRIVATE -Wall -Wextra)
