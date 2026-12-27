#!/bin/sh
# Copyright 2026 Mark Oxley. All rights reserved.
#
# Project: Skink — A self-hosted, statically-typed programming language
#          targeting LLVM IR, designed for systems programming with
#          modern ergonomics and a Go-inspired syntax.
#
# File:    tests/benchmark_harness_test.sh
# Purpose: Fast smoke test for the benchmark harness parser/aggregation
#          logic and for the frozen baseline artifact schema. This test does
#          not re-run the full benchmark corpus during the normal test suite;
#          bench/run_benchmarks.py is the end-to-end runner.
# Author:  Mark Oxley
# Created: 2026
#
# SPDX-License-Identifier: MIT

set -eu

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$SCRIPT_DIR"

python3 - <<'PY'
"""Check benchmark runner Python syntax without writing cache files."""
with open("bench/run_benchmarks.py", encoding="utf-8") as handle:
    compile(handle.read(), "bench/run_benchmarks.py", "exec")
PY
python3 bench/run_benchmarks.py --self-test >/dev/null

baseline=$(ls bench/baselines/baseline-*.json 2>/dev/null | sort | tail -1 || true)
if [ -z "$baseline" ]; then
    echo "FAIL benchmark harness: no frozen baseline artifact" >&2
    exit 1
fi

# Frozen-baseline protection must be path-based and fail fast, before the
# runner compiles or executes any benchmark. Two probes cover both failure
# modes: overwriting an existing baseline, and creating a brand-new baseline
# artifact without --force (the mode that fired after HEAD advanced past the
# commit originally frozen into the baseline filename).
guard_err=$(mktemp)
if python3 bench/run_benchmarks.py --reps 1 --out "$baseline" >/dev/null 2>"$guard_err"; then
    echo "FAIL benchmark harness: overwrite of existing frozen baseline was not refused" >&2
    rm -f "$guard_err"
    exit 1
fi
if ! grep -q "refusing to write frozen baseline" "$guard_err"; then
    echo "FAIL benchmark harness: missing frozen-baseline refusal diagnostic" >&2
    cat "$guard_err" >&2
    rm -f "$guard_err"
    exit 1
fi
if python3 bench/run_benchmarks.py --reps 1 --out bench/baselines/baseline-probe-nonexistent.json >/dev/null 2>"$guard_err"; then
    echo "FAIL benchmark harness: creation of a new baseline without --force was not refused" >&2
    rm -f "$guard_err"
    exit 1
fi
if ! grep -q "refusing to write frozen baseline" "$guard_err"; then
    echo "FAIL benchmark harness: missing new-baseline refusal diagnostic" >&2
    cat "$guard_err" >&2
    rm -f "$guard_err"
    exit 1
fi
if [ -e bench/baselines/baseline-probe-nonexistent.json ]; then
    echo "FAIL benchmark harness: refused probe left a baseline artifact behind" >&2
    rm -f "$guard_err"
    exit 1
fi
rm -f "$guard_err"

python3 - "$baseline" <<'PY'
"""Validate required benchmark baseline schema fields."""
import json
import sys

path = sys.argv[1]
with open(path, encoding="utf-8") as handle:
    payload = json.load(handle)
required_top = {"metadata", "benchmarks", "comparisons", "scaling"}
missing = required_top - set(payload)
if missing:
    raise SystemExit(f"baseline missing top-level keys: {sorted(missing)}")
if not payload["benchmarks"]:
    raise SystemExit("baseline contains no benchmark rows")
for name, row in payload["benchmarks"].items():
    for key in ("implementation", "ops", "checksum", "checksum_stable", "ns_per_op", "live_delta", "live_bytes_delta"):
        if key not in row:
            raise SystemExit(f"{name} missing {key}")
    if row["ops"] <= 0:
        raise SystemExit(f"{name} has non-positive operation count")
    if not row["checksum_stable"]:
        raise SystemExit(f"{name} has unstable checksum")
print(f"PASS benchmark harness baseline schema ({len(payload['benchmarks'])} rows)")
PY
