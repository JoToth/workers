cmake_minimum_required(VERSION 3.25)
option(WORKERS_QUALIFICATION_ONLY "Configure only the independent qualification driver" OFF)
if(WORKERS_QUALIFICATION_ONLY)
  project(WorkersQualification VERSION 1.0.0 LANGUAGES NONE)
  if(NOT CMAKE_BINARY_DIR STREQUAL "${CMAKE_SOURCE_DIR}/build/qualification-driver")
    message(FATAL_ERROR "Use cmake --preset qualification: keep the driver outside disposable gate build trees.")
  endif()
  include(cmake/WorkersQualification.cmake)
  return()
endif()
project(Workers VERSION 1.0.0 LANGUAGES CXX)
# Numeric package version is the release target, not authorization to publish.
# The exact-commit qualification and pre-tag audit remain mandatory.

option(WORKERS_ENABLE_TLS "Build optional Linux OpenSSL TLS 1.3 authentication backend" OFF)
option(WORKERS_ENABLE_PROCESS_RUNTIME "Build optional Linux process runtime" OFF)
option(WORKERS_BUILD_PROCESS_TESTS "Build Catch2 v3 process runtime tests" OFF)
option(WORKERS_BUILD_NATIVE_PROCESS_TESTS "Build standalone process contracts without requiring Catch2 (diagnostic)" OFF)
option(WORKERS_FETCH_CATCH2 "Fetch Catch2 v3 if not installed" ON)
option(WORKERS_ENABLE_MULTINODE "Enable multinode connectors" ON)
option(WORKERS_ENABLE_TCP "Enable TCP connector (requires sockets)" ON)
option(WORKERS_ENABLE_MQTT "Enable MQTT connector (requires libmosquitto 2.x)" OFF)
option(WORKERS_BUILD_EXAMPLES "Build example executables" OFF)
option(WORKERS_BUILD_DOCS "Enable Doxygen documentation targets" OFF)
option(WORKERS_INSTALL_DOCS "Install prebuilt Doxygen HTML documentation" OFF)
option(WORKERS_BUILD_BENCHMARKS "Build long-running benchmark examples" OFF)
option(WORKERS_BUILD_TESTS "Build Catch2 tests" OFF)
option(WORKERS_BUILD_EXECUTION_TESTS "Build standalone unified execution contract tests" OFF)
option(WORKERS_BUILD_CLI "Build the optional workers_cli executable" OFF)
option(WORKERS_FETCH_ARGTREE "Fetch argtree automatically when building the CLI" ON)
option(WORKERS_FETCH_CPPDEPS "Fetch cppdeps automatically when source dependencies are needed" ON)
set(WORKERS_CPPDEPS_TAG "v1.0" CACHE STRING "cppdeps git tag used to bootstrap optional source dependencies")
option(WORKERS_BUILD_STRESS "Build stress/soak test executable (not run by default)" OFF)
option(WORKERS_ENABLE_STRESS_TESTS "Enable probabilistic stress tests" OFF)
option(WORKERS_ENABLE_HEAVY_MATH_TESTS "Enable heavy math system tests (pi/e)" OFF)
option(WORKERS_ENABLE_BOOST_MP "Enable Boost.Multiprecision for high-precision refs (header-only)" OFF)
option(WORKERS_ENABLE_COVERAGE "Enable coverage reporting (GCC/Clang)" OFF)

if (WORKERS_ENABLE_MQTT AND NOT WORKERS_ENABLE_MULTINODE)
  message(FATAL_ERROR "WORKERS_ENABLE_MQTT requires WORKERS_ENABLE_MULTINODE")
endif()
if (WORKERS_ENABLE_MQTT)
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(Mosquitto REQUIRED IMPORTED_TARGET libmosquitto>=2.0)
endif()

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
  src/runtime/domain_tree.cpp
  src/runtime/message_admission.cpp
  src/runtime/multinode_message_admission.cpp
  src/runtime/supervisor.cpp
  src/runtime/execution_bindings.cpp
  src/runtime/backend_lifecycle.cpp
  src/execution/runtime.cpp
  src/execution/public_api.cpp
  src/execution/cgroup_handle.cpp
)
add_library(Workers::Workers ALIAS Workers)
# Prefer an exact installed package; otherwise resolve source dependencies centrally.
find_package(SyError 1.0 EXACT CONFIG QUIET)
set(_workers_syerror_from_source FALSE)
if (NOT TARGET SyError::SyError)
  set(_workers_syerror_from_source TRUE)
