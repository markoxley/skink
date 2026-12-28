#!/usr/bin/env python3
# Copyright 2026 Mark Oxley. All rights reserved.
#
# Project: Skink — A self-hosted, statically-typed programming language
#          targeting LLVM IR, designed for systems programming with
#          modern ergonomics and a Go-inspired syntax.
#
# File:    bench/run_benchmarks.py
# Purpose: Build, execute, validate, aggregate, and archive deterministic
#          Skink-versus-C benchmark results with machine metadata.
# Author:  Mark Oxley
# Created: 2026
#
# SPDX-License-Identifier: MIT

"""Reproducible benchmark runner for the Skink performance remediation plan.

The runner compiles every ``bench/skink_*_bench.skink`` executable and every
``bench/c/*_bench.c`` reference executable, runs them in round-robin process
order, parses ``BENCH|name|ops|total_ns|checksum|live_object_delta|live_bytes_delta`` records, checks
that checksums are stable across repetitions, and writes a JSON artifact with
min/median/IQR statistics and machine/compiler metadata.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import platform
import re
import statistics
import subprocess
import sys
import time
from dataclasses import dataclass
from pathlib import Path
from typing import Iterable


ROOT = Path(__file__).resolve().parents[1]
BUILD_DIR = ROOT / "bench" / ".build"
RESULT_RE = re.compile(r"^BENCH\|([^|]+)\|(\d+)\|(\d+)\|(-?\d+)\|(-?\d+)\|(-?\d+)\s*$")


@dataclass(frozen=True)
class Executable:
    """One benchmark executable built from a Skink or C source file."""

    implementation: str
    source: Path
    binary: Path
    compile_command: list[str]


@dataclass(frozen=True)
class Sample:
    """One raw process-level sample for one benchmark name."""

    executable: str
    implementation: str
    name: str
    ops: int
    total_ns: int
    checksum: int
    live_delta: int
    live_bytes_delta: int
    repetition: int


def run_command(command: list[str], *, env: dict[str, str] | None = None) -> subprocess.CompletedProcess[str]:
    """Run a command and return its completed process with captured text output."""
    return subprocess.run(
        command,
        cwd=ROOT,
        env=env,
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        check=False,
    )


def compiler_version(command: list[str]) -> str:
    """Return the first line of a compiler version command, or an error string."""
    proc = run_command(command)
    text = (proc.stdout or proc.stderr).strip().splitlines()
    return text[0] if text else f"exit {proc.returncode}"


def file_sha256(path: Path) -> str:
    """Return the SHA-256 hex digest of a file, or 'missing'."""
    try:
        return hashlib.sha256(path.read_bytes()).hexdigest()
    except OSError:
        return "missing"


def git_dirty() -> bool:
    """Return whether the repository has uncommitted tracked or untracked changes."""
    proc = run_command(["git", "status", "--short"])
    return bool(proc.stdout.strip()) if proc.returncode == 0 else True


def git_commit() -> str:
    """Return the current repository commit, or 'unknown' outside a git checkout."""
    proc = run_command(["git", "rev-parse", "HEAD"])
    return proc.stdout.strip() if proc.returncode == 0 else "unknown"


def cpu_model() -> str:
    """Return a human-readable CPU model on Linux, with platform fallbacks."""
    try:
        for line in Path("/proc/cpuinfo").read_text(errors="replace").splitlines():
            if line.lower().startswith("model name"):
                return line.split(":", 1)[1].strip()
    except OSError:
        pass
    return platform.processor() or platform.machine()


def discover_executables(cc: str) -> list[Executable]:
    """Compile and return all benchmark executables, failing on the first build error."""
    BUILD_DIR.mkdir(parents=True, exist_ok=True)
    executables: list[Executable] = []
    env = os.environ.copy()
    env["SKINK_HOME"] = str(ROOT)

    for source in sorted((ROOT / "bench").glob("skink_*_bench.skink")):
        binary = BUILD_DIR / source.stem
        command = [str(ROOT / "skink"), "-o", str(binary), str(source)]
        proc = run_command(command, env=env)
        if proc.returncode != 0 or not binary.exists():
            raise RuntimeError(
                f"failed to compile {source}:\n{proc.stdout}\n{proc.stderr}"
            )
        executables.append(Executable("skink", source, binary, command))

    for source in sorted((ROOT / "bench" / "c").glob("*_bench.c")):
        binary = BUILD_DIR / source.stem
        command = [cc, "-O2", "-std=c11", "-march=native", "-Wall", "-Wextra", "-Werror", "-o", str(binary), str(source)]
        proc = run_command(command)
        if proc.returncode != 0 or not binary.exists():
            raise RuntimeError(
                f"failed to compile {source}:\n{proc.stdout}\n{proc.stderr}"
            )
        executables.append(Executable("c", source, binary, command))

    return executables


def parse_samples(output: str, executable: Executable, repetition: int) -> list[Sample]:
    """Parse machine-readable benchmark lines from one process invocation."""
    samples: list[Sample] = []
    for line in output.splitlines():
        match = RESULT_RE.match(line)
        if not match:
            continue
        name, ops, total_ns, checksum, live_delta, live_bytes_delta = match.groups()
        samples.append(
            Sample(
                executable=executable.binary.name,
                implementation=executable.implementation,
                name=name,
                ops=int(ops),
                total_ns=int(total_ns),
                checksum=int(checksum),
                live_delta=int(live_delta),
                live_bytes_delta=int(live_bytes_delta),
                repetition=repetition,
            )
        )
    return samples


def execute_round_robin(executables: Iterable[Executable], repetitions: int, warmups: int) -> list[Sample]:
    """Warm up, then run all benchmark executables in round-robin order."""
    samples: list[Sample] = []
    executable_list = list(executables)

    def run_one(executable: Executable, repetition: int) -> list[Sample]:
        proc = run_command([str(executable.binary)])
        if proc.returncode != 0:
            raise RuntimeError(
                f"benchmark executable failed: {executable.binary}\n"
                f"stdout:\n{proc.stdout}\nstderr:\n{proc.stderr}"
            )
        round_samples = parse_samples(proc.stdout, executable, repetition)
        if not round_samples:
            raise RuntimeError(f"no benchmark samples emitted by {executable.binary}")
        return round_samples

    for warmup in range(warmups):
        for executable in executable_list:
            run_one(executable, -1 - warmup)
    for repetition in range(repetitions):
        for executable in executable_list:
            samples.extend(run_one(executable, repetition))
    return samples


def quartiles(values: list[float]) -> tuple[float, float]:
    """Return conservative q1/q3 quartiles using medians of lower/upper halves."""
    ordered = sorted(values)
    n = len(ordered)
    if n < 2:
        return ordered[0], ordered[0]
    mid = n // 2
    lower = ordered[:mid]
    upper = ordered[mid:] if n % 2 == 0 else ordered[mid + 1 :]
    return statistics.median(lower), statistics.median(upper)


def workload_key(name: str) -> str:
    """Strip the implementation prefix from a benchmark name for comparison."""
    return name.split(".", 1)[1] if "." in name else name


def scaling_analysis(results: dict[str, object]) -> dict[str, object]:
    """Derive input-size scaling rows from benchmark names ending in a size.

    For scan-style workloads ops are already byte/element counts, so a linear
    implementation should have an approximately constant ns/op as size grows.
    The harness records numeric ratios rather than hiding noisy measurements
    behind a pass/fail label.
    """
    groups: dict[str, list[tuple[int, str]]] = {}
    suffix = re.compile(r"^(.*\.)([0-9]+)$")
    for name in results:
        match = suffix.match(name)
        if match:
            groups.setdefault(match.group(1), []).append((int(match.group(2)), name))

    scaling: dict[str, object] = {}
    for prefix, points in sorted(groups.items()):
        points.sort()
        if len(points) < 2:
            continue
        point_rows = [
            {
                "size": size,
                "benchmark": name,
                "ns_per_op_median": results[name]["ns_per_op"]["median"],
                "total_ns_median": results[name]["total_ns"]["median"],
            }
            for size, name in points
        ]
        transitions = []
        for before, after in zip(point_rows, point_rows[1:]):
            before_ns = float(before["ns_per_op_median"])
            after_ns = float(after["ns_per_op_median"])
            transitions.append(
                {
                    "from_size": before["size"],
                    "to_size": after["size"],
                    "size_ratio": after["size"] / before["size"],
                    "ns_per_op_ratio": after_ns / before_ns if before_ns > 0 else None,
                    "total_ns_ratio": after["total_ns_median"] / before["total_ns_median"]
                    if before["total_ns_median"] > 0
                    else None,
                }
            )
        scaling[prefix.rstrip(".")] = {"points": point_rows, "transitions": transitions}
    return scaling


def aggregate(samples: list[Sample]) -> tuple[dict[str, object], list[str]]:
    """Aggregate raw samples, validate stable checksums, and build comparison rows."""
    grouped: dict[tuple[str, str], list[Sample]] = {}
    for sample in samples:
        grouped.setdefault((sample.implementation, sample.name), []).append(sample)

    errors: list[str] = []
    results: dict[str, object] = {}
    medians: dict[str, dict[str, float]] = {}
    for (implementation, name), rows in sorted(grouped.items()):
        checksums = {row.checksum for row in rows}
        ops_values = {row.ops for row in rows}
        if len(checksums) != 1:
            errors.append(f"unstable checksum for {name}: {sorted(checksums)}")
        if len(ops_values) != 1:
            errors.append(f"unstable operation count for {name}: {sorted(ops_values)}")
        per_op = [row.total_ns / row.ops for row in rows if row.ops > 0]
        q1, q3 = quartiles(per_op)
        median = statistics.median(per_op)
        results[name] = {
            "implementation": implementation,
            "executable": rows[0].executable,
            "ops": rows[0].ops,
            "samples": len(rows),
            "checksum": rows[0].checksum,
            "checksum_stable": len(checksums) == 1,
            "ns_per_op": {
                "min": min(per_op),
                "q1": q1,
                "median": median,
                "q3": q3,
                "iqr": q3 - q1,
                "max": max(per_op),
            },
            "total_ns": {
                "min": min(row.total_ns for row in rows),
                "median": statistics.median(row.total_ns for row in rows),
                "max": max(row.total_ns for row in rows),
            },
            "live_delta": {
                "min": min(row.live_delta for row in rows),
                "median": statistics.median(row.live_delta for row in rows),
                "max": max(row.live_delta for row in rows),
            },
            "live_bytes_delta": {
                "min": min(row.live_bytes_delta for row in rows),
                "median": statistics.median(row.live_bytes_delta for row in rows),
                "max": max(row.live_bytes_delta for row in rows),
            },
        }
        medians.setdefault(workload_key(name), {})[implementation] = median

    comparisons: dict[str, object] = {}
    for workload, by_impl in sorted(medians.items()):
        if "skink" in by_impl and "c" in by_impl and by_impl["c"] > 0:
            comparisons[workload] = {
                "skink_median_ns_per_op": by_impl["skink"],
                "c_median_ns_per_op": by_impl["c"],
                "ratio_skink_over_c": by_impl["skink"] / by_impl["c"],
            }
            skink_name = "skink." + workload
            c_name = "c." + workload
            if skink_name in results and c_name in results:
                if results[skink_name]["checksum"] != results[c_name]["checksum"]:
                    errors.append(f"C/Skink checksum mismatch for {workload}")
                if results[skink_name]["ops"] != results[c_name]["ops"]:
                    errors.append(f"C/Skink operation-count mismatch for {workload}")
    return {"benchmarks": results, "comparisons": comparisons, "scaling": scaling_analysis(results)}, errors


def metadata(cc: str, repetitions: int, warmups: int, executables: list[Executable]) -> dict[str, object]:
    """Collect machine, compiler, repository, and harness metadata."""
    clang_version = compiler_version(["clang", "--version"])
    cc_version = compiler_version([cc, "--version"])
    return {
        "schema_version": 1,
        "created_unix": int(time.time()),
        "created_utc": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
        "repository": str(ROOT),
        "git_commit": git_commit(),
        "git_dirty": git_dirty(),
        "repetitions": repetitions,
        "warmup_repetitions": warmups,
        "machine": {
            "cpu_model": cpu_model(),
            "logical_cpus": os.cpu_count(),
            "platform": platform.platform(),
            "machine": platform.machine(),
        },
        "compilers": {
            "skink_binary": str(ROOT / "skink"),
            "skink_binary_sha256": file_sha256(ROOT / "skink"),
            "skink_optimization_flags": [],
            "clang": clang_version,
            "c_compiler": cc_version,
            "c_flags": "-O2 -std=c11 -march=native -Wall -Wextra -Werror",
        },
        "counter_semantics": "live_delta/live_bytes_delta count RC-managed allocations only; raw libc and foreign memory are excluded, and positive deltas can include objects still live at the measurement boundary",
        "runner": {
            "path": "bench/run_benchmarks.py",
            "sha256": file_sha256(ROOT / "bench" / "run_benchmarks.py"),
        },
        "sources": {
            executable.binary.name: {
                "path": str(executable.source.relative_to(ROOT)),
                "sha256": file_sha256(executable.source),
            }
            for executable in executables
        },
        "harness_gaps": [
            "C references cover representative indexing, parameter-call, concat, append-self, scanner, native-map, sort, base64, and matmul workloads; language/runtime-specific rows and JSON/template/autodiff currently have Skink-only baselines",
            "Studio scanner coverage reproduces the scanning shape in the compiler repository rather than importing the IDE repository",
            "thread-scaling rows are deferred until the tensor threading backend decision because current OpenMP pragmas are intentionally inert in normal builds",
        ],
    }


def compare_payloads(baseline: dict[str, object], current: dict[str, object]) -> dict[str, object]:
    """Compare current medians with a frozen baseline artifact.

    Ratios greater than 1.0 are slowdowns. The comparison is keyed by exact
    benchmark name and deliberately treats missing rows as structural
    regressions rather than silently dropping coverage.
    """
    old_rows = baseline.get("benchmarks", {})
    new_rows = current.get("benchmarks", {})
    rows: dict[str, object] = {}
    for name in sorted(set(old_rows) & set(new_rows)):
        old = float(old_rows[name]["ns_per_op"]["median"])
        new = float(new_rows[name]["ns_per_op"]["median"])
        ratio = new / old if old > 0 else None
        rows[name] = {
            "baseline_ns_per_op_median": old,
            "current_ns_per_op_median": new,
            "ratio": ratio,
            "delta_percent": (ratio - 1.0) * 100.0 if ratio is not None else None,
            "checksum_matches": old_rows[name].get("checksum") == new_rows[name].get("checksum"),
            "baseline_live_delta_median": old_rows[name].get("live_delta", {}).get("median"),
            "current_live_delta_median": new_rows[name].get("live_delta", {}).get("median"),
            "baseline_live_bytes_delta_median": old_rows[name].get("live_bytes_delta", {}).get("median"),
            "current_live_bytes_delta_median": new_rows[name].get("live_bytes_delta", {}).get("median"),
        }
    missing = sorted(set(old_rows) - set(new_rows))
    added = sorted(set(new_rows) - set(old_rows))
    checksum_mismatches = sorted(name for name, row in rows.items() if not row["checksum_matches"])
    regressions = sorted(
        (name for name, row in rows.items() if row["ratio"] is not None and row["ratio"] > 1.0),
        key=lambda name: rows[name]["ratio"],
        reverse=True,
    )
    return {
        "baseline_created_at": baseline.get("metadata", {}).get("created_utc"),
        "benchmarks": rows,
        "missing_in_current": missing,
        "added_in_current": added,
        "checksum_mismatches": checksum_mismatches,
        "regressions_by_ratio": regressions,
    }


def print_comparison(comparison: dict[str, object]) -> None:
    """Print the largest current-vs-baseline slowdowns and coverage changes."""
    rows = comparison["benchmarks"]
    regressions = comparison["regressions_by_ratio"]
    print(f"{'largest regressions':58} {'ratio':>8} {'delta%':>10}")
    for name in regressions[:15]:
        row = rows[name]
        print(f"{name:58} {row['ratio']:8.3f} {row['delta_percent']:10.1f}")
    if not regressions:
        print(f"{'(none)':58} {'1.000':>8} {'0.0':>10}")
    missing = comparison["missing_in_current"]
    added = comparison["added_in_current"]
    mismatches = comparison["checksum_mismatches"]
    print(f"comparison rows {len(rows)}; missing {len(missing)}; added {len(added)}; checksum mismatches {len(mismatches)}")


def load_json(path: Path) -> dict[str, object]:
    """Load one benchmark artifact."""
    return json.loads(path.read_text())


def self_test() -> None:
    """Exercise parsing and aggregation validation without compiling benchmarks."""
    exe = Executable("skink", ROOT / "bench" / "fixture.skink", Path("fixture"), [])
    rows = parse_samples("BENCH|skink.example|10|1000|42|3|300\n", exe, 0)
    assert len(rows) == 1
    assert rows[0].name == "skink.example"
    assert rows[0].ops == 10
    assert rows[0].total_ns == 1000
    repeated = rows + parse_samples("BENCH|skink.example|10|1200|42|3|300\n", exe, 1)
    aggregated, errors = aggregate(repeated)
    assert not errors
    row = aggregated["benchmarks"]["skink.example"]
    assert row["checksum"] == 42
    assert row["checksum_stable"] is True
    unstable = rows + parse_samples("BENCH|skink.example|10|1100|43|3|300\n", exe, 1)
    _, errors = aggregate(unstable)
    assert errors and "unstable checksum" in errors[0]
    baseline = {"metadata": {"created_utc": "baseline"}, "benchmarks": {"a": {"ns_per_op": {"median": 100.0}, "checksum": 7}, "b": {"ns_per_op": {"median": 50.0}}}}
    current = {"benchmarks": {"a": {"ns_per_op": {"median": 125.0}, "checksum": 7}, "c": {"ns_per_op": {"median": 10.0}}}}
    comparison = compare_payloads(baseline, current)
    assert comparison["benchmarks"]["a"]["ratio"] == 1.25
    assert comparison["missing_in_current"] == ["b"]
    assert comparison["added_in_current"] == ["c"]
    assert comparison["checksum_mismatches"] == []
    scaling_rows = {
        "skink.scan.10": {"ns_per_op": {"median": 1.0}, "total_ns": {"median": 10.0}},
        "skink.scan.20": {"ns_per_op": {"median": 2.0}, "total_ns": {"median": 40.0}},
    }
    scaling = scaling_analysis(scaling_rows)
    assert scaling["skink.scan"]["transitions"][0]["ns_per_op_ratio"] == 2.0


def write_json(path: Path, payload: dict[str, object]) -> None:
    """Write a formatted JSON artifact, creating its parent directory."""
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(payload, indent=2, sort_keys=True) + "\n")


def print_summary(payload: dict[str, object]) -> None:
    """Print a compact human-readable median/ns-op summary."""
    benchmarks = payload["benchmarks"]
    print(f"{'benchmark':58} {'median ns/op':>14} {'liveΔobj':>10} {'liveΔB':>12}")
    for name, row in sorted(benchmarks.items()):
        median = row["ns_per_op"]["median"]
        live = row["live_delta"]["median"]
        live_bytes = row["live_bytes_delta"]["median"]
        print(f"{name:58} {median:14.3f} {live:10.0f} {live_bytes:12.0f}")


def parse_args(argv: list[str]) -> argparse.Namespace:
    """Parse command-line arguments."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--reps", type=int, default=3, help="measured round-robin repetitions per executable")
    parser.add_argument("--warmups", type=int, default=1, help="unmeasured warmup rounds before measurement")
    parser.add_argument("--cc", default=os.environ.get("CC", "clang"), help="C compiler command")
    parser.add_argument("--out", type=Path, default=None, help="JSON output artifact path")
    parser.add_argument("--quiet", action="store_true", help="suppress the human-readable summary")
    parser.add_argument("--self-test", action="store_true", help="run parser/aggregation self-checks and exit")
    parser.add_argument("--compare", type=Path, default=None, help="frozen baseline artifact to compare against")
    parser.add_argument("--max-regression-percent", type=float, default=None, help="fail if any compared row regresses by more than this percentage")
    parser.add_argument("--force", action="store_true", help="overwrite an existing baseline output artifact")
    return parser.parse_args(argv)


