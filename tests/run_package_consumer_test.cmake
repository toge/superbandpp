cmake_minimum_required(VERSION 3.25)

if(NOT DEFINED SUPERBANDPP_BUILD_DIR OR NOT DEFINED SUPERBANDPP_CONSUMER_SOURCE_DIR OR NOT DEFINED SUPERBANDPP_WORK_DIR)
  message(FATAL_ERROR "Missing required test parameters")
endif()

file(REMOVE_RECURSE "${SUPERBANDPP_WORK_DIR}")
file(MAKE_DIRECTORY "${SUPERBANDPP_WORK_DIR}")

set(install_prefix "${SUPERBANDPP_WORK_DIR}/prefix")
set(consumer_build_dir "${SUPERBANDPP_WORK_DIR}/consumer-build")

set(install_cmd "${CMAKE_COMMAND}" --install "${SUPERBANDPP_BUILD_DIR}" --prefix "${install_prefix}")
if(DEFINED SUPERBANDPP_CONFIG AND NOT "${SUPERBANDPP_CONFIG}" STREQUAL "")
  list(APPEND install_cmd --config "${SUPERBANDPP_CONFIG}")
endif()

execute_process(
  COMMAND ${install_cmd}
  RESULT_VARIABLE install_result
)
if(NOT install_result EQUAL 0)
  message(FATAL_ERROR "Failed to install superbandpp (exit code ${install_result})")
endif()

set(configure_cmd
  "${CMAKE_COMMAND}"
  -S "${SUPERBANDPP_CONSUMER_SOURCE_DIR}"
  -B "${consumer_build_dir}"
  "-DCMAKE_PREFIX_PATH=${install_prefix}"
)
if(DEFINED SUPERBANDPP_BUILD_TYPE AND NOT "${SUPERBANDPP_BUILD_TYPE}" STREQUAL "")
  list(APPEND configure_cmd "-DCMAKE_BUILD_TYPE=${SUPERBANDPP_BUILD_TYPE}")
endif()
if(DEFINED SUPERBANDPP_CXX_COMPILER AND NOT "${SUPERBANDPP_CXX_COMPILER}" STREQUAL "")
  list(APPEND configure_cmd "-DCMAKE_CXX_COMPILER=${SUPERBANDPP_CXX_COMPILER}")
endif()
if(DEFINED SUPERBANDPP_CXX_FLAGS AND NOT "${SUPERBANDPP_CXX_FLAGS}" STREQUAL "")
  list(APPEND configure_cmd "-DCMAKE_CXX_FLAGS=${SUPERBANDPP_CXX_FLAGS}")
endif()
if(DEFINED SUPERBANDPP_EXE_LINKER_FLAGS AND NOT "${SUPERBANDPP_EXE_LINKER_FLAGS}" STREQUAL "")
  list(APPEND configure_cmd "-DCMAKE_EXE_LINKER_FLAGS=${SUPERBANDPP_EXE_LINKER_FLAGS}")
endif()
if(DEFINED SUPERBANDPP_TOOLCHAIN_FILE AND NOT "${SUPERBANDPP_TOOLCHAIN_FILE}" STREQUAL "")
  list(APPEND configure_cmd "-DCMAKE_TOOLCHAIN_FILE=${SUPERBANDPP_TOOLCHAIN_FILE}")
  if(DEFINED SUPERBANDPP_VCPKG_INSTALLED_DIR AND NOT "${SUPERBANDPP_VCPKG_INSTALLED_DIR}" STREQUAL "")
    list(APPEND configure_cmd
      "-DVCPKG_MANIFEST_MODE=OFF"
      "-DVCPKG_INSTALLED_DIR=${SUPERBANDPP_VCPKG_INSTALLED_DIR}"
    )
  endif()
  if(DEFINED SUPERBANDPP_VCPKG_TARGET_TRIPLET AND NOT "${SUPERBANDPP_VCPKG_TARGET_TRIPLET}" STREQUAL "")
    list(APPEND configure_cmd "-DVCPKG_TARGET_TRIPLET=${SUPERBANDPP_VCPKG_TARGET_TRIPLET}")
  endif()
endif()

execute_process(
  COMMAND ${configure_cmd}
  RESULT_VARIABLE configure_result
)
if(NOT configure_result EQUAL 0)
  message(FATAL_ERROR "Failed to configure consumer project (exit code ${configure_result})")
endif()

set(build_cmd "${CMAKE_COMMAND}" --build "${consumer_build_dir}")
if(DEFINED SUPERBANDPP_CONFIG AND NOT "${SUPERBANDPP_CONFIG}" STREQUAL "")
  list(APPEND build_cmd --config "${SUPERBANDPP_CONFIG}")
endif()

execute_process(
  COMMAND ${build_cmd}
  RESULT_VARIABLE build_result
)
if(NOT build_result EQUAL 0)
  message(FATAL_ERROR "Failed to build consumer project (exit code ${build_result})")
endif()

if(DEFINED SUPERBANDPP_CONFIG AND NOT "${SUPERBANDPP_CONFIG}" STREQUAL "" AND EXISTS "${consumer_build_dir}/${SUPERBANDPP_CONFIG}/package_consumer")
  set(consumer_exe "${consumer_build_dir}/${SUPERBANDPP_CONFIG}/package_consumer")
else()
  set(consumer_exe "${consumer_build_dir}/package_consumer")
endif()

execute_process(
  COMMAND "${consumer_exe}"
  RESULT_VARIABLE run_result
)
if(NOT run_result EQUAL 0)
  message(FATAL_ERROR "Consumer executable failed (exit code ${run_result})")
endif()
