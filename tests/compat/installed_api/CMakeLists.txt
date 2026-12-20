cmake_minimum_required(VERSION 3.25)
project(WorkersInstalledApiContract LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
find_package(Workers CONFIG REQUIRED)
enable_testing()
if(NOT DEFINED EXPECT_PROCESS OR NOT DEFINED EXPECT_TLS)
  message(FATAL_ERROR "Set EXPECT_PROCESS and EXPECT_TLS to ON or OFF")
endif()
get_target_property(headers_root Workers::Workers INTERFACE_INCLUDE_DIRECTORIES)
# The package exposes a single installed include root; never add source-tree headers.
set(core_headers Workers.hpp cgroup.hpp scheduling.hpp timeout.hpp execution/components.hpp execution/request.hpp execution/runtime.hpp execution/types.hpp config.hpp doxygen_groups.hpp export.hpp
  multinode/connector.hpp multinode/connectors.hpp multinode/factory.hpp
  multinode/options.hpp multinode/registry.hpp queue/message.hpp queue/mpmc_queue.hpp
  runtime/backend_lifecycle.hpp runtime/domain_capabilities.hpp runtime/domain_resources.hpp
  runtime/domain_tree.hpp runtime/execution_bindings.hpp runtime/message_admission.hpp
  runtime/multinode_message_admission.hpp runtime/real_backend_integration.hpp runtime/supervisor.hpp
  worker/affinity.hpp worker/thread_pool.hpp)
set(process_headers process/policy_process_worker.hpp process/cooperative_process_worker.hpp process/process_pool.hpp process/process_worker.hpp process/configured_process_worker.hpp
  runtime/linux_isolation.hpp runtime/native_cgroup_bootstrap.hpp
  runtime/native_cgroup_owner_launch.hpp runtime/native_cgroup_owner_socket.hpp runtime/native_cgroup_owner_server.hpp runtime/process_message_admission.hpp
  runtime/process_pool_admission.hpp runtime/process_pool_domain_lifecycle.hpp
  runtime/process_pool_supervisor.hpp)
set(tls_headers runtime/tls_authenticated_channel.hpp)
set(expected_headers ${core_headers})
if(EXPECT_PROCESS)
  list(APPEND expected_headers ${process_headers})
endif()
if(EXPECT_TLS)
  list(APPEND expected_headers ${tls_headers})
endif()
# Every installed header is the first and only include in a separate TU.
foreach(header IN LISTS expected_headers)
  string(MAKE_C_IDENTIFIER "${header}" name)
  set(source "${CMAKE_CURRENT_BINARY_DIR}/header_${name}.cpp")
  file(WRITE "${source}" "#include <Workers/${header}>\n")
  list(APPEND header_sources "${source}")
endforeach()
add_library(header_contract OBJECT ${header_sources})
target_link_libraries(header_contract PRIVATE Workers::Workers)
file(GLOB_RECURSE actual_headers RELATIVE "${headers_root}/Workers" "${headers_root}/Workers/*.hpp")
list(SORT actual_headers)
list(SORT expected_headers)
if(NOT actual_headers STREQUAL expected_headers)
  message(FATAL_ERROR "Installed header inventory mismatch: expected ${expected_headers}, got ${actual_headers}")
endif()
list(LENGTH expected_headers header_count)
message(STATUS "Installed header inventory: ${header_count}")
# Reference-only probe: no tests, broker, or local Git consumer are started.
option(WORKERS_ABI_CAPTURE_ONLY "Compile the installed ABI layout probe only" OFF)
if(WORKERS_ABI_CAPTURE_ONLY)
  if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "GNU" OR NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
    message(FATAL_ERROR "ABI layout capture currently supports GNU C++ on Linux")
  endif()
  foreach(feature PROCESS TLS MQTT)
    if(NOT DEFINED EXPECT_${feature} OR NOT EXPECT_${feature} MATCHES "^(ON|OFF)$")
      message(FATAL_ERROR "Specify EXPECT_${feature}=ON or OFF")
    endif()
  endforeach()
  add_executable(workers_abi_layout abi_layout.cpp)
  target_link_libraries(workers_abi_layout PRIVATE Workers::Workers)
  target_compile_definitions(workers_abi_layout PRIVATE
    EXPECT_PROCESS=$<BOOL:${EXPECT_PROCESS}> EXPECT_TLS=$<BOOL:${EXPECT_TLS}> EXPECT_MQTT=$<BOOL:${EXPECT_MQTT}>)
  target_compile_options(workers_abi_layout PRIVATE -O0 -g -gdwarf-4 -fno-eliminate-unused-debug-types -fdump-lang-class -H)
  file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/abi-toolchain.txt" CONTENT
    "compiler=${CMAKE_CXX_COMPILER}\ncompiler_version=${CMAKE_CXX_COMPILER_VERSION}\ncompiler_id=${CMAKE_CXX_COMPILER_ID}\narchitecture=${CMAKE_SYSTEM_PROCESSOR}\nsyerror_dir=${SyError_DIR}\nsyerror_includes=$<TARGET_PROPERTY:SyError::SyError,INTERFACE_INCLUDE_DIRECTORIES>\nfeatures=$<TARGET_PROPERTY:Workers::Workers,INTERFACE_COMPILE_DEFINITIONS>\nworkers_includes=$<TARGET_PROPERTY:Workers::Workers,INTERFACE_INCLUDE_DIRECTORIES>\n")
  return()