def main(argv: list[str]) -> int:
    """Build, run, validate, aggregate, and archive all benchmark executables."""
    args = parse_args(argv)
    if args.self_test:
        self_test()
        print("benchmark harness self-test passed")
        return 0
    if args.reps < 1:
        print("--reps must be at least 1", file=sys.stderr)
        return 2
    if args.warmups < 0:
        print("--warmups must be non-negative", file=sys.stderr)
        return 2
    # Resolve the output artifact path before building or running anything so
    # that protected-path refusals are fast and never execute the corpus.
    # Default runs produce ephemeral evidence under bench/results/. Writing
    # anything into bench/baselines/ — creating OR overwriting — always
    # requires --force, so an accidental default or misdirected run can never
    # freeze noise as a baseline. This protection is path-based and therefore
    # independent of the current git commit: the previous commit-keyed guard
    # silently stopped protecting every baseline as soon as HEAD advanced.
    commit = git_commit()[:12]
    out = args.out
    if out is None:
        out = ROOT / "bench" / "results" / f"current-{commit}.json"
    if not out.is_absolute():
        out = ROOT / out
    baselines_dir = (ROOT / "bench" / "baselines").resolve()
    try:
        out.resolve().relative_to(baselines_dir)
        in_baselines = True
    except ValueError:
        in_baselines = False
    if in_baselines and not args.force:
        print(
            f"refusing to write frozen baseline {out}; pass --force to freeze or refreeze a baseline deliberately",
            file=sys.stderr,
        )
        return 2
    # An explicit --out naming a file that already exists is never silently
    # overwritten either: overwriting evidence or comparison artifacts is a
    # deliberate act requiring --force. The ephemeral default path under
    # bench/results/ is exempt — it is the scratch location for ordinary
    # runs and is freely regenerated.
    results_dir = (ROOT / "bench" / "results").resolve()
    try:
        out.resolve().relative_to(results_dir)
        in_results = True
    except ValueError:
        in_results = False
    if not in_baselines and not in_results and out.exists() and not args.force:
        print(
            f"refusing to overwrite existing output {out}; pass --force or choose a fresh path",
            file=sys.stderr,
        )
        return 2

    executables = discover_executables(args.cc)
    samples = execute_round_robin(executables, args.reps, args.warmups)
    aggregated, errors = aggregate(samples)
    payload: dict[str, object] = {
        "metadata": metadata(args.cc, args.reps, args.warmups, executables),
        **aggregated,
    }
    comparison = None
    if args.compare is not None:
        comparison = compare_payloads(load_json(args.compare), payload)
        comparison["max_regression_percent"] = args.max_regression_percent
        payload["comparison"] = comparison
        if comparison["missing_in_current"]:
            errors.append("benchmark rows missing relative to baseline: " + ", ".join(comparison["missing_in_current"]))
        if comparison["checksum_mismatches"]:
            errors.append("benchmark checksums differ from baseline: " + ", ".join(comparison["checksum_mismatches"]))
        if args.max_regression_percent is not None:
            # C reference rows remain useful machine-noise controls, but the
            # regression gate is for Skink implementation rows only.
            exceeded = [
                name
                for name in comparison["regressions_by_ratio"]
                if name.startswith("skink.")
                and comparison["benchmarks"][name]["delta_percent"] > args.max_regression_percent
            ]
            if exceeded:
                errors.append("regression threshold exceeded: " + ", ".join(exceeded[:10]))
    if errors:
        payload["validation_errors"] = errors

    write_json(out, payload)
    if not args.quiet:
        print_summary(payload)
        if comparison is not None:
            print_comparison(comparison)
    print(f"wrote {out}")

    if errors:
        for error in errors:
            print(f"validation error: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
