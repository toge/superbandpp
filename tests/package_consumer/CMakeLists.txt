cmake_minimum_required(VERSION 3.25)
project(superbandpp_package_consumer LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 26)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(superbandpp REQUIRED)

if(NOT TARGET SDBusCpp::sdbus-c++)
  message(FATAL_ERROR "SDBusCpp::sdbus-c++ target was not created by find_package(superbandpp)")
endif()

if(NOT TARGET JPEG::JPEG)
  message(FATAL_ERROR "JPEG::JPEG target was not created by find_package(superbandpp)")
endif()

if(VCPKG_MANIFEST_MODE AND DEFINED VCPKG_INSTALLED_DIR AND NOT "${VCPKG_INSTALLED_DIR}" STREQUAL "")
  cmake_path(IS_PREFIX VCPKG_INSTALLED_DIR "${JPEG_INCLUDE_DIR}" NORMALIZE _jpeg_include_in_consumer_vcpkg)
  if(NOT _jpeg_include_in_consumer_vcpkg)
    message(FATAL_ERROR "JPEG_INCLUDE_DIR (${JPEG_INCLUDE_DIR}) is not under consumer VCPKG_INSTALLED_DIR (${VCPKG_INSTALLED_DIR})")
  endif()
endif()

add_executable(package_consumer main.cpp)
target_link_libraries(package_consumer PRIVATE superband::superbandpp)
target_compile_options(package_consumer PRIVATE
  $<$<CXX_COMPILER_ID:MSVC>:/W4>
  $<$<NOT:$<CXX_COMPILER_ID:MSVC>>:-Wall;-Wextra>
)

file(GENERATE
  OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/consumer_exe_$<IF:$<BOOL:$<CONFIG>>,$<CONFIG>,NOCONFIG>.txt"
  CONTENT "$<TARGET_FILE:package_consumer>"
)
