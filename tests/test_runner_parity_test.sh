#!/bin/bash
# Copyright 2026 Mark Oxley. All rights reserved.
#
# Project: Skink — A self-hosted, statically-typed programming language
#          targeting LLVM IR, designed for systems programming with
#          modern ergonomics and a Go-inspired syntax.
#
# File:    tests/test_runner_parity_test.sh
# Purpose: Regression tests for skink -t/run_tests.sh parity: generated
#          harness tests, standalone module-main tests, and nested std
#          package tests must all run through the compiler's test runner;
#          run_tests.sh failure excerpts must name failing Test*
#          functions rather than truncating them away.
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
    echo "FAIL test_runner_parity: $*" >&2
    exit 1
}

[[ -x ./skink ]] || fail "./skink is required for runner parity tests"

# A conventional pub fn Test* suite exercises generated-main imports.
out="$(SKINK_HOME="$REPO_ROOT/std" ./skink -t std/base64_test.skink 2>&1)" \
    || fail "base64 generated-harness test failed: $out"
grep -q 'PASS std/base64_test.skink' <<<"$out" \
    || fail "base64 generated-harness test did not report PASS: $out"

# A module-main regression program must be compiled directly rather than
# wrapped in a second main (the old skink_test.sh behavior).
out="$(SKINK_HOME="$REPO_ROOT/std" ./skink -t std/json_test_marshal_string.skink 2>&1)" \
    || fail "module-main test failed: $out"
grep -q 'PASS std/json_test_marshal_string.skink' <<<"$out" \
    || fail "module-main test did not report PASS: $out"

# Nested standard-library packages must import through their canonical
# std/web/... path rather than an unqualified basename.
out="$(SKINK_HOME="$REPO_ROOT/std" ./skink -t std/web/web_test.skink 2>&1)" \
    || fail "nested web test failed: $out"
grep -q 'PASS std/web/web_test.skink' <<<"$out" \
    || fail "nested web test did not report PASS: $out"

# Harness-provisioned integration tests must not fail merely because an
# editor or direct `skink -t` invocation discovers them without supplying
# their special platform/environment. They compile standalone, print SKIP,
# and exit successfully; their companion shell harnesses remain responsible
# for exercising the real Windows/PostgreSQL behavior.
case "$(uname -s)" in
    MINGW*|MSYS*|CYGWIN*) ;;
    *)
        out="$(SKINK_HOME="$REPO_ROOT/std" ./skink -t tests/win_signal_test.skink 2>&1)" \
            || fail "direct Windows-signal discovery run failed: $out"
        grep -q 'SKIP win_signal_test' <<<"$out" \
            || fail "direct Windows-signal discovery run did not skip: $out"
        ;;
esac
out="$(env -u SKINK_PG_LIVE_DSN SKINK_HOME="$REPO_ROOT/std" ./skink -t tests/pg_live_test.skink 2>&1)" \
    || fail "direct PostgreSQL discovery run failed: $out"
grep -q 'SKIP pg_live_test' <<<"$out" \
    || fail "direct PostgreSQL discovery run did not skip: $out"

# Directory discovery is recursive and uses the same broad '*_test*.skink'
# pattern as run_tests.sh.
grep -q "name '\*_test\*\.skink'" skink_test.sh \
    || fail "skink_test.sh does not use the broad test-file pattern"
grep -q 'run_tree "$TARGET"' skink_test.sh \
    || fail "skink_test.sh directory targets are not recursive"

# Runtime failure reporting must surface the generated harness's FAIL
# Test* lines: those lines print after all tests finish, so the old
# head-only excerpt often hid which function failed.
grep -Fq "grep '^FAIL Test'" run_tests.sh \
    || fail "run_tests.sh does not surface failing test-function names"

echo "PASS test_runner_parity"