endif()
add_executable(core_consumer core.cpp)
target_link_libraries(core_consumer PRIVATE Workers::Workers)
target_compile_definitions(core_consumer PRIVATE EXPECT_TLS=$<BOOL:${EXPECT_TLS}>)
add_test(NAME core_consumer COMMAND core_consumer)
add_executable(legacy_core_consumer ../downstream_smoke.cpp)
target_link_libraries(legacy_core_consumer PRIVATE Workers::Workers)
add_test(NAME legacy_core_consumer COMMAND legacy_core_consumer)
# Make target presence an explicit observable CTest assertion, not a configure/link
# failure that would prevent exercising the rest of the installed package.
foreach(name IN ITEMS process workers_process)
  if((EXPECT_PROCESS AND TARGET Workers::${name}) OR (NOT EXPECT_PROCESS AND NOT TARGET Workers::${name}))
    add_test(NAME target_${name}_presence COMMAND ${CMAKE_COMMAND} -E true)
  else()
    add_test(NAME target_${name}_presence COMMAND ${CMAKE_COMMAND} -E false)
    message(STATUS "Contract mismatch: Workers::${name}, expected process=${EXPECT_PROCESS}")
  endif()
  if(EXPECT_PROCESS AND TARGET Workers::${name})
    add_executable(consumer_${name} process.cpp)
    target_link_libraries(consumer_${name} PRIVATE Workers::${name})
    add_test(NAME consumer_${name} COMMAND consumer_${name})
  endif()
endforeach()

# The policy launcher is an executable export, not another link library.
if((EXPECT_PROCESS AND TARGET Workers::policy_launcher) OR (NOT EXPECT_PROCESS AND NOT TARGET Workers::policy_launcher))
  add_test(NAME target_policy_launcher_presence COMMAND ${CMAKE_COMMAND} -E true)
else()
  add_test(NAME target_policy_launcher_presence COMMAND ${CMAKE_COMMAND} -E false)
endif()
if(EXPECT_PROCESS AND TARGET Workers::policy_launcher)
  get_target_property(launcher_kind Workers::policy_launcher TYPE)
  if(NOT launcher_kind STREQUAL "EXECUTABLE")
    message(FATAL_ERROR "Workers::policy_launcher must be an executable target")
  endif()
endif()

# Native bootstrap is an additive process-enabled Workers shared-library API,
# not a symbol of the independently linkable static ProcessWorker archive.
if(EXPECT_PROCESS)
  add_executable(native_bootstrap_consumer native_bootstrap.cpp)
  target_link_libraries(native_bootstrap_consumer PRIVATE Workers::Workers)
  add_test(NAME native_bootstrap_consumer COMMAND native_bootstrap_consumer)
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    find_package(Threads REQUIRED)
    add_executable(native_owner_launch_consumer ../../release/native_cgroup_owner_launch/api_contract.cpp)
    target_link_libraries(native_owner_launch_consumer PRIVATE Workers::Workers Threads::Threads)
    add_test(NAME native_owner_launch_consumer COMMAND native_owner_launch_consumer)
    add_executable(native_owner_socket_consumer ../../release/native_cgroup_owner_socket/contract.cpp)
    target_link_libraries(native_owner_socket_consumer PRIVATE Workers::Workers Threads::Threads)
    add_test(NAME native_owner_socket_consumer COMMAND native_owner_socket_consumer)
    add_executable(native_owner_server_consumer ../../release/native_cgroup_owner_server/contract.cpp)
    target_link_libraries(native_owner_server_consumer PRIVATE Workers::Workers Threads::Threads)
    add_test(NAME native_owner_server_consumer COMMAND native_owner_server_consumer)
    set_tests_properties(native_owner_launch_consumer native_owner_socket_consumer native_owner_server_consumer PROPERTIES TIMEOUT 20)
  endif()
endif()

