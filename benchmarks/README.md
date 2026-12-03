# Benchmarks

Lenovo ThinkPad T14s Gen 3 · AMD Ryzen 7 PRO 6850U (8 cores, 16 threads) · Linux x86-64.

Four benchmarks run in parallel, one pinned to each logical CPU from 4 to 7, with both frequency limits set to 4 GHz. Hyperfine runs 3 warmups and 25 timed runs per configuration. Guest instructions are counted in a separate run.

JIT had the highest throughput on all four benchmarks. Each group shows millions of guest instructions per second (MIPS) for the six configurations.

![Guest instruction throughput by benchmark and executor, including JIT thresholds 0, 1, and 10](benchmark-results.svg)