endif()
if (NOT TARGET SyError::SyError OR
    (WORKERS_BUILD_CLI AND WORKERS_FETCH_ARGTREE AND NOT TARGET argtree::argtree))
  if (WORKERS_FETCH_CPPDEPS)
    include(FetchContent)
    FetchContent_Declare(cppdeps
      GIT_REPOSITORY https://github.com/JoToth/cppdeps.git
      GIT_TAG ${WORKERS_CPPDEPS_TAG})
    FetchContent_MakeAvailable(cppdeps)
    include("${cppdeps_SOURCE_DIR}/cmake/CppDeps.cmake")
  elseif (EXISTS "${PROJECT_SOURCE_DIR}/cmake/CppDeps.cmake")
    include("${PROJECT_SOURCE_DIR}/cmake/CppDeps.cmake")
  else()
    message(FATAL_ERROR "Source dependencies require cppdeps or an installed SyError 1.0 package.")
  endif()
  include("${PROJECT_SOURCE_DIR}/deps.cmake")
  cppdeps_install_all(WRITE_LOCKFILE)
endif()
# SyError is header-only. Its standalone project owns its package metadata;
# add_subdirectory alone does not install that metadata. Install the genuine
# dependency package alongside Workers only when Workers fetched its source.
if (_workers_syerror_from_source)
  include(GNUInstallDirs)
  foreach(_dir CMAKE_INSTALL_LIBDIR CMAKE_INSTALL_INCLUDEDIR CMAKE_INSTALL_DATADIR)
    if (IS_ABSOLUTE "${${_dir}}")
      message(FATAL_ERROR "Fetched SyError packaging requires relative ${_dir}")
    endif()
  endforeach()
  get_target_property(_syerror_source SyError::SyError SOURCE_DIR)
  if (NOT EXISTS "${_syerror_source}/CMakeLists.txt")
    message(FATAL_ERROR "Cannot locate the fetched SyError standalone project")
  endif()
  set(_syerror_package_build "${CMAKE_CURRENT_BINARY_DIR}/syerror-package")
  set(_syerror_package_stage "${CMAKE_CURRENT_BINARY_DIR}/syerror-package-stage")
  file(REMOVE_RECURSE "${_syerror_package_stage}")
  execute_process(COMMAND "${CMAKE_COMMAND}" -S "${_syerror_source}" -B "${_syerror_package_build}"
    -G "${CMAKE_GENERATOR}" -DBUILD_TESTING=OFF
    "-DCMAKE_CXX_COMPILER=${CMAKE_CXX_COMPILER}"
    "-DCMAKE_INSTALL_PREFIX=${_syerror_package_stage}"
    "-DCMAKE_INSTALL_LIBDIR=${CMAKE_INSTALL_LIBDIR}"
    "-DCMAKE_INSTALL_INCLUDEDIR=${CMAKE_INSTALL_INCLUDEDIR}"
    "-DCMAKE_INSTALL_DATADIR=${CMAKE_INSTALL_DATADIR}"
    COMMAND_ERROR_IS_FATAL ANY)
  execute_process(COMMAND "${CMAKE_COMMAND}" -E env --unset=DESTDIR "${CMAKE_COMMAND}" --install "${_syerror_package_build}"
    COMMAND_ERROR_IS_FATAL ANY)
  install(DIRECTORY "${_syerror_package_stage}/" DESTINATION .)
endif()
target_link_libraries(Workers PUBLIC SyError::SyError)
# Linux ELF ABI epoch 1; retain the unversioned development linker name.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  set_target_properties(Workers PROPERTIES VERSION ${PROJECT_VERSION} SOVERSION 1)
endif()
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
    WORKERS_ENABLE_TLS=$<BOOL:${WORKERS_ENABLE_TLS}>
    WORKERS_ENABLE_PROCESS_RUNTIME=$<BOOL:${WORKERS_ENABLE_PROCESS_RUNTIME}>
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
    target_link_libraries(Workers PRIVATE PkgConfig::Mosquitto)
  else()
    target_sources(Workers PRIVATE src/multinode/mqtt_stub.cpp)
  endif()
else()
  target_sources(Workers PRIVATE src/multinode/multinode_stub.cpp)
