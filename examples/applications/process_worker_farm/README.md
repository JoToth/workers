# Process Worker Farm

Linux, C++20, CMake 3.25+, installed exact Workers 1.0.0 with process runtime.
The parent uses the installed Workers API with explicit legacy request/reply; the companion child uses a checkout-only legacy peer.

## Build and run

From the repository root, against a process-enabled install:

```sh
cmake -S examples/applications/process_worker_farm -B build/farm \
  -DCMAKE_BUILD_TYPE=Release -DWorkers_DIR=/path/to/install/lib/cmake/Workers
cmake --build build/farm
app="$PWD/build/farm/process_worker_farm"
child="$PWD/build/farm/process_worker_farm_child"
"$app" "$child"
"$app" "$child" --workload 12
"$app" "$child" --recover
"$app" "$child" --budget
"$app" "$child" --shutdown
ctest --test-dir build/farm --output-on-failure
```

Unknown/malformed modes return 2 with usage on stderr, no stdout; execution/verification errors return 1.

## Architecture and verified behavior

- Baseline: direct `ProcessWorker` echo, response ID 1, exact payload, shutdown.
- Workload: three `ProcessPool` child slots, each with a host-created logical
  sender and a directed route to the receiver domain. The experimental
  `ProcessPoolMessageAdmission` adapter binds each slot generation and expected
  envelope tag. Twelve jobs (1..12) go sequentially round-robin to the children;
  each child computes the square and reports its real PID, slot and job ID.
  The parent validates logical identity, envelope/body, PID, one callback per
  job, unique completion and the independent total 650. A separate job-13
  identity probe establishes ownership/PID before the workload; it is not
  counted in the workload. Linux `waitid(WNOWAIT)` observes without reaping.
- Recovery: controlled self-exit (status 7) in slot 0, observe the exit record,
  then start periodic `ProcessPoolSupervisor` ticks through a live logical
  `Supervisor` worker. Check the changed generation, new owned PID, old binding
  rejection without callbacks, both healthy slot generations/PIDs and live IPC.
  Bind explicitly to the new generation and verify IPC; stop monitor, worker
  and pool. The monitor is started after exit observation to avoid racing the
  record's replacement; no manual replacement tick in this mode.
- Budget: one restart within five minutes; two controlled exits, explicit
  ticks, first replacement verified by new PID/generation, second denied with
  `resource_limit`, dead generation retained, no callback and both healthy
  slots still working.
- Shutdown: stop three owned children, verify old handles invalid and no new
  slot handles, requests rejected with zero callbacks, and all known children
  already reaped (`waitpid(WNOHANG)` returns `ECHILD`).

The parent prints the verified counters only after successful cleanup. These
are a trusted local demonstration, not an arbitrary/untrusted child protocol,
OS sandbox, peer authentication, parallel-throughput or automatic replay
claim. The repository-local legacy peer preserves historical protocol regression; it is not an installed Workers API.
Three slots, twelve jobs, two-second process timeouts, five-second polling
observation limits and one restart/five-minute window are application choices,
not library limits. A polling deadline is not a hard bound on a library call
or cleanup. TLS is disabled for this process-only installed acceptance.

For the fresh installed-package regression suite, use the repository-root CMake
`audit-examples` target (configure with `cmake --preset qualification` first).
See [qualification status](../../../docs/candidate_status.md).
