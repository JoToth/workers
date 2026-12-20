# Tools

- `build`: optional POSIX wrapper for the CMake presets.
- `prune.cmake`: removes the standard preset build directories.
- `docs_check.cpp`: prepares and validates Doxygen source and rendered documentation.
- `workers_cli.cpp`: original optional CLI demonstration, built with
  `WORKERS_BUILD_CLI=ON`; argtree is fetched through cppdeps (pinned in
  `deps.cmake`) rather than vendored in the repository.

Use CMake presets and CTest for development. Qualification entry points are
documented in [tests/qualification/README.md](../tests/qualification/README.md).
The 1.0.0 qualification profile is Linux.
