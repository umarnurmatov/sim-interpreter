# Benchmarks

| System |
| ----- |
| Lenovo ThinkPad T14s Gen 3 |
| AMD Ryzen 7 PRO 6850U |
| Linux 7.3.5 |

Compiled with `Release` CMake config (see `./flags/CMakeLists.txt`).

Frequency locked to 4 GHz with `cpufreq`. CPU thread locked using `taskset`. Runs are managed with [hyperfine](https://github.com/sharkdp/hyperfine).  

MIPS parameter calculated based on number of guest-executed instruction per time unit.

JIT-version is tested with different `threshold` parameter.

![Guest instruction throughput by benchmark and executor, including JIT thresholds 0, 1, and 10](benchmark-results.svg)
