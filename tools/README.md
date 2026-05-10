# Tools

- `build` - small preset-oriented wrapper for POSIX shells
- `build.ps1` - PowerShell wrapper for the same workflows
- `prune.cmake` - removes the standard preset build directories from the repository root

Use `cmake -P tools/prune.cmake` before packaging or making a release.

- `workers_cli.cpp` - optional demo CLI built only when `WORKERS_BUILD_CLI=ON`; uses `argtree` without adding a dependency to the core library
- `CMakeLists.txt` - wires the optional CLI and resolves `argtree` from either `third_party/argtree` or `cppdeps`

When fetching dependencies, the CLI uses `cppdeps` to resolve `argtree` and writes `deps.lock.cmake` in the build tree. The defaults are:

- `argtree` is declared in `deps.cmake` and pinned to tag `v0.1`
- `WORKERS_CPPDEPS_TAG=v1.0`

Override `WORKERS_CPPDEPS_TAG` with a tag or commit if you need to test a different cppdeps bootstrap version. Change `deps.cmake` if you intentionally want a different argtree revision.
