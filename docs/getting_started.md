# Getting started

This guide shows the smallest working programs using Workers.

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

## Run examples

Examples are built when `WORKERS_BUILD_EXAMPLES=ON`.

Typical output locations:
- preset build: `build/<preset>/out/examples/`
- manual build: `build/manual/out/examples/`

Examples:
- `workers_example_single_worker_only`
- `workers_example_single_message_only`
- `workers_example_single_combined`
- `workers_example_multinode_messages_only`
- `workers_example_multinode_workers_only`
- `workers_example_multinode_combined`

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
