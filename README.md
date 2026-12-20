# Workers

Workers is a C++20 library for local task execution, worker supervision and
message passing. It provides optional Linux process execution, kernel isolation
and multinode transports.

**Version:** 1.0.0. See the [verification and support status](docs/candidate_status.md).

## Features

- Thread pools, move-only tasks, blocking queues, cancellation and deadlines.
- Explicit worker, application-thread and pool lifetimes; affinity and cgroup v2 on Linux.
- Optional process lifecycle, constrained process bodies and independently launched executables.
- Policy-based Linux isolation, controlled IPC descriptor inheritance and authenticated TLS.
- Optional in-process, TCP and MQTT transports.

Workers is a library, not a daemon, a general-purpose sandbox or a distributed
task serialization framework. See [supported profiles](docs/operations.md).

## Quick start

```cpp
#include <Workers/Workers.hpp>
#include <chrono>
#include <iostream>

int main() {
  auto task = Workers::push([] { return 42; });
  if (!task) return 1;
  if (!task.wait_until(std::chrono::steady_clock::now() + std::chrono::seconds(5))) return 2;
  if (auto result = task.take_result()) std::cout << *result << '\n';
  else return 3;
  return Workers::stop() ? 0 : 4;
}
```

Callable submission starts the default local worker lazily. Use
`Workers::start({.lanes = 4})` for explicit initial configuration.
See the [direct API](docs/api/workers.md) for handles, supervision and error contracts.

## Build and install

Workers 1.0 targets Linux. A C++20 compiler and CMake 3.25+ are required. The core uses SyError 1.0; an
exact installed package is preferred, or the build resolves the pinned source
via cppdeps. See [configuration](docs/configuration.md) for optional features,
dependencies and platform prerequisites.

```bash
cmake -S . -B build/release -DCMAKE_BUILD_TYPE=Release
cmake --build build/release --parallel
cmake --install build/release --prefix "$PWD/build/install"
```

An installed-package consumer links the imported target:

```cmake
find_package(Workers 1.0.0 CONFIG REQUIRED)
target_link_libraries(my_app PRIVATE Workers::Workers)
```

Enable process execution with `WORKERS_ENABLE_PROCESS_RUNTIME=ON`, TLS with
`WORKERS_ENABLE_TLS=ON`, and MQTT with `WORKERS_ENABLE_MQTT=ON` at configure time.
These optional profiles require their documented dependencies and platform support.

## Examples and documentation

- [Getting started](docs/getting_started.md)
- [Standalone applications](docs/application_examples.md)
- [Secure Sandbox](examples/applications/secure_sandbox/README.md) — actual Linux isolation observations
- [Normal Secure Worker](examples/applications/normal_secure_worker/README.md) — isolated child lifecycle
- [API reference](docs/api/namespace_workers.md)
- [Complete documentation index](docs/index.md)

Migration from 0.4.0 requires recompilation; see the [migration guide](docs/migration_0_4_to_1_0.md).

## Development

```bash
cmake --preset tests
cmake --build --preset tests --parallel
ctest --preset tests
```

For Linux release qualification (separate driver, no dependency fetch during
configuration):

```bash
cmake --preset qualification -DWORKERS_QUALIFICATION_JOBS=16
cmake --build --preset qualification --target qualification-all
```

Runtime and supplemental gates can also be run independently. Compact mode is
enabled by default and preserves logs while removing completed disposable gate
builds. The separate maintainer `abi-reference` target captures installed
distributions and ABI metadata into explicitly selected persistent storage;
see [ABI reference capture](docs/acceptance.md#abi-reference-capture).

See [testing](docs/testing.md), [host prerequisites](docs/host_setup.md),
[coverage](docs/coverage.md), [qualification](docs/acceptance.md), and
[qualification targets](tests/qualification/README.md). Build artifacts and development
qualification logs are not part of the source distribution.

[Contributing](CONTRIBUTING.md) · [License (BSD 3-Clause)](LICENSE) · [Changelog](CHANGELOG.md)