# First official Linux ELF ABI epoch. Keep the existing consumer tests intact;
# evaluate the packaging contract after a real downstream executable is linked.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  find_program(READELF_EXECUTABLE NAMES readelf REQUIRED)
  get_target_property(import_soname Workers::Workers IMPORTED_SONAME_RELEASE)
  add_test(NAME linux_elf_abi_epoch COMMAND ${CMAKE_COMMAND}
    "-DREADELF=${READELF_EXECUTABLE}"
    "-DLIBRARY=$<TARGET_FILE:Workers::Workers>"
    "-DCONSUMER=$<TARGET_FILE:core_consumer>"
    "-DIMPORT_SONAME=${import_soname}"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/linux_elf_abi.cmake")
endif()

# No explicit version or imported target on either of these two link paths.
# Compare the actually loaded ELF with the exact installed artifact so a system
# library of the same name cannot accidentally satisfy the test.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  add_executable(unversioned_link unversioned_link.cpp)
  target_include_directories(unversioned_link PRIVATE "${headers_root}")
  target_link_directories(unversioned_link PRIVATE "$<TARGET_FILE_DIR:Workers::Workers>")
  target_link_libraries(unversioned_link PRIVATE "-lWorkers" ${CMAKE_DL_LIBS})
  set_target_properties(unversioned_link PROPERTIES BUILD_RPATH "$<TARGET_FILE_DIR:Workers::Workers>")
  add_test(NAME unversioned_direct_link COMMAND ${CMAKE_COMMAND} -E env
    "LD_LIBRARY_PATH=$<TARGET_FILE_DIR:Workers::Workers>" $<TARGET_FILE:unversioned_link> "$<TARGET_FILE:Workers::Workers>")
  add_executable(unversioned_dlopen unversioned_dlopen.cpp)
  target_link_libraries(unversioned_dlopen PRIVATE ${CMAKE_DL_LIBS})
  add_test(NAME unversioned_dlopen COMMAND ${CMAKE_COMMAND} -E env
    "LD_LIBRARY_PATH=$<TARGET_FILE_DIR:Workers::Workers>" $<TARGET_FILE:unversioned_dlopen> "$<TARGET_FILE:Workers::Workers>")
endif()

# Full matrix only: fetch the candidate's actual source via a disposable local
# Git main branch. Installed-prefix-only mode remains independent of Git.
if(EXPECT_PROCESS AND EXPECT_TLS AND DEFINED WORKERS_SOURCE_ROOT)
  # WorkersConfig has already resolved its genuine SyError package. The
  # local-Git consumer must use that exact dependency, not fetch from GitHub.
  if(NOT IS_ABSOLUTE "${SyError_DIR}" OR
      NOT EXISTS "${SyError_DIR}/SyErrorConfig.cmake")
    message(FATAL_ERROR "Installed Workers did not resolve an exact SyError package")
  endif()
  add_test(NAME git_fetchcontent_unversioned COMMAND bash
    "${CMAKE_CURRENT_SOURCE_DIR}/../git_fetchcontent/check.sh"
    "${WORKERS_SOURCE_ROOT}" "${CMAKE_CURRENT_BINARY_DIR}" "${WORKERS_CONSUMER_JOBS}"
    "${SyError_DIR}")
endif()

# Optional distribution matrix; existing MQTT-OFF consumers are unchanged.
option(EXPECT_MQTT "Require a real MQTT-enabled installed Workers package" OFF)
if(EXPECT_MQTT)
  if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
    message(FATAL_ERROR "The installed MQTT contract requires Linux")
  endif()
  find_package(Threads REQUIRED)
  find_program(WORKERS_MOSQUITTO_BROKER NAMES mosquitto PATHS /usr/local/sbin /usr/sbin /sbin REQUIRED)
  add_executable(mqtt_installed_consumer mqtt_consumer.cpp)
  target_link_libraries(mqtt_installed_consumer PRIVATE Workers::Workers Threads::Threads ${CMAKE_DL_LIBS})
  # Resolve imported function addresses from the DSO instead of local PLT entries.
  target_compile_options(mqtt_installed_consumer PRIVATE -fPIC)
  add_executable(mqtt_installed_socket_probe ../../execution/mqtt_broker_socket.cpp)
  add_test(NAME mqtt_factory_api COMMAND mqtt_installed_consumer --factory "$<TARGET_FILE:Workers::Workers>")
  foreach(mode IN ITEMS plain tls)
    add_test(NAME mqtt_installed_${mode} COMMAND ${CMAKE_COMMAND} -E env
      "WORKERS_MQTT_EXPECTED_LIBRARY=$<TARGET_FILE:Workers::Workers>" bash
      "${CMAKE_CURRENT_SOURCE_DIR}/../../execution/mqtt_broker.sh"
      "$<TARGET_FILE:mqtt_installed_socket_probe>" "$<TARGET_FILE:mqtt_installed_consumer>"
      "${WORKERS_MOSQUITTO_BROKER}" "${mode}")
    # No SKIP_RETURN_CODE: missing broker/dependency or cleanup error fails the gate.
    set_tests_properties(mqtt_installed_${mode} PROPERTIES TIMEOUT 120)
  endforeach()
  set_tests_properties(mqtt_factory_api PROPERTIES TIMEOUT 20)
endif()
