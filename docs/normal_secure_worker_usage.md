# Normal Secure Worker: installed application usage

The installed systemd variant passed the Linux host integration and 100/100
unique-line closure. See [verification status](candidate_status.md) and
[current operations](operations.md).

This optional Linux example demonstrates the public Workers process API with
mandatory resource isolation, seccomp and cleanup in an authorized environment.
The installed systemd packaging variant has passed host startup tests and
100/100 unique-line coverage (95 integration, 5 exclusive negative references).
It is not a general independent policy authority or a guarantee for every origin.

## Ordinary launch

From the `bin` directory of the existing tested installation:

```sh
./normal_secure_worker
```

Expected workload output:

```text
policy=resource-and-seccomp seccomp_denied=1 child_reaped=1
```

A systemd status message may appear on stderr. No manual `sudo`, `setpriv`,
file-descriptor setup or `systemd-run` prefix is needed. The optional deployment
requires a working user manager that is authorized to grant delegation. Only use
this mode where the placement is permitted by the responsible policy owner;
ordinary user-manager availability is not proof that all prior shared budgets
are preserved. The direct application remains supported in an already authorized
singleton without systemd. The library has no mandatory systemd dependency.

The installed launcher expects the fixed payload under
`libexec/workers-normal-secure-worker/`; its library is under `lib/`. Keep the
installation layout intact. Running the uninstalled build-tree launcher is not
a supported substitute and may report `installed workload unavailable (2)`.

If a mandatory policy is unavailable, the application fails rather than
silently dropping the requirement. `--seccomp-only` is a distinct, explicitly
selected example mode; it is not equivalent to the default resource policy.

The CMake `normal-secure-worker-systemd` target
is for maintainers, not end users. Its `latest-host-passed-summary.txt` preserves
the last passing host run, while `latest-summary.txt` reports the latest attempt.
An archived result does not qualify a changed source distribution.

The independent external owner deployment remains unqualified. See
[the current checkpoint](candidate_status.md) for precise support boundaries.
