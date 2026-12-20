# Optional systemd user-session deployment

This standalone packaging example uses the **unchanged** normal secure worker
payload. It is an alternative installation layout (use a separate prefix),
not a mandatory Workers runtime dependency or independent policy-owner.
The ordinary entry point is `bin/normal_secure_worker` with no arguments.
The launcher uses the already installed systemd user manager to request an
exclusive delegated scope for the fixed payload. No shell helper, arbitrary
command, root privileges, policy relaxation or automatic seccomp-only fallback.
The user manager must be available and authorized to grant delegation; its
refusal is a failed launch, not a successful application. The original direct
consumer remains usable in a preauthorized singleton without systemd.

Run from the repository root as the normal user:

```sh
cmake --preset qualification -DWORKERS_QUALIFICATION_JOBS=16
cmake --build --preset qualification --target normal-secure-worker-systemd
```

This builds and installs in a disposable report prefix, verifies Workers
linkage, runs explicit seccomp and CLI tests, then requires two successful
no-argument launches. The resulting installed binary can be launched directly from its `bin`
directory with `./normal_secure_worker`. The systemd status line may appear
on stderr; payload stdout is the normal resource-and-seccomp result.
See [installed usage](../../../docs/normal_secure_worker_usage.md).
The prefix is user-owned and not an independent trusted deployment authority;
there are no elevated privileges. Do not install setuid or run as root. No
changes to the library, existing direct consumer or its deployment contract.
The closure target measures the specialized application source separately
from library coverage. It does not establish independent aggregate
cgroup enforcement.
