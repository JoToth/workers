# Build configurations and installed targets

On Linux, use CMake 3.25+, C++20, a compatible C++ runtime and, for Linux process support,
a libc exposing `posix_spawn_file_actions_addclosefrom_np`. Configuration fails
rather than silently permitting unrelated descriptor inheritance. TLS requires
Linux and OpenSSL 3.0+ (SSL and Crypto). No Catch2 is needed for a production-only
build. Tests use Catch2 v3.

| Configuration | `WORKERS_ENABLE_PROCESS_RUNTIME` | `WORKERS_ENABLE_TLS` | Installed targets |
| --- | --- | --- | --- |
| Core | OFF | OFF | `Workers::Workers` |
| Process | ON | OFF | Core + `Workers::process`, `Workers::workers_process`, `Workers::policy_launcher` |
| TLS | OFF | ON | `Workers::Workers` (TLS implementation included) |
| Combined | ON | ON | Core + process targets and launcher |

The four-mode installed API/ABI-inventory matrix uses default multinode/TCP ON and MQTT OFF. Set
`WORKERS_ENABLE_MULTINODE=OFF` for the stub-only multinode implementation;
`WORKERS_ENABLE_TCP=OFF` disables TCP. `WORKERS_ENABLE_MQTT=ON` requires
multinode and pkg-config discoverable libmosquitto >= 2.0; a missing dependency
is a configuration error. MQTT is OFF by default. The runtime qualification passed the real broker and delegated cgroup tests with MQTT enabled; the separate installed MQTT-enabled distribution passed 56/56 ABI/API consumer contracts. Headers may be present even when an optional
implementation is unavailable. Use imported targets and matching feature
macros, not hand-defined feature flags. The documented and qualified platform is Linux.

Example combined production build, from repository root (choose a writable
absolute installation prefix):

```sh
cmake -S . -B build/install-combined -DCMAKE_BUILD_TYPE=Release \
  -DWORKERS_ENABLE_PROCESS_RUNTIME=ON -DWORKERS_ENABLE_TLS=ON \
  -DWORKERS_BUILD_TESTS=OFF -DWORKERS_BUILD_PROCESS_TESTS=OFF \
  -DWORKERS_FETCH_CATCH2=OFF -DCMAKE_INSTALL_PREFIX="$PWD/build/prefix"
cmake --build build/install-combined --parallel 8
cmake --install build/install-combined
```

In an independent CMake project:

```cmake
cmake_minimum_required(VERSION 3.25)
project(my_app LANGUAGES CXX)
find_package(Workers CONFIG REQUIRED)
add_executable(my_app main.cpp)
target_compile_features(my_app PRIVATE cxx_std_20)
target_link_libraries(my_app PRIVATE Workers::Workers)
# Process-only code additionally links Workers::process when needed.
```

Configure the consumer with `-DCMAKE_PREFIX_PATH=/absolute/install/prefix`.
Use `$<TARGET_FILE:Workers::policy_launcher>` to resolve the trusted installed
launcher, not a guessed executable filename. For library use, CMake selects the
correct artifacts; on Linux the installed shared-library chain is
`libWorkers.so -> libWorkers.so.1 -> libWorkers.so.1.0.0`. Runtime lookup requires
a suitable loader path/RUNPATH. See [ABI and ownership](public/stability.md).

For the Process profile, install the matching internal isolation helper
`workers_isolation_launcher-1.0.0` alongside the shared Workers library.
Do not distribute the DSO alone when using `Workers::Isolation::launch()`.
The normal CMake install includes the helper. See [runtime API](api/runtime.md)
for the deployment trust and multithreaded launch contract.
