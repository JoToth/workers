# Hierarchical Execution System (accepted)

C++20, CMake 3.25+, installed exact Workers 1.0.0 core. No private headers,
process runtime, TLS or kernel delegation required. This application demonstrates
**logical**, trusted-host ownership, delegated capabilities, capacity accounting
and lifecycle/context management; it does not create physical workers or enforce
OS isolation. DomainTree and Supervisor are separate owners; never interchange
their handles.

Architecture: host root -> A -> A.1; host root -> B. Each mode runs an independent
scenario. In the binding scenario A and B have independent contexts, with two
logical workers sharing A and one surviving worker in B. All success fields are
observed from public API state, events or operation results. Unexpected results
exit 1 with diagnostics rather than printing a successful summary.

```sh
cmake -S examples/applications/hierarchical_execution_system -B build/hierarchy \
  -DCMAKE_BUILD_TYPE=Release -DWorkers_DIR=/path/to/install/lib/cmake/Workers
cmake --build build/hierarchy
build/hierarchy/hierarchical_execution_system
build/hierarchy/hierarchical_execution_system --delegation
build/hierarchy/hierarchical_execution_system --resources
build/hierarchy/hierarchical_execution_system --lifecycle
build/hierarchy/hierarchical_execution_system --bindings
ctest --test-dir build/hierarchy --output-on-failure
```

- Default: verify the DomainTree and Supervisor roots.
- Delegation: create three domains, verify ancestry, deny widening and leaf child
  creation, revoke A's read capability through A.1, preserve B, reject foreign handles.
- Resources: reserve 100 bytes / 2 processes in two branches, reject exceeding
  ancestor limits despite local headroom, reject wider ceilings and underflow,
  reclaim 70 bytes / 1 process on stopping A; stale operations are rejected.
- Lifecycle: start three domains and workers, report boundary loss on A, observe
  A and A.1 fail in postorder with their workers, preserve running B; terminal
  admission and repeated termination are rejected.
- Bindings: verify shared context membership and ownership, deny cross-domain
  and duplicate binding, report boundary loss, observe two failed workers and
  cleared bindings while B survives. Even an externally managed process intent
  does not assert OS isolation.

The example's capacities and topology are illustrative, not production limits.
Boundary loss is explicitly reported by the trusted host, not discovered by
monitoring a real OS process. Invalid options, including extra arguments and
`--help`, exit 2 with the usage message on stderr, as specified by this CLI.

For the fresh installed-package regression suite, use the repository-root CMake
`audit-examples` target (configure with `cmake --preset qualification` first).
See [qualification status](../../../docs/candidate_status.md).
