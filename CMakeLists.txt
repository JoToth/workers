cmake_minimum_required(VERSION 3.25)
project(Workers VERSION 0.1.0 LANGUAGES CXX)

option(WORKERS_ENABLE_MULTINODE "Enable multinode connectors" ON)
option(WORKERS_ENABLE_TCP "Enable TCP connector (requires sockets)" ON)
option(WORKERS_ENABLE_MQTT "Enable MQTT connector (requires external MQTT backend)" OFF)
option(WORKERS_BUILD_EXAMPLES "Build example executables" OFF)
option(WORKERS_BUILD_BENCHMARKS "Build long-running benchmark examples" OFF)
option(WORKERS_BUILD_TESTS "Build tests (CppTest shim)" OFF)
option(WORKERS_BUILD_CLI "Build the optional workers_cli executable" OFF)
option(WORKERS_FETCH_ARGTREE "Fetch argtree automatically when building the CLI" OFF)
option(WORKERS_FETCH_CPPDEPS "Fetch cppdeps automatically when WORKERS_FETCH_ARGTREE=ON" ON)
set(WORKERS_CPPDEPS_TAG "v1.0" CACHE STRING "cppdeps git tag used to bootstrap optional source dependencies")
option(WORKERS_BUILD_STRESS "Build stress/soak test executable (not run by default)" OFF)
option(WORKERS_ENABLE_STRESS_TESTS "Enable probabilistic stress tests" OFF)
option(WORKERS_ENABLE_HEAVY_MATH_TESTS "Enable heavy math system tests (pi/e)" OFF)
option(WORKERS_ENABLE_BOOST_MP "Enable Boost.Multiprecision for high-precision refs (header-only)" OFF)
option(WORKERS_ENABLE_COVERAGE "Enable coverage reporting (GCC/Clang)" OFF)

if (WORKERS_ENABLE_COVERAGE)
  set(WORKERS_BUILD_TESTS ON CACHE BOOL "Build tests" FORCE)
endif()

# Keep all generated artifacts inside the build tree.
set(WORKERS_OUTPUT_ROOT "${CMAKE_BINARY_DIR}/out")
set(WORKERS_DOCS_ROOT "${CMAKE_BINARY_DIR}/docs")
set(WORKERS_COVERAGE_ROOT "${CMAKE_BINARY_DIR}/coverage")

set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${WORKERS_OUTPUT_ROOT}/bin")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${WORKERS_OUTPUT_ROOT}/lib")
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${WORKERS_OUTPUT_ROOT}/lib")

foreach(cfg Debug Release RelWithDebInfo MinSizeRel)
  string(TOUPPER "${cfg}" cfg_upper)
  set(CMAKE_RUNTIME_OUTPUT_DIRECTORY_${cfg_upper} "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}")
  set(CMAKE_LIBRARY_OUTPUT_DIRECTORY_${cfg_upper} "${CMAKE_LIBRARY_OUTPUT_DIRECTORY}")
  set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY_${cfg_upper} "${CMAKE_ARCHIVE_OUTPUT_DIRECTORY}")
endforeach()

function(workers_set_target_output target category)
  set(base_dir "${WORKERS_OUTPUT_ROOT}/${category}")
  set_target_properties(${target} PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${base_dir}"
    LIBRARY_OUTPUT_DIRECTORY "${base_dir}"
    ARCHIVE_OUTPUT_DIRECTORY "${base_dir}"
  )

  foreach(cfg Debug Release RelWithDebInfo MinSizeRel)
    string(TOUPPER "${cfg}" cfg_upper)
    set_target_properties(${target} PROPERTIES
      RUNTIME_OUTPUT_DIRECTORY_${cfg_upper} "${base_dir}"
      LIBRARY_OUTPUT_DIRECTORY_${cfg_upper} "${base_dir}"
      ARCHIVE_OUTPUT_DIRECTORY_${cfg_upper} "${base_dir}"
    )
  endforeach()
endfunction()

# Extend the native clean target with generated build-tree outputs.
set_property(DIRECTORY APPEND PROPERTY ADDITIONAL_CLEAN_FILES
  "${WORKERS_OUTPUT_ROOT}"
  "${WORKERS_DOCS_ROOT}"
  "${WORKERS_COVERAGE_ROOT}"
)

add_library(Workers SHARED
  src/worker/affinity.cpp
  src/worker/thread_pool.cpp
  src/multinode/registry.cpp
)
workers_set_target_output(Workers lib)

target_include_directories(Workers
  PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)

target_compile_features(Workers PUBLIC cxx_std_20)

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

target_compile_definitions(Workers
  PRIVATE WORKERS_BUILD_DLL=1
  PUBLIC
    WORKERS_ENABLE_MULTINODE=$<BOOL:${WORKERS_ENABLE_MULTINODE}>
    WORKERS_ENABLE_TCP=$<BOOL:${WORKERS_ENABLE_TCP}>
    WORKERS_ENABLE_MQTT=$<BOOL:${WORKERS_ENABLE_MQTT}>
)

