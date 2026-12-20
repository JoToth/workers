# Required library dependency and optional CLI source dependency.
if (NOT TARGET SyError::SyError)
  cppdeps_add(
    NAME SyError
    PROVIDES SyError::SyError
    GIT_REPOSITORY https://github.com/JoToth/SyError.git
    TAG v1.0.1
    BUILD CMAKE_ADD_SUBDIRECTORY
  )
endif()

if (WORKERS_BUILD_CLI AND WORKERS_FETCH_ARGTREE AND NOT TARGET argtree::argtree)
  cppdeps_add(
    NAME argtree
    PROVIDES argtree::argtree
    GIT_REPOSITORY https://github.com/JoToth/argtree.git
    TAG v0.1
    BUILD HEADER_ONLY
  )
endif()
