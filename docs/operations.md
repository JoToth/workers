# Operations and supported isolation profiles

## Choose the intended boundary

| Profile | Boundary and prerequisites |
| --- | --- |
| Thread/queue, logical domains | Same address space. Logical identities/capabilities are not OS credentials. |
| Basic/configured/cooperative IPC | Linux direct-child ownership, correlated bounded IPC, crash containment; no sandbox. Compatible SIGCHLD and exclusive reaping are required. |
| PolicyProcessWorker | Launch-time resource upper bounds and no_new_privs; explicit refusal of unsupported requests. Not a complete sandbox or aggregate quota. |
| LinuxIsolation / authorized cgroup paths | Separate API; actual kernel availability and preauthorized delegation are prerequisites for enforced policy. |
| Authenticated TLS | Linux/OpenSSL 3, configured trust, peer verification and application-owned policy mapping. Raw TCP is not an authenticated substitute. |
| Independent external-owner deployment | Private work only; frozen and unqualified. No automatic grant of delegation or proof of aggregate budget preservation. |

See [policy details](process_policy.md), [process lifecycle](api/process.md),
[public API](api/namespace_workers.md), and the [optional deployment guide](deployment.md).
Ordinary library usage does not require sudo or a systemd user manager. Some
kernel-enforcement qualification tests and the optional systemd example need a
suitable delegated environment; failure to obtain mandatory restrictions is a
failure, never a successful weaker profile.

## Application responsibilities

- Check every startup, request, shutdown and supervision result. Preserve the
  owner on retryable cleanup errors. Reacquire invalidated handles after restart.
- Do not retry an admitted timeout/cancel blindly; application effects may have
  happened. Design application idempotency independently if needed.
- Keep callbacks short and avoid waiting for their own lifecycle drain. Keep
  owners alive through all callbacks, operations and monitor shutdown.
- Configure resource/frame budgets for the workload, and separately manage
  application memory and workload queues. Do not treat payload limits as RSS.
- Use production credentials and explicit trust configuration for TLS; repository
  fixtures are public test-only credentials. Avoid logging payloads or secrets.
- Stop accepting work, quiesce application producers, stop supervision, drain or
  retire owned sessions through their APIs, and then destroy owners.

## Maintainer verification versus runtime requirements

See [testing](testing.md), [acceptance](acceptance.md) and [performance](performance.md). Qualification runners are not ordinary application startup steps. Keep reports on durable storage before clearing temporary build files.