if (NOT DEFINED THREADS_PER_CPU_CORE)
  set(THREADS_PER_CPU_CORE 1)
endif()

target_compile_definitions(Workers PUBLIC THREADS_PER_CPU_CORE=${THREADS_PER_CPU_CORE})

if (WIN32)
  target_compile_definitions(Workers PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
  target_link_libraries(Workers PRIVATE ws2_32)
endif()

function(workers_copy_runtime_deps exe_target)
  if (WIN32)
    add_custom_command(TARGET ${exe_target} POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E copy_if_different
              $<TARGET_FILE:Workers>
              $<TARGET_FILE_DIR:${exe_target}>
      COMMENT "Copy Workers DLL next to ${exe_target}"
    )
  endif()
endfunction()

if (WORKERS_ENABLE_MULTINODE)
  target_sources(Workers PRIVATE src/multinode/connectors_common.cpp src/multinode/inproc_connector.cpp)

  if (WORKERS_ENABLE_TCP)
    target_sources(Workers PRIVATE src/multinode/tcp_connector.cpp)
  else()
    target_sources(Workers PRIVATE src/multinode/tcp_stub.cpp)
  endif()

  if (WORKERS_ENABLE_MQTT)
    target_sources(Workers PRIVATE src/multinode/mqtt_connector.cpp)
  else()
    target_sources(Workers PRIVATE src/multinode/mqtt_stub.cpp)
  endif()
else()
  target_sources(Workers PRIVATE src/multinode/multinode_stub.cpp)
endif()


if (WORKERS_BUILD_EXAMPLES OR WORKERS_BUILD_BENCHMARKS)
  add_subdirectory(examples)
endif()

if (WORKERS_BUILD_CLI)
  add_subdirectory(tools)
endif()

if (WORKERS_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()

if (WORKERS_ENABLE_COVERAGE AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  message(STATUS "Workers: coverage instrumentation enabled")

  foreach(tgt Workers workers_tests)
    if (TARGET ${tgt})
      target_compile_options(${tgt} PRIVATE -O0 -g --coverage -fprofile-arcs -ftest-coverage)
      target_link_options(${tgt} PRIVATE --coverage)
    endif()
  endforeach()

  find_program(LCOV_EXEC lcov)
  find_program(GENHTML_EXEC genhtml)

  if (LCOV_EXEC AND GENHTML_EXEC)
    add_custom_target(coverage
      DEPENDS workers_tests
      COMMENT "Generating coverage report (library only)"
      WORKING_DIRECTORY ${CMAKE_BINARY_DIR}

      COMMAND ${CMAKE_COMMAND} -E make_directory coverage
      COMMAND ${CMAKE_COMMAND} -E rm -f
              coverage/coverage.info
              coverage/coverage_lib_only.info

      COMMAND ${LCOV_EXEC} --directory .
              --zerocounters
              --rc lcov_branch_coverage=1

      COMMAND ${CMAKE_COMMAND} -E env
              WORKERS_TEST_WATCHDOG_MS=120000
              WORKERS_RUN_HEAVY_MATH_TESTS=0
              ${CMAKE_CTEST_COMMAND} --output-on-failure

      COMMAND ${LCOV_EXEC} --capture
              --directory .
              --output-file coverage/coverage.info
              --rc lcov_branch_coverage=1

      COMMAND ${LCOV_EXEC} --extract coverage/coverage.info
              "*/src/*"
              "*\\src\\*"
              "*/include/Workers/*"
              "*\\include\\Workers\\*"
              --output-file coverage/coverage_lib_only.info
              --rc lcov_branch_coverage=1

      COMMAND ${LCOV_EXEC} --remove coverage/coverage_lib_only.info
              "*/tests/*"
              "*\\tests\\*"
              "*/third_party/*"
              "*\\third_party\\*"
              "*/examples/*"
              "*\\examples\\*"
              "*/build/*"
              "*\\build\\*"
              --output-file coverage/coverage_lib_only.info
              --rc lcov_branch_coverage=1

      COMMAND ${LCOV_EXEC} --list coverage/coverage_lib_only.info

      COMMAND ${GENHTML_EXEC} coverage/coverage_lib_only.info
              --output-directory coverage/html
              --legend
              --branch-coverage
    )
  else()
    message(WARNING "Workers: lcov/genhtml not found; coverage target will be unavailable")
  endif()
endif()

include(GNUInstallDirs)
install(TARGETS Workers
  EXPORT WorkersTargets
  RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
  LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
  ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
)

install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})

install(EXPORT WorkersTargets
  FILE WorkersTargets.cmake
  NAMESPACE Workers::
  DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/Workers
)

configure_package_config_file(
  ${CMAKE_CURRENT_SOURCE_DIR}/cmake/WorkersConfig.cmake.in
  ${CMAKE_CURRENT_BINARY_DIR}/WorkersConfig.cmake
  INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/Workers
)

write_basic_package_version_file(
  ${CMAKE_CURRENT_BINARY_DIR}/WorkersConfigVersion.cmake
  VERSION ${PROJECT_VERSION}
  COMPATIBILITY SameMajorVersion
)

install(FILES
  ${CMAKE_CURRENT_BINARY_DIR}/WorkersConfig.cmake
  ${CMAKE_CURRENT_BINARY_DIR}/WorkersConfigVersion.cmake
  DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/Workers
)

find_package(Doxygen QUIET)
if (DOXYGEN_FOUND)
  set(WORKERS_DOXYGEN_INPUT "${PROJECT_SOURCE_DIR}/include/Workers ${PROJECT_SOURCE_DIR}/docs")
  set(WORKERS_DOXYGEN_MAINPAGE "${PROJECT_SOURCE_DIR}/docs/index.md")
  set(WORKERS_DOXYGEN_OUTPUT_DIRECTORY "${WORKERS_DOCS_ROOT}/doxygen")
  set(WORKERS_DOXYGEN_CONFIG "${CMAKE_CURRENT_BINARY_DIR}/Doxyfile")
  configure_file(${PROJECT_SOURCE_DIR}/Doxyfile ${WORKERS_DOXYGEN_CONFIG} @ONLY)

  add_custom_target(docs_doxygen
    COMMAND ${CMAKE_COMMAND} -E make_directory ${WORKERS_DOCS_ROOT}
    COMMAND ${DOXYGEN_EXECUTABLE} ${WORKERS_DOXYGEN_CONFIG}
    WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
    COMMENT "Generating Doxygen documentation"
    USES_TERMINAL
  )
endif()

# Deep-clean helper for stray generated files that may have leaked into the source tree.
set(WORKERS_CLEAN_ALL_SCRIPT "${CMAKE_CURRENT_BINARY_DIR}/cmake/workers-clean-all.cmake")
set(WORKERS_CLEAN_ALL_SCRIPT_CONTENT [=[
set(paths_to_remove
  "@CMAKE_BINARY_DIR@/out"
  "@CMAKE_BINARY_DIR@/docs"
  "@CMAKE_BINARY_DIR@/coverage"
)

file(GLOB_RECURSE source_generated_files
  "@PROJECT_SOURCE_DIR@/*.gcda"
  "@PROJECT_SOURCE_DIR@/*.gcno"
  "@PROJECT_SOURCE_DIR@/*.gcov"
  "@PROJECT_SOURCE_DIR@/*.info"
  "@PROJECT_SOURCE_DIR@/*.lcov"
  "@PROJECT_SOURCE_DIR@/*.gcov.html"
  "@PROJECT_SOURCE_DIR@/*.func.html"
  "@PROJECT_SOURCE_DIR@/*.func-sort-*.html"
  "@PROJECT_SOURCE_DIR@/include/**/index.html"
  "@PROJECT_SOURCE_DIR@/include/**/index-sort-*.html"
  "@PROJECT_SOURCE_DIR@/src/**/index.html"
  "@PROJECT_SOURCE_DIR@/src/**/index-sort-*.html"
)
list(APPEND paths_to_remove ${source_generated_files})
list(REMOVE_DUPLICATES paths_to_remove)

foreach(path IN LISTS paths_to_remove)
  if (EXISTS "${path}")
    message(STATUS "Removing ${path}")
    if (IS_DIRECTORY "${path}")
      file(REMOVE_RECURSE "${path}")
    else()
      file(REMOVE "${path}")
    endif()
  endif()
endforeach()
]=])
string(CONFIGURE "${WORKERS_CLEAN_ALL_SCRIPT_CONTENT}" WORKERS_CLEAN_ALL_SCRIPT_CONTENT @ONLY)
file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/cmake")
file(WRITE "${WORKERS_CLEAN_ALL_SCRIPT}" "${WORKERS_CLEAN_ALL_SCRIPT_CONTENT}")

add_custom_target(clean-all
  COMMAND ${CMAKE_COMMAND} --build ${CMAKE_BINARY_DIR} --target clean
  COMMAND ${CMAKE_COMMAND} -P ${WORKERS_CLEAN_ALL_SCRIPT}
  COMMENT "Running native clean and removing generated docs, coverage, and leaked source artifacts"
)

# Backward-compatible alias.
add_custom_target(workers_cleanup
  COMMAND ${CMAKE_COMMAND} --build ${CMAKE_BINARY_DIR} --target clean-all
  COMMENT "Alias for clean-all"
)
