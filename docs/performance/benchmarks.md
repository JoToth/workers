
# Benchmarks – Virtual Worker Model

The π (Leibniz) and e (Euler) examples demonstrate how the library handles
large numbers of logical tasks mapped onto a limited number of OS threads.

## Design

- Virtual workers = logical partitions of work
- OS threads = managed by Workers::Worker::ThreadPool
- Mapping = modulo distribution or preferred worker routing

## π – Leibniz Series

π/4 = Σ (-1)^k / (2k+1)

The benchmark uses strided term assignment:
k = worker_id + iteration * V

This partitions terms independently; aggregation and scheduling still have
coordination overhead.

## e – Euler Series

e = Σ 1/n!

The example distributes strided terms and computes the inverse factorial
from scratch for each term. It emits progress during execution; this is a
long-running exploratory workload, not an efficient numerical algorithm.

## Build

```sh
cmake --preset bench
cmake --build --preset bench --parallel 16
```

The executables are `build/bench/out/benchmarks/workers_bench_pi_leibniz_virtual_workers`
and `build/bench/out/benchmarks/workers_bench_e_euler_virtual_workers`.
The optional `WORKERS_USE_BOOST_MP` flag enables the multiprecision example
path. These are exploratory workloads, not regression tests or validated
throughput/scale claims. See the [installed benchmark](../performance.md) for
the fixed measurement contract.
