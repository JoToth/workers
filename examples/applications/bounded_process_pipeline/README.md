# Bounded Process Pipeline

A small Linux C++20 square service with two independent launch profiles. Both
parent and child use installed public Workers headers and targets only. The
child computes the square of a one-byte unsigned integer and returns a two-byte
little-endian result. No private framing or descriptor is accessed.

## Build and run

Install Workers 1.0.0 with `WORKERS_ENABLE_PROCESS_RUNTIME=ON` and use the
installed package prefix (TLS is not needed). From this example directory:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH=/path/to/install
cmake --build build
ctest --test-dir build --output-on-failure
./build/bounded_process_pipeline cooperative ./build/bounded_process_pipeline_child
./build/bounded_process_pipeline policy ./build/bounded_process_pipeline_child /path/to/install/bin/workers_policy_launcher
```

Cooperative mode holds a job while waiting for an application event. The
parent observes admission through a temporary marker in a private directory,
submits a second job and verifies `resource_limit` with one in-flight slot.
It requests cancellation using a C++20 stop token; the child handles the
cancel event and sends a terminal response. The parent retries only requests
that were rejected before admission, checks the next square result, verifies
that the worker is still running, and shuts it down.

Policy mode independently uses `PolicyProcessWorker`, limits open file
handles to at most 64, and requests prevention of privilege gain. The child
checks the actual kernel limits before acknowledging READY, then processes
its job. The parent verifies its own limits are unchanged. This is not a full
sandbox, nor does the library provide an API combining policy with cooperative
cancellation. Both profiles have finite startup, request and shutdown settings.
The marker is only application synchronization, not part of the IPC protocol.
Cancellation does not undo external side effects. Run only trusted application
binaries and the trusted installed launcher.

Expected output:

```text
accepted=1 backpressure=resource_limit cancelled=1 recovered_square=49
child_nofile_le=64 child_no_new_privs=1 parent_unchanged=1 square=49
```

Unknown arguments exit 2; execution or verification failure exits 1. No
Python, root access, systemd or cgroup delegation is required for these modes.
See the [public process guide](../../../docs/api/process.md) and
[policy guide](../../../docs/process_policy.md).