endif()


if (WORKERS_ENABLE_TLS)
  if (NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
    message(FATAL_ERROR "The experimental authenticated TLS channel supports Linux only")
  endif()
  find_package(OpenSSL 3.0 REQUIRED COMPONENTS SSL Crypto)
  target_sources(Workers PRIVATE src/runtime/tls_authenticated_channel.cpp)
  target_link_libraries(Workers PRIVATE OpenSSL::SSL OpenSSL::Crypto)
endif()

if (WORKERS_ENABLE_PROCESS_RUNTIME)
  if (NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
    message(FATAL_ERROR "Workers process runtime v0.4.0 supports Linux only")
  endif()
  # Fail closed: without closefrom file actions, an unrelated parent FD with
  # FD_CLOEXEC disabled would leak into the spawned worker.
  include(CheckCXXSymbolExists)
  check_cxx_symbol_exists(posix_spawn_file_actions_addclosefrom_np "spawn.h" WORKERS_HAVE_SPAWN_CLOSEFROM)
  if (NOT WORKERS_HAVE_SPAWN_CLOSEFROM)
    message(FATAL_ERROR "Process runtime requires posix_spawn_file_actions_addclosefrom_np for deny-by-default descriptor inheritance")
  endif()
  add_library(workers_process STATIC
    src/process/process_worker.cpp
    src/process/body_cgroup.cpp
    src/process/process_pool.cpp
    src/process/protocol.cpp
    src/process/policy_launch.cpp
  )
  add_library(Workers::process ALIAS workers_process)
  add_library(Workers::workers_process ALIAS workers_process)
  target_compile_features(workers_process PUBLIC cxx_std_20)
  set_target_properties(workers_process PROPERTIES POSITION_INDEPENDENT_CODE ON)
  target_include_directories(workers_process PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
  )
  workers_set_target_output(workers_process lib)
  add_executable(workers_policy_launcher src/process/policy_launcher.cpp)
  target_compile_features(workers_policy_launcher PRIVATE cxx_std_20)
  target_link_libraries(workers_policy_launcher PRIVATE workers_process)
  set_target_properties(workers_policy_launcher PROPERTIES EXPORT_NAME policy_launcher)
  add_executable(Workers::policy_launcher ALIAS workers_policy_launcher)
  workers_set_target_output(workers_policy_launcher bin)
  install(TARGETS workers_policy_launcher EXPORT WorkersTargets RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
  # Internal same-build isolation helper, colocated with the DSO.
  set(_isolation_launcher_name "workers_isolation_launcher-${PROJECT_VERSION}")
  add_executable(workers_isolation_launcher src/runtime/isolation_launcher.cpp)
  target_compile_features(workers_isolation_launcher PRIVATE cxx_std_20)
  target_include_directories(workers_isolation_launcher PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
  target_link_libraries(workers_isolation_launcher PRIVATE SyError::SyError)
  set_target_properties(workers_isolation_launcher PROPERTIES OUTPUT_NAME "${_isolation_launcher_name}")
  workers_set_target_output(workers_isolation_launcher lib)
  add_dependencies(Workers workers_isolation_launcher)
  target_compile_definitions(Workers PRIVATE WORKERS_ISOLATION_LAUNCHER_NAME="${_isolation_launcher_name}")
  target_link_libraries(Workers PRIVATE ${CMAKE_DL_LIBS})
  install(TARGETS workers_isolation_launcher RUNTIME DESTINATION ${CMAKE_INSTALL_LIBDIR})
  target_sources(Workers PRIVATE
    src/runtime/real_backend_integration.cpp
    src/runtime/linux_isolation.cpp
    src/runtime/native_cgroup_bootstrap.cpp
    src/runtime/native_cgroup_owner_launch.cpp
    src/runtime/native_cgroup_owner_socket.cpp
    src/runtime/native_cgroup_owner_server.cpp
    src/runtime/process_pool_supervisor.cpp
    src/runtime/process_pool_admission.cpp
    src/runtime/process_pool_domain_lifecycle.cpp
    src/runtime/process_message_admission.cpp)
  target_link_libraries(Workers PRIVATE workers_process)
  install(TARGETS workers_process EXPORT WorkersTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
  )
endif()


# Tests share one Catch2 v3 dependency, separate from the public SyError dependency.
if (WORKERS_BUILD_TESTS OR WORKERS_BUILD_PROCESS_TESTS OR WORKERS_BUILD_STRESS)
  find_package(Catch2 3 QUIET CONFIG)
  if (NOT Catch2_FOUND)
    if (NOT WORKERS_FETCH_CATCH2)
      message(FATAL_ERROR "Catch2 v3 not found. Install it or set WORKERS_FETCH_CATCH2=ON")
    endif()
    include(FetchContent)
    FetchContent_Declare(Catch2
      GIT_REPOSITORY https://github.com/catchorg/Catch2.git
      GIT_TAG v3.7.1
      GIT_SHALLOW TRUE
    )
    FetchContent_MakeAvailable(Catch2)
  endif()
endif()

# Native release test drivers are build-only tools, not installed artifacts.
if (CMAKE_SYSTEM_NAME STREQUAL "Linux" AND (WORKERS_BUILD_TESTS OR WORKERS_BUILD_PROCESS_TESTS OR WORKERS_BUILD_NATIVE_PROCESS_TESTS))
  set(WORKERS_QUALIFICATION_XML ${WORKERS_BUILD_TESTS})
  add_subdirectory(tests/qualification)
endif()

if (WORKERS_BUILD_PROCESS_TESTS OR WORKERS_BUILD_NATIVE_PROCESS_TESTS)
  if (NOT WORKERS_ENABLE_PROCESS_RUNTIME)
    message(FATAL_ERROR "Process test builds require WORKERS_ENABLE_PROCESS_RUNTIME=ON")
  endif()
  enable_testing()
  add_subdirectory(tests/process)
endif()

if (WORKERS_BUILD_EXAMPLES OR WORKERS_BUILD_BENCHMARKS)
  add_subdirectory(examples)
endif()

if (WORKERS_BUILD_CLI)
  add_subdirectory(tools)
endif()

if (WORKERS_BUILD_EXECUTION_TESTS OR WORKERS_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests/execution)
endif()

if (WORKERS_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()

# Register the opt-in example after the selected test configuration enables CTest.
if (TARGET workers_example_process_group_message_queue AND
    (WORKERS_BUILD_EXECUTION_TESTS OR WORKERS_BUILD_TESTS OR WORKERS_BUILD_PROCESS_TESTS OR WORKERS_BUILD_NATIVE_PROCESS_TESTS))
  add_test(NAME workers_example_process_group_message_queue COMMAND workers_example_process_group_message_queue)
  set_tests_properties(workers_example_process_group_message_queue PROPERTIES TIMEOUT 30 LABELS "example;message-queue")
endif()

if (WORKERS_ENABLE_COVERAGE AND CMAKE_SYSTEM_NAME STREQUAL "Linux" AND WORKERS_ENABLE_PROCESS_RUNTIME)
  target_compile_definitions(Workers PRIVATE WORKERS_ISOLATION_COVERAGE_PROBES=1)
endif()

if (WORKERS_ENABLE_COVERAGE AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  message(STATUS "Workers: coverage instrumentation enabled")

  foreach(tgt Workers workers_isolation_launcher workers_tests)
    if (TARGET ${tgt})
      target_compile_options(${tgt} PRIVATE -O0 -g --coverage -fprofile-arcs -ftest-coverage)
      target_link_options(${tgt} PRIVATE --coverage)
      if (tgt STREQUAL "Workers" OR tgt STREQUAL "workers_isolation_launcher")
        string(REGEX MATCHALL "[^/]+" _workers_gcov_path_components "${CMAKE_BINARY_DIR}")
        list(LENGTH _workers_gcov_path_components _workers_gcov_prefix_strip)
        # Generate a quoted C++ string-literal header instead of passing
        # escaped quotation marks through CMake, the generator and the shell.
        # The previous -D options lost their quotes under Makefiles and made
        # an absolute path appear as C++ identifier/expression tokens.
        configure_file(
          "${CMAKE_CURRENT_SOURCE_DIR}/cmake/workers_gcov_child_config.hpp.in"
          "${CMAKE_CURRENT_BINARY_DIR}/generated/workers_gcov_child_config.hpp"
          @ONLY)
        target_include_directories(${tgt} PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
        target_compile_definitions(${tgt} PRIVATE WORKERS_GCOV_CHILD_FLUSH=1)
      endif()
    endif()
  endforeach()

  # gcov output is generated by tests/qualification/coverage.sh after running CTest.
  # Keep the coverage build preset independent of third-party report generators.
  # Discover process test executables from CMake, not a second manual list.
  # New process contracts must automatically inherit the coverage flags.
  set(_workers_coverage_process_tests)
  if (WORKERS_BUILD_PROCESS_TESTS OR WORKERS_BUILD_NATIVE_PROCESS_TESTS)
    get_property(_workers_process_targets DIRECTORY tests/process PROPERTY BUILDSYSTEM_TARGETS)
    foreach(tgt IN LISTS _workers_process_targets)
      get_target_property(_workers_process_type ${tgt} TYPE)
      if (_workers_process_type STREQUAL "EXECUTABLE")
        list(APPEND _workers_coverage_process_tests ${tgt})
      endif()
    endforeach()
  endif()
  # Unified execution tests instantiate public template code and may compile
  # independent production fault fixtures. Include all their executable targets
  # rather than silently dropping the newer header-only API paths.
  set(_workers_coverage_execution_tests)
  if (WORKERS_BUILD_EXECUTION_TESTS OR WORKERS_BUILD_TESTS)
    get_property(_workers_execution_targets DIRECTORY tests/execution PROPERTY BUILDSYSTEM_TARGETS)
    foreach(tgt IN LISTS _workers_execution_targets)
      get_target_property(_workers_execution_type ${tgt} TYPE)
      if (_workers_execution_type STREQUAL "EXECUTABLE")
        list(APPEND _workers_coverage_execution_tests ${tgt})
      endif()
    endforeach()
  endif()
  # A static archive cannot link its own gcov runtime. Propagate the required
  # link option to every consumer, including targets outside tests/process.
  # This is scoped to the coverage configuration; Release exports are unchanged.
  if (TARGET workers_process)
    target_link_options(workers_process INTERFACE --coverage)
  endif()
  if(TARGET workers_policy_launcher)
    target_compile_definitions(workers_policy_launcher PRIVATE WORKERS_POLICY_LAUNCHER_COVERAGE=1)
  endif()
  foreach(tgt workers_process workers_policy_launcher ${_workers_coverage_process_tests} ${_workers_coverage_execution_tests} workers_coverage_contract_tests workers_tcp_syscall_fault_tests workers_security_config_echo_child workers_security_config_contract)
    if (TARGET ${tgt})
      target_compile_options(${tgt} PRIVATE -O0 -g --coverage -fprofile-arcs -ftest-coverage)
      target_link_options(${tgt} PRIVATE --coverage)
    endif()
  endforeach()

endif()

include(GNUInstallDirs)
install(TARGETS Workers
  EXPORT WorkersTargets
  RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
  LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
  ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
)

install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
  PATTERN "process" EXCLUDE
  PATTERN "native_cgroup_bootstrap.hpp" EXCLUDE
  PATTERN "native_cgroup_owner_launch.hpp" EXCLUDE
  PATTERN "native_cgroup_owner_socket.hpp" EXCLUDE
  PATTERN "native_cgroup_owner_server.hpp" EXCLUDE
  PATTERN "linux_isolation.hpp" EXCLUDE
  PATTERN "process_pool_supervisor.hpp" EXCLUDE
  PATTERN "process_pool_admission.hpp" EXCLUDE
  PATTERN "process_pool_domain_lifecycle.hpp" EXCLUDE
  PATTERN "tls_authenticated_channel.hpp" EXCLUDE
  PATTERN "process_message_admission.hpp" EXCLUDE
)
if (WORKERS_ENABLE_PROCESS_RUNTIME)
  install(DIRECTORY include/Workers/process/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/Workers/process)
  install(FILES
    include/Workers/runtime/linux_isolation.hpp
    include/Workers/runtime/native_cgroup_bootstrap.hpp
    include/Workers/runtime/native_cgroup_owner_launch.hpp
    include/Workers/runtime/native_cgroup_owner_socket.hpp
    include/Workers/runtime/native_cgroup_owner_server.hpp
    include/Workers/runtime/process_pool_supervisor.hpp
    include/Workers/runtime/process_pool_admission.hpp
    include/Workers/runtime/process_pool_domain_lifecycle.hpp
    include/Workers/runtime/process_message_admission.hpp
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/Workers/runtime)
endif()

if (WORKERS_ENABLE_TLS)
  install(FILES include/Workers/runtime/tls_authenticated_channel.hpp
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/Workers/runtime)
endif()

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

install(FILES LICENSE VERSION
  DESTINATION ${CMAKE_INSTALL_DATADIR}/Workers
)

# Standalone native documentation verification. This target never builds Workers.
add_executable(workers_docs_check EXCLUDE_FROM_ALL tools/docs_check.cpp)
target_compile_features(workers_docs_check PRIVATE cxx_std_20)
add_custom_target(docs-static-check
  COMMAND $<TARGET_FILE:workers_docs_check> "${PROJECT_SOURCE_DIR}"
  DEPENDS workers_docs_check
  VERBATIM)

if(WORKERS_INSTALL_DOCS AND NOT WORKERS_BUILD_DOCS)
  message(FATAL_ERROR "WORKERS_INSTALL_DOCS requires WORKERS_BUILD_DOCS=ON")
endif()
if(WORKERS_BUILD_DOCS)
  find_package(Doxygen REQUIRED)
  set(WORKERS_DOCS_STAGE "${WORKERS_DOCS_ROOT}/source-stage")
  set(WORKERS_DOXYGEN_INPUT "\"${PROJECT_SOURCE_DIR}/include/Workers\" \"${WORKERS_DOCS_STAGE}/headers/doxygen_groups.hpp\"")
  file(STRINGS "${PROJECT_SOURCE_DIR}/docs/current-pages.txt" _workers_doc_pages)
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${PROJECT_SOURCE_DIR}/docs/current-pages.txt")
  foreach(_page IN LISTS _workers_doc_pages)
    string(APPEND WORKERS_DOXYGEN_INPUT " \"${WORKERS_DOCS_STAGE}/pages/${_page}\"")
  endforeach()
  set(WORKERS_DOXYGEN_MAINPAGE "${WORKERS_DOCS_STAGE}/pages/docs/index.md")
  set(WORKERS_DOXYGEN_OUTPUT_DIRECTORY "${WORKERS_DOCS_ROOT}")
  set(WORKERS_DOXYGEN_CONFIG "${CMAKE_CURRENT_BINARY_DIR}/Doxyfile")
  configure_file("${PROJECT_SOURCE_DIR}/Doxyfile" "${WORKERS_DOXYGEN_CONFIG}" @ONLY)
  add_custom_target(docs
    COMMAND ${CMAKE_COMMAND} -E make_directory "${WORKERS_DOCS_ROOT}"
    COMMAND ${CMAKE_COMMAND} -E rm -rf "${WORKERS_DOCS_ROOT}/html" "${WORKERS_DOCS_STAGE}"
    COMMAND $<TARGET_FILE:workers_docs_check> --stage "${PROJECT_SOURCE_DIR}" "${WORKERS_DOCS_STAGE}"
    COMMAND ${CMAKE_COMMAND} -E rm -f "${WORKERS_DOCS_ROOT}/warnings.log"
    COMMAND ${CMAKE_COMMAND} -E touch "${WORKERS_DOCS_ROOT}/warnings.log"
    COMMAND "${DOXYGEN_EXECUTABLE}" "${WORKERS_DOXYGEN_CONFIG}"
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${WORKERS_DOCS_STAGE}/assets" "${WORKERS_DOCS_ROOT}/html"
    DEPENDS workers_docs_check
    WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
    COMMENT "Generating Doxygen documentation"
    VERBATIM USES_TERMINAL)
  add_custom_target(docs_doxygen DEPENDS docs) # compatibility alias
  add_custom_target(docs-check
    COMMAND ${CMAKE_COMMAND} "-DDOCS_ROOT=${WORKERS_DOCS_ROOT}" -P "${PROJECT_SOURCE_DIR}/cmake/CheckRenderedDocs.cmake"
    COMMAND $<TARGET_FILE:workers_docs_check> --check-rendered "${WORKERS_DOCS_STAGE}" "${WORKERS_DOCS_ROOT}/html"
    DEPENDS docs docs-static-check
    VERBATIM)
  if(WORKERS_INSTALL_DOCS)
    install(DIRECTORY "${WORKERS_DOCS_ROOT}/html" DESTINATION "${CMAKE_INSTALL_DATADIR}/Workers/docs" COMPONENT Documentation)
  endif()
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
