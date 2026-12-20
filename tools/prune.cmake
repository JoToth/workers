get_filename_component(REPO_ROOT "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)

message(STATUS "Pruning standard preset build directories under: ${REPO_ROOT}")

set(_dirs
  "${REPO_ROOT}/build/dev"
  "${REPO_ROOT}/build/release"
  "${REPO_ROOT}/build/tests"
  "${REPO_ROOT}/build/coverage"
  "${REPO_ROOT}/build/bench"
  "${REPO_ROOT}/build/qualification-driver"
)

foreach(_dir IN LISTS _dirs)
  if(EXISTS "${_dir}")
    file(REMOVE_RECURSE "${_dir}")
    message(STATUS "Removed: ${_dir}")
  else()
    message(STATUS "Skipping missing: ${_dir}")
  endif()
endforeach()

message(STATUS "Prune complete.")
