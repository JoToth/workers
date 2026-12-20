# Getting started

For the supported feature matrix and fresh install commands see [configuration](configuration.md). For new process applications use [process API](api/process.md); for legacy interoperability see [historical request/reply](child_channel.md).

The smallest local submission uses `#include <Workers/Workers.hpp>` and
`Workers::push(callable)`. Configure the initial local worker with
`Workers::start(options)`, select an existing one with
`Workers::try_get_worker(options)`, or create one with
`Workers::create_worker(options)`. See [the direct Workers API](api/workers.md)
for checked request outcomes and shutdown. Existing standalone components
remain usable without the direct service.

## Recommended build path

### Dev build

```bash
cmake --preset dev
cmake --build --preset dev -j
```

### Release build

```bash
cmake --preset release
cmake --build --preset release -j
```

### Test build

```bash
cmake --preset tests
cmake --build --preset tests -j
ctest --preset tests
```

## Manual build

If you prefer not to use presets:

```bash
cmake -S . -B build/manual -DCMAKE_BUILD_TYPE=Release -DWORKERS_BUILD_TESTS=ON -DWORKERS_BUILD_EXAMPLES=ON
cmake --build build/manual -j
```

## Consume Workers from another project

The installed package and the source build expose the same namespaced targets.
For an installed package:

```cmake
find_package(Workers CONFIG REQUIRED)
target_link_libraries(my_app PRIVATE Workers::Workers)
```

For Git source integration, set `WORKERS_REPOSITORY` to the Workers Git URL
and `WORKERS_REVISION` to a verified commit or tag:

```cmake
include(FetchContent)
FetchContent_Declare(Workers GIT_REPOSITORY "${WORKERS_REPOSITORY}" GIT_TAG "${WORKERS_REVISION}")
FetchContent_MakeAvailable(Workers)
target_link_libraries(my_app PRIVATE Workers::Workers)
```

Use a pinned commit for reproducible builds.
Set optional feature flags before fetching; when process runtime is enabled,
`Workers::process` and `Workers::workers_process` are both available. Neither
integration needs a concrete `.so` filename. See the [compatibility contract](public/stability.md)
for direct linker/loader use and ABI limitations.

## Run examples

For the nine standalone installed-package application projects, see the
[application examples guide](application_examples.md). These are independent
CMake projects, not the small examples listed below. The
[normal installed startup guide](normal_secure_worker_usage.md) explains the
optional systemd deployment and its required authorization. See
[verification status](candidate_status.md) for current qualification limits.

Examples are built when `WORKERS_BUILD_EXAMPLES=ON`.

Typical output locations:
- preset build: `build/<preset>/out/examples/`
- manual build: `build/manual/out/examples/`

Examples:
- `workers_example_worker_body`, `workers_example_thread_supervision` (core)
- `workers_example_process_parent`, `workers_example_process_echo_child`,
  `workers_example_process_group_message_queue` (enable `WORKERS_ENABLE_PROCESS_RUNTIME`)
- `workers_example_managed_mqtt` (enable `WORKERS_ENABLE_MQTT` and multinode)

See [process runtime](process_runtime.md) and the [process group message queue example](process_group_message_queue_example.md) for runnable commands.

## Next

- Read the [ThreadPool API](api/worker_thread_pool.md)
- Read the [BlockingQueue API](api/queue_blocking.md)
- If you need multinode, read [Connectors](concepts/multinode.md)

## Public vs internal

Workers documents both user-facing APIs and internal design notes.

- [Public vs Internal APIs](public/stability.md)

## Cleanup

For a normal rebuild cleanup:

```bash
cmake --build build/dev --target clean
```

For a deeper local cleanup:

```bash
cmake --build build/dev --target clean-all
```
