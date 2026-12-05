#!/bin/bash
# Copyright 2026 Mark Oxley. All rights reserved.
#
# Project: Skink — A self-hosted, statically-typed programming language
#          targeting LLVM IR, designed for systems programming with
#          modern ergonomics and a Go-inspired syntax.
#
# File:    tests/compile_samples_test.sh
# Purpose: Regression test that every samples/*.skink program compiles.
#          Safe non-interactive samples are also executed; network servers,
#          hardware examples, benchmarks, and interactive UI samples are
#          compile-only because they require external services/devices or
#          do not terminate unattended.
# Author:  Mark Oxley
# Created: 2026
#
# SPDX-License-Identifier: MIT
#
# See the LICENSE file in the repository root for the full license text.

set -u -o pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
TMPDIR_SAMPLES="$(mktemp -d /tmp/skink_sample_test.XXXXXX)"
trap 'rm -rf "$TMPDIR_SAMPLES"' EXIT

export REPO_ROOT TMPDIR_SAMPLES
export SKINK_HOME="$REPO_ROOT/std"
export SDL_VIDEODRIVER="${SDL_VIDEODRIVER:-dummy}"

if [[ ! -x "$REPO_ROOT/skink" ]]; then
    echo "SKIP compile_samples (./skink not built)"
    exit 0
fi

compile_one() {
    sample="$1"
    base="$(basename "$sample" .skink)"
    bin="$TMPDIR_SAMPLES/$base"
    log="$TMPDIR_SAMPLES/$base.compile.log"
    if timeout 120 "$REPO_ROOT/skink" -o "$bin" "$sample" >"$log" 2>&1; then
        echo "PASS compile sample $base"
        return 0
    fi
    echo "FAIL compile sample $base"
    sed -n '1,8p' "$log" | sed 's/^/  /'
    return 1
}
export -f compile_one

echo "Compiling samples..."
if ! find "$REPO_ROOT/samples" -maxdepth 1 -type f -name '*.skink' -print0 |
        sort -z |
        xargs -0 -n 1 -P "${SAMPLE_COMPILE_JOBS:-4}" bash -c 'compile_one "$1"' _; then
    echo "FAIL compile_samples: one or more samples did not compile" >&2
    exit 1
fi

# Conservative unattended-run whitelist. These samples use embedded data or
# temporary files and terminate without network servers, hardware, interactive
# UI, or lengthy benchmark work.
safe_samples=(
    base64_encoding
    csv_processing
    file_io
    graph_compute
    hashmap_usage
    json_parsing
    logic
    math_functions
    nlp_processing
    path_operations
    random_numbers
    reflect_demo
    regex_matching
    repo_stats
    sort_examples
    streaming
    xml_parsing
    yaml_config
)

run_fail=0
run_count=0
for base in "${safe_samples[@]}"; do
    bin="$TMPDIR_SAMPLES/$base"
    [[ -x "$bin" ]] || continue
    if timeout 60 "$bin" >"$TMPDIR_SAMPLES/$base.run.log" 2>&1; then
        echo "PASS run sample $base"
    else
        rc=$?
        echo "FAIL run sample $base (exit $rc)"
        sed -n '1,8p' "$TMPDIR_SAMPLES/$base.run.log" | sed 's/^/  /'
        run_fail=1
    fi
    run_count=$((run_count + 1))
done

if [[ $run_count -eq 0 ]]; then
    echo "FAIL compile_samples: no safe sample binaries were available to run" >&2
    exit 1
fi
if [[ $run_fail -ne 0 ]]; then
    exit 1
fi

echo "PASS compile_samples (${#safe_samples[@]} safe-run candidates checked)"
