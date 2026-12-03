#!/usr/bin/env python3

import json
import os
import shlex
import subprocess
import tempfile
from concurrent.futures import ThreadPoolExecutor
from contextlib import ExitStack, contextmanager
from pathlib import Path


MODES = {
    "int": ["--mode=int"],
    "int-cached": ["--mode=int-cached"],
    "thread": ["--mode=thread"],
    **{f"jit-{n}": ["--mode=jit", f"--threshold={n}"] for n in (0, 1, 10)},
}
BENCHMARK_DIR = Path(__file__).resolve().parent
PROJECT_DIR = BENCHMARK_DIR.parent
BUILD_DIR = PROJECT_DIR / "build"
CPU_FREQUENCY_KHZ = 4_000_000


def set_frequency(path, khz):
    value = f"{khz}\n"
    if os.access(path, os.W_OK):
        path.write_text(value)
    else:
        subprocess.run(["sudo", "tee", str(path)], input=value, text=True,
                       stdout=subprocess.DEVNULL, check=True)


@contextmanager
def lock_frequency(cpus):
    seen = set()
    with ExitStack() as restore:
        for cpu in cpus:
            directory = Path(f"/sys/devices/system/cpu/cpu{cpu}")
            policy = (directory / "cpufreq").resolve()
            if policy in seen:
                continue
            seen.add(policy)

            minimum = policy / "scaling_min_freq"
            maximum = policy / "scaling_max_freq"
            low, high = int(minimum.read_text()), int(maximum.read_text())
            limits = [(minimum, low), (maximum, high)]
            if CPU_FREQUENCY_KHZ > high:
                limits.reverse()
            for path, previous in limits:
                if previous != CPU_FREQUENCY_KHZ:
                    set_frequency(path, CPU_FREQUENCY_KHZ)
                    restore.callback(set_frequency, path, previous)
        yield


def assemble(listing, directory):
    elf = directory / f"{listing.stem}.o"
    subprocess.run(
        ["ruby", "-I", str(BUILD_DIR / "src" / "elfio_ext"),
         str(PROJECT_DIR / "as.rb"), str(listing), str(elf)],
        check=True,
    )
    return elf


def benchmark(listing, elf, cpu):
    pin = ["taskset", "-c", str(cpu)]
    commands = [
        [str(BUILD_DIR / "sim.x"), *args, str(elf)] for args in MODES.values()
    ]
    instruction_counts = []
    for command in commands:
        counted = subprocess.run(
            [*pin, *command, "--instr-count"],
            check=True,
            stdout=subprocess.PIPE,
            text=True,
        )
        _, separator, count = counted.stdout.rpartition("\ninstructions: ")
        if not separator:
            raise RuntimeError(f"Missing instruction count for {command[1]}")
        instruction_counts.append(int(count))

    export = elf.with_suffix(".json")
    subprocess.run(
        [*pin, "hyperfine", "-w", "3", "-r", "25", "--export-json", str(export),
         *map(shlex.join, commands)],
        check=True,
        stdout=subprocess.DEVNULL,
    )
    results = json.loads(export.read_text(encoding="utf-8"))["results"]

    modes = {}
    for mode, instructions, result in zip(MODES, instruction_counts, results):
        if "mean" in result:
            mean_seconds = result["mean"]
        else:
            mean_seconds = result["summary"]["time_wall_clock"]["mean"]
        modes[mode] = {
            "instructions": instructions,
            "mean_seconds": mean_seconds,
            "mips": instructions / (mean_seconds * 1_000_000),
        }
    return {
        "benchmark": listing.name,
        "cpu": cpu,
        "modes": modes,
    }


def print_report(report):
    name = report["benchmark"]
    cpu = report["cpu"]
    print(f"{name} (CPU {cpu})")
    print(f"{'mode':<10} {'instructions':>12} {'mean (s)':>12} {'MIPS':>12}")
    for mode, result in report["modes"].items():
        print(
            f"{mode:<10} {result['instructions']:12d} "
            f"{result['mean_seconds']:12.6g} {result['mips']:12.6g}"
        )
    print(flush=True)


def main():
    listings = sorted(BENCHMARK_DIR.glob("*.S"))
    reports = []
    with tempfile.TemporaryDirectory() as directory:
        elfs = [assemble(listing, Path(directory)) for listing in listings]
        cpus = range(4, 4 + len(listings))
        with lock_frequency(cpus), ThreadPoolExecutor(len(listings)) as pool:
            for report in pool.map(benchmark, listings, elfs, cpus):
                reports.append(report)
                print_report(report)

    output = BENCHMARK_DIR / "benchmark-results.json"
    output.write_text(json.dumps(reports, indent=2) + "\n", encoding="utf-8")
    print(f"Saved report to {output}")


if __name__ == "__main__":
    main()
