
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

This ensures:
- No contention
- Deterministic reduction
- Cache-local computation

## e – Euler Series

e = Σ 1/n!

The benchmark distributes term ranges across workers and aggregates results.

## Scaling Expectations

Performance scales with:
- CPU core count
- Cache locality
- Chunk size tuning

These workloads are intended for performance experimentation, not unit testing.
