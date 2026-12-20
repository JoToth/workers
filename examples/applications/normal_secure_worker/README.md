# Normal Secure Worker — installed application candidate

A small single-executable C++20 consumer of the installed public Workers API.
It does not wrap another application or depend on a shell at runtime. It does
not implement an external policy owner or acquire new authority. Build and
install into the same prefix as the process-enabled Workers 1.0.0 package:

```sh
cmake -S examples/applications/normal_secure_worker -B build/normal-worker \
  -DWorkers_DIR=/path/to/install/lib/cmake/Workers \
  -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/path/to/install \
  -DCMAKE_INSTALL_RPATH='$ORIGIN/../lib'
cmake --build build/normal-worker
cmake --install build/normal-worker
```

For this `lib`/`bin` co-installation layout, invoke the installed binary:

```sh
/path/to/install/bin/normal_secure_worker
/path/to/install/bin/normal_secure_worker --seccomp-only
```

No arguments requests mandatory 64 MiB memory, one process, seccomp and closed
inherited descriptors. The existing native bootstrap requires an already
OS-authorized exclusive singleton. If it refuses, the application exits 1
before launching the child; there is no fallback. `--seccomp-only` is a
separately selected, weaker demonstration mode, not a substitute for the
resource policy. It requires no cgroup delegation. The child is an internal
fixed observation in the same executable, not an external child SDK. The parent
verifies live library attestation, the child's actual seccomp observation and
reap. This is not independent aggregate cgroup enforcement evidence or a
complete sandbox. Directly invoking the private child mode is not authorization.

The direct application CTest suite tests ordinary-user controls. A default-mode
control can report either clean bootstrap refusal or authorized in-place
completion; it is not evidence that mandatory kernel enforcement succeeded in
an unauthorized environment. The optional [systemd example](../normal_secure_worker_systemd/README.md)
has its own CMake qualification target. See [current evidence](../../../docs/candidate_status.md).
