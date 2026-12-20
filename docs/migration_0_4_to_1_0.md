# Migrating Workers 0.4.0 applications to 1.0.0

Workers 1.0.0 retains the original queue, thread-pool and connector
entry points where practical. It is not a binary drop-in replacement for
0.4.0. Recompile all translation units and dependent libraries using the
same 1.0.0 headers and matching library. Never mix 0.4.0 and 1.0.0 class
layouts across an ABI boundary. The original Linux SONAME was `libWorkers.so`;
1.0.0 uses `libWorkers.so.1` with an unversioned development linker symlink.
Keep old binaries with their matching old library in a separate prefix.
Do not put the new unversioned symlink on an old binary's library search path.

## Source changes to check

- `Workers::Worker::ThreadPool`, `submit`, `submit_to`, `close`, and the queue
  interfaces remain. `ThreadPoolOptions` and the worker handle have grown;
  cross-pool handles are rejected, and explicit `submit_to` is strict.
- The original connector factory signatures remain, with additional managed
  overloads. If a function pointer was inferred using `auto f = &make_tcp`,
  give it the original explicit function-pointer type (similarly for inproc
  and MQTT). Original connector options retain their field layouts.
- A legacy `ProcessWorker` or `ProcessPool` request/reply peer requires
  `ProcessSpec::legacy_request_reply = true`. In 1.0 ordinary executable
  startup does not create the old application IPC channel. This is an
  intentional behavioral migration, not transparent source compatibility.
- The installed CMake target remains `Workers::Workers`; process support is
  optional (`Workers::process`). The new package requires SyError 1.0.
  MQTT remains optional and disabled by default; enabling it requires
  libmosquitto >= 2.0. Reconfigure the consuming build instead of reusing an
  old CMake cache or object files.

## New application code

Use `Workers::create_thread` for a free application body and
`Workers::create_pool` for a task pool. A pool-owned application thread does
not consume a task lane. `pool.add(thread, {.stop_with_pool = false})` attaches
an independently owned thread without transferring ownership or changing its
CPU/cgroup placement. See the runnable `examples/thread_supervision.cpp`.
Process bodies continue to use the existing placement-based worker factory;
see `examples/worker_body.cpp` and the single-threaded-parent restriction.

## Evidence status

U10 measured class sizes with matching installed headers on Linux x86-64,
using the supplied verified 0.4.0 source and the U09 candidate. The changed
layouts establish incompatibility; matching sizes alone do not prove ABI
compatibility. The first ABI epoch reference is the verified 1.0.0 binary distribution
associated with the maintainer-approved release. Historical header/symbol
changes remain audit information, not a requirement to run old binaries
on the new library. The installed gate checks the reviewed header inventory,
fresh source consumers and ELF epoch; the separately captured ABI reference
records the actual binaries, symbol inventories and reviewed layouts.
See [the ABI policy](public/stability.md) and [current status](candidate_status.md) for evidence scope. Recompilation is mandatory, and the source migrations above still apply.
