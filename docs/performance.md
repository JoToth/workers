# Performance notes

Workers targets low-latency execution.

## Recommendations

- Use sticky scheduling (`submit_to`) for cache locality when tasks share state.
- Prefer short tasks. If tasks block, consider a separate pool.
- Enable thread pinning if your environment allows it and you benefit from locality.

## Measuring

For meaningful latency numbers, measure:
- enqueue latency
- start latency
- completion latency
under realistic contention.

Stress tests are a correctness tool; they are not a benchmark.
