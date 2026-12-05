#!/bin/bash
# Copyright 2026 Mark Oxley. All rights reserved.
#
# Project: Skink — A self-hosted, statically-typed programming language
#          targeting LLVM IR, designed for systems programming with
#          modern ergonomics and a Go-inspired syntax.
#
# File:    tests/coverage_infrastructure_test.sh
# Purpose: Regression tests for coverage and bootstrap infrastructure:
#          run_tests.sh must instrument with -cov only in coverage mode,
#          write mergeable per-suite data, invoke skinkcov with LCOV and a
#          ratchet, and the Makefile must use a pinned stage-0 compiler.
# Author:  Mark Oxley
# Created: 2026
#
# SPDX-License-Identifier: MIT
#
# See the LICENSE file in the repository root for the full license text.

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
cd "$REPO_ROOT"

fail() {
    echo "FAIL coverage_infrastructure: $*" >&2
    exit 1
}

[[ -f stage0.version ]] || fail "stage0.version pin is missing"
grep -Eq '^[0-9]+\.[0-9]+\.[0-9]+$' stage0.version \
    || fail "stage0.version is not a numeric release version"
grep -q 'STAGE0      ?= ./stage0/skink' Makefile \
    || fail "Makefile does not default to the pinned stage0 binary"
grep -q 'Downloading pinned stage-0 compiler' Makefile \
    || fail "Makefile lacks pinned stage0 download logic"
grep -q 'STAGE0_PREREQ' Makefile \
    || fail "compiler build does not depend on pinned stage0"

# std/ is canonical: the runner and compiler build use the same modules and
# runtime that install/release ship.
grep -q 'SKINK_HOME="$SCRIPT_DIR/std"' run_tests.sh \
    || fail "run_tests.sh does not use canonical ./std as SKINK_HOME"
grep -q 'SKINK_HOME=$(CURDIR)/std' Makefile \
    || fail "Makefile does not build against canonical ./std"

# Coverage instrumentation is opt-in and produces stable artifacts that the
# multi-input skinkcov tool can merge.
grep -q '${SKINK_COV:-0}' run_tests.sh \
    || fail "run_tests.sh does not gate coverage on explicit SKINK_COV=1"
grep -q 'COV_ARGS=(-cov)' run_tests.sh \
    || fail "run_tests.sh does not pass -cov in coverage mode"
grep -q 'SKINK_COV_OUT="$cov_file"' run_tests.sh \
    || fail "run_tests.sh does not write per-suite coverage files"
grep -q -- '-lcov "$COVERAGE_DIR/coverage.info"' run_tests.sh \
    || fail "run_tests.sh does not emit merged LCOV coverage"
grep -q 'coverage-baseline.txt' run_tests.sh \
    || fail "coverage ratchet file is not wired into run_tests.sh"
grep -q '^coverage:' Makefile || fail "Makefile lacks coverage target"
grep -q '^test-fuzz:' Makefile || fail "Makefile lacks test-fuzz target"
[[ -f coverage-baseline.txt ]] || fail "coverage-baseline.txt is missing"

# The skinkcov sibling implementation must expose the multi-input/threshold
# interface the runner depends on. This is a static cross-repo contract test;
# tools/skinkcov has its own behavioral suite.
SKINKCOV_SRC="$REPO_ROOT/../tools/skinkcov/skinkcov.skink"
if [[ -f "$SKINKCOV_SRC" ]]; then
    grep -q '\-min PCT' "$SKINKCOV_SRC" \
        || fail "skinkcov does not implement the -min threshold contract"
    grep -q 'directories (scanned for' "$SKINKCOV_SRC" \
        || fail "skinkcov does not implement directory input merging"
fi

echo "PASS coverage_infrastructure"
