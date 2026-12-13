cmake_minimum_required(VERSION 3.25)

if(NOT DEFINED SUPERBANDPP_BUILD_DIR OR NOT DEFINED SUPERBANDPP_CONSUMER_SOURCE_DIR OR NOT DEFINED SUPERBANDPP_WORK_DIR)
  message(FATAL_ERROR "Missing required test parameters")
endif()

file(REMOVE_RECURSE "${SUPERBANDPP_WORK_DIR}")
file(MAKE_DIRECTORY "${SUPERBANDPP_WORK_DIR}")

set(install_prefix "${SUPERBANDPP_WORK_DIR}/prefix")
set(consumer_build_dir "${SUPERBANDPP_WORK_DIR}/consumer-build")
set(consumer_vcpkg_installed_dir "${SUPERBANDPP_WORK_DIR}/vcpkg_installed")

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
if(DEFINED SUPERBANDPP_GENERATOR AND NOT "${SUPERBANDPP_GENERATOR}" STREQUAL "")
  list(APPEND configure_cmd -G "${SUPERBANDPP_GENERATOR}")
endif()
if(DEFINED SUPERBANDPP_GENERATOR_PLATFORM AND NOT "${SUPERBANDPP_GENERATOR_PLATFORM}" STREQUAL "")
  list(APPEND configure_cmd -A "${SUPERBANDPP_GENERATOR_PLATFORM}")
endif()
if(DEFINED SUPERBANDPP_GENERATOR_TOOLSET AND NOT "${SUPERBANDPP_GENERATOR_TOOLSET}" STREQUAL "")
  list(APPEND configure_cmd -T "${SUPERBANDPP_GENERATOR_TOOLSET}")
endif()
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
  list(APPEND configure_cmd
    "-DCMAKE_TOOLCHAIN_FILE=${SUPERBANDPP_TOOLCHAIN_FILE}"
    "-DVCPKG_MANIFEST_MODE=ON"
    "-DVCPKG_MANIFEST_DIR=${SUPERBANDPP_CONSUMER_SOURCE_DIR}"
    "-DVCPKG_INSTALLED_DIR=${consumer_vcpkg_installed_dir}"
  )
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

set(exe_suffix "")
if(DEFINED SUPERBANDPP_EXECUTABLE_SUFFIX AND NOT "${SUPERBANDPP_EXECUTABLE_SUFFIX}" STREQUAL "")
  set(exe_suffix "${SUPERBANDPP_EXECUTABLE_SUFFIX}")
elseif(DEFINED CMAKE_EXECUTABLE_SUFFIX AND NOT "${CMAKE_EXECUTABLE_SUFFIX}" STREQUAL "")
  set(exe_suffix "${CMAKE_EXECUTABLE_SUFFIX}")
elseif(WIN32)
  set(exe_suffix ".exe")
endif()

set(consumer_exe_candidates "")
set(generated_path_files "")
if(DEFINED SUPERBANDPP_CONFIG AND NOT "${SUPERBANDPP_CONFIG}" STREQUAL "")
  list(APPEND generated_path_files "${consumer_build_dir}/consumer_exe_${SUPERBANDPP_CONFIG}.txt")
  list(APPEND consumer_exe_candidates
    "${consumer_build_dir}/${SUPERBANDPP_CONFIG}/package_consumer${exe_suffix}"
    "${consumer_build_dir}/package_consumer${exe_suffix}"
  )
else()
  list(APPEND generated_path_files
    "${consumer_build_dir}/consumer_exe_NOCONFIG.txt"
    "${consumer_build_dir}/consumer_exe_Debug.txt"
  )
  list(APPEND consumer_exe_candidates
    "${consumer_build_dir}/package_consumer${exe_suffix}"
    "${consumer_build_dir}/Debug/package_consumer${exe_suffix}"
  )
endif()

set(consumer_exe "")
foreach(path_file IN LISTS generated_path_files)
  if(EXISTS "${path_file}")
    file(READ "${path_file}" generated_exe_path)
    string(STRIP "${generated_exe_path}" generated_exe_path)
    if(NOT "${generated_exe_path}" STREQUAL "" AND EXISTS "${generated_exe_path}" AND NOT IS_DIRECTORY "${generated_exe_path}")
      set(consumer_exe "${generated_exe_path}")
      break()
    endif()
  endif()
endforeach()

if("${consumer_exe}" STREQUAL "")
  foreach(candidate IN LISTS consumer_exe_candidates)
    if(EXISTS "${candidate}" AND NOT IS_DIRECTORY "${candidate}")
      set(consumer_exe "${candidate}")
      break()
    endif()
  endforeach()
endif()

if("${consumer_exe}" STREQUAL "")
  message(FATAL_ERROR "Could not locate built consumer executable. Checked generated files: ${generated_path_files}; fallback candidates: ${consumer_exe_candidates}")
endif()

execute_process(
  COMMAND "${consumer_exe}"
  RESULT_VARIABLE run_result
)
if(NOT run_result EQUAL 0)
  message(FATAL_ERROR "Consumer executable failed (exit code ${run_result})")
endif()
