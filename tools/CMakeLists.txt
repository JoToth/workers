set(_workers_argtree_vendor_include "${PROJECT_SOURCE_DIR}/third_party/argtree/include")
set(_workers_argtree_header "${_workers_argtree_vendor_include}/argtree/argtree.hpp")
set(_workers_argtree_target "")

if (EXISTS "${_workers_argtree_header}")
  add_library(workers_argtree_headers INTERFACE)
  target_include_directories(workers_argtree_headers INTERFACE "${_workers_argtree_vendor_include}")
  set(_workers_argtree_target workers_argtree_headers)
elseif (WORKERS_FETCH_ARGTREE)
  if (WORKERS_FETCH_CPPDEPS)
    include(FetchContent)
    FetchContent_Declare(
      cppdeps
      GIT_REPOSITORY https://github.com/JoToth/cppdeps.git
      GIT_TAG ${WORKERS_CPPDEPS_TAG}
    )
    FetchContent_MakeAvailable(cppdeps)
    include("${cppdeps_SOURCE_DIR}/cmake/CppDeps.cmake")
  elseif (EXISTS "${PROJECT_SOURCE_DIR}/cmake/CppDeps.cmake")
    include("${PROJECT_SOURCE_DIR}/cmake/CppDeps.cmake")
  else()
    message(FATAL_ERROR
      "WORKERS_FETCH_ARGTREE=ON requires cppdeps. Either keep WORKERS_FETCH_CPPDEPS=ON "
      "or vendor cppdeps at cmake/CppDeps.cmake.")
  endif()

  include("${PROJECT_SOURCE_DIR}/deps.cmake")
  cppdeps_install_all(WRITE_LOCKFILE)
  set(_workers_argtree_target argtree::argtree)
endif()

if (NOT _workers_argtree_target)
  message(FATAL_ERROR
    "WORKERS_BUILD_CLI=ON requires argtree. Either vendor it at third_party/argtree/include/argtree/argtree.hpp "
    "or configure with -DWORKERS_FETCH_ARGTREE=ON.")
endif()

add_executable(workers_cli workers_cli.cpp)
workers_set_target_output(workers_cli tools)
target_link_libraries(workers_cli PRIVATE Workers ${_workers_argtree_target})
target_compile_features(workers_cli PRIVATE cxx_std_20)
workers_copy_runtime_deps(workers_cli)
