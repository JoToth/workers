# Secure Sandbox — standalone isolation example

Linux, C++20, CMake 3.25+, installed exact Workers 1.0.0 with process runtime.
This example demonstrates scoped, actual Linux kernel enforcement, not a
complete general-purpose sandbox. The parent uses only installed public API;
the independent child observes actual system-call results. All modes are implemented. The maintainer host accepted all six contracts including real delegated cgroup enforcement. The historical local cgroup test was blocked by a read-only mount.

```sh
cmake -S examples/applications/secure_sandbox -B build/sandbox \
  -DCMAKE_BUILD_TYPE=Release -DWorkers_DIR=/path/to/install/lib/cmake/Workers
cmake --build build/sandbox
app="$PWD/build/sandbox/secure_sandbox"
child="$PWD/build/sandbox/secure_sandbox_child"
"$app" "$child"             # actual seccomp denial control
"$app" "$child" --fds       # inherited descriptor check
"$app" "$child" --network   # isolated loopback check
"$app" "$child" --limits    # delegated cgroup limits
"$app" "$child" --fail-closed # policy rejection
ctest --test-dir build/sandbox --output-on-failure
```

For the fresh installed-package sandbox regression, use the CMake driver
from the repository root in an ordinary-user Linux session:

```sh
cmake --preset qualification -DWORKERS_QUALIFICATION_JOBS=16
cmake --build --preset qualification --target audit-sandbox
```

All six mandatory cases require the actual kernel facilities; see the
[qualification status](../../../docs/candidate_status.md). No unsupported
positive result is a PASS.

## Native bootstrap

The application now uses the installed `NativeCgroupBootstrap` production API
if the legacy test delegated-root environment variable is absent. A fresh
exclusive singleton OS-authorized domain is still required. In a normal-user
systemd session the candidate can be tested without bootstrap helper scripts:

```sh
systemd-run --user --scope --collect --same-dir --property=Delegate=yes -- "$app" "$child" --limits
```

This command provides authorization only; the application performs runner
creation, controller setup and cleanup. The native bootstrap runtime regression is included in full qualification.
The library U18 runtime qualification passed; fresh standalone application
evidence for the current package is separate.

## Experimental boundary

The source contains an explicit owner-channel integration mode. It is not a
supported deployment profile and does not participate in this example's six
mandatory sandbox contracts. A trusted owner's report is not independent
kernel attestation. External policy-owner deployment remains unqualified.
