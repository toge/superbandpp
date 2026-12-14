cmake_minimum_required(VERSION 3.25)
project(superbandpp VERSION 0.1.0 DESCRIPTION "SuperBand BG02 electronic badge control library" LANGUAGES CXX)

include(GNUInstallDirs)

set(CMAKE_CXX_STANDARD 26)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(sdbus-c++ CONFIG REQUIRED)
# jpegli port (toge/my-vcpkg-ports) は libjpeg-turbo 互換の libjpeg.so を提供する
find_package(JPEG REQUIRED)

add_library(superbandpp
  src/badge.cpp
  src/jpeg_encode.cpp
)
add_library(superband::superbandpp ALIAS superbandpp)
target_include_directories(superbandpp PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)
target_include_directories(superbandpp PRIVATE src)
target_link_libraries(superbandpp
  PUBLIC SDBusCpp::sdbus-c++
  PRIVATE JPEG::JPEG
)
target_compile_features(superbandpp PUBLIC cxx_std_23)
target_compile_options(superbandpp PRIVATE -Wall -Wextra)

install(TARGETS superbandpp EXPORT superbandppTargets)
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT superbandppTargets
  FILE superbandppTargets.cmake
  NAMESPACE superband::
  DESTINATION lib/cmake/superbandpp
)

include(CMakePackageConfigHelpers)
configure_package_config_file(
  cmake/superbandppConfig.cmake.in
  ${CMAKE_CURRENT_BINARY_DIR}/superbandppConfig.cmake
  INSTALL_DESTINATION lib/cmake/superbandpp
)
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/superbandppConfig.cmake
  DESTINATION lib/cmake/superbandpp
)

include(CTest)
if(BUILD_TESTING)
  add_executable(protocol_test tests/protocol_test.cpp)
  target_include_directories(protocol_test PRIVATE src)
  target_link_libraries(protocol_test PRIVATE superbandpp)
  add_test(NAME protocol_test COMMAND protocol_test)

  add_executable(discovery_test tests/discovery_test.cpp)
  target_include_directories(discovery_test PRIVATE src)
  target_link_libraries(discovery_test PRIVATE superbandpp)
  target_compile_options(discovery_test PRIVATE -Wall -Wextra)
  add_test(NAME discovery_test COMMAND discovery_test)

  add_executable(gatt_test tests/gatt_test.cpp)
  target_include_directories(gatt_test PRIVATE src)
  target_link_libraries(gatt_test PRIVATE superbandpp)
  target_compile_options(gatt_test PRIVATE -Wall -Wextra)
  add_test(NAME gatt_test COMMAND gatt_test)

  add_executable(jpeg_encode_test tests/jpeg_encode_test.cpp)
  target_include_directories(jpeg_encode_test PRIVATE src)
  target_link_libraries(jpeg_encode_test PRIVATE superbandpp)
  target_compile_options(jpeg_encode_test PRIVATE -Wall -Wextra)
  add_test(NAME jpeg_encode_test COMMAND jpeg_encode_test)

  add_executable(badge_test tests/badge_test.cpp)
  target_link_libraries(badge_test PRIVATE superbandpp)
  target_compile_options(badge_test PRIVATE -Wall -Wextra)
  add_test(NAME badge_test COMMAND badge_test)

  add_test(
    NAME package_consumer_test
    COMMAND "${CMAKE_COMMAND}"
      "-DSUPERBANDPP_BUILD_DIR=${CMAKE_CURRENT_BINARY_DIR}"
      "-DSUPERBANDPP_CONSUMER_SOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/tests/package_consumer"
      "-DSUPERBANDPP_WORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/package_consumer_test"
      "-DSUPERBANDPP_GENERATOR=${CMAKE_GENERATOR}"
      "-DSUPERBANDPP_GENERATOR_PLATFORM=${CMAKE_GENERATOR_PLATFORM}"
      "-DSUPERBANDPP_GENERATOR_TOOLSET=${CMAKE_GENERATOR_TOOLSET}"
      "-DSUPERBANDPP_CONFIG=$<CONFIG>"
      "-DSUPERBANDPP_BUILD_TYPE=${CMAKE_BUILD_TYPE}"
      "-DSUPERBANDPP_CXX_COMPILER=${CMAKE_CXX_COMPILER}"
      "-DSUPERBANDPP_CXX_FLAGS=${CMAKE_CXX_FLAGS}"
      "-DSUPERBANDPP_EXE_LINKER_FLAGS=${CMAKE_EXE_LINKER_FLAGS}"
      "-DSUPERBANDPP_EXECUTABLE_SUFFIX=${CMAKE_EXECUTABLE_SUFFIX}"
      "-DSUPERBANDPP_TOOLCHAIN_FILE=${CMAKE_TOOLCHAIN_FILE}"
      "-DSUPERBANDPP_VCPKG_TARGET_TRIPLET=${VCPKG_TARGET_TRIPLET}"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_package_consumer_test.cmake"
  )
endif()
