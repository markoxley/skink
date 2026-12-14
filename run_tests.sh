#!/bin/bash
# Copyright 2026 Mark Oxley. All rights reserved.
#
# Project: Skink — A self-hosted, statically-typed programming language
#          targeting LLVM IR, designed for systems programming with
#          modern ergonomics and a Go-inspired syntax.
#
# File:    run_tests.sh
# Purpose: Comprehensive test runner for the self-hosted skink-pure compiler.
# Author:  Mark Oxley
# Created: 2026
#
# SPDX-License-Identifier: MIT
#
# See the LICENSE file in the repository root for the full license text.

# Comprehensive test runner for the self-hosted skink-pure compiler.
# Compiles and runs each *_test.skink file in std/, reporting results.

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
# std/ is the canonical SKINK_HOME layout: modules live directly in it and
# its runtime/ subdirectory supplies the C runtime. This matches installed
# trees exactly, so the suite no longer exercises a repo-only duplicate.
SKINK_HOME="$SCRIPT_DIR/std"
SKINK_BIN="${SKINK:-$SCRIPT_DIR/skink}"
export SKINK_HOME SKINK_BIN
# Private results dir via mktemp: the previous fixed /tmp path could be
# pre-created by another user (results clobbered or binaries swapped)
# and rm -rf on a shared path is a footgun (VULN-23).
RESULTS_DIR="$(mktemp -d /tmp/skink_test_results.XXXXXX)"

# Sanitizer mode selection. VALGRIND=1 runs each test binary under valgrind;
# ASAN=1 compiles every binary (tests and book examples) with clang's
# AddressSanitizer + LeakSanitizer via SKINK_CLANG_FLAGS, which the compiler
# driver appends to its clang invocation. ASAN binaries report leaks/UAF by
# exiting non-zero, which the harness counts as a runtime failure.
if [ "${ASAN:-0}" = "1" ]; then
    export SKINK_CLANG_FLAGS="-fsanitize=address -fno-omit-frame-pointer -g"
    export ASAN_OPTIONS="${ASAN_OPTIONS:-detect_leaks=1}"
    echo "ASAN mode: compiling tests with -fsanitize=address (LeakSanitizer on)"
elif [ "${VALGRIND:-0}" = "1" ]; then
    echo "VALGRIND mode: running test binaries under valgrind"
fi

# Coverage mode. SKINK_COV=1 compiles each suite with the compiler's -cov
# instrumentation. The runtime writes one .skinkcov file per suite into a
# stable repository-local raw directory; after the suite finishes, skinkcov
# merges them into summary and LCOV reports. Keeping the output in the repo
# (rather than the temporary results directory) makes coverage inspectable
# after the run and gives CI a stable artifact path.
COV_ARGS=()
COVERAGE_DIR="${SKINK_COVERAGE_DIR:-$SCRIPT_DIR/coverage}"
COVERAGE_RAW="$COVERAGE_DIR/raw"
# Instrumented compiles run the extra coverage pre-pass and emit more IR;
# the largest suites need more than the normal 240s budget.
COMPILE_TIMEOUT=240
cov_fail=0
if [ "${SKINK_COV:-0}" = "1" ]; then
    COV_ARGS=(-cov)
    COMPILE_TIMEOUT="${SKINK_COV_COMPILE_TIMEOUT:-600}"
    mkdir -p "$COVERAGE_RAW"
    rm -f "$COVERAGE_RAW"/*.skinkcov
    echo "Coverage mode: instrumenting tests into $COVERAGE_RAW"
fi

pass=0
fail=0
skip=0
compile_fail=0
total_tests=0
total_failures=0

# Get all test files from the chosen SKINK_HOME, scanning subdirectories.
# Match both the standard "<name>_test.skink" pattern and standalone tests
# such as "json_test_marshal_string.skink" (which carry _test in the middle).
test_files=$(find "$SKINK_HOME" -type f -name '*_test*.skink' ! -path '*/runtime/*' | sort)

for test_file in $test_files; do
    base=$(basename "$test_file" .skink)
    # Display label includes the path relative to std/ so subdirectory tests
    # (e.g. web/web_test) are distinguishable in the output.
    rel_to_std=$(echo "$test_file" | sed "s|^$SKINK_HOME/||")
    label="${rel_to_std%.skink}"
    # Filesystem-safe slug used for result file names (unique per path).
    slug=$(echo "$label" | tr '/' '_')
    cov_file="$COVERAGE_RAW/${slug}.skinkcov"

    # Detect the module declaration. Standalone tests declare `module main`
    # and provide their own `fn main()`; they are compiled and run directly.
    module_name=$(grep -m1 '^module ' "$test_file" | awk '{print $2}')

    if [ "$module_name" = "main" ]; then
        # Standalone test program: compile and run directly.
        compile_output=$(SKINK_HOME="$SKINK_HOME" timeout "$COMPILE_TIMEOUT" "$SKINK_BIN" "${COV_ARGS[@]}" -o "$RESULTS_DIR/${slug}_bin" "$test_file" 2>&1)
        compile_rc=$?
        if [ $compile_rc -ne 0 ]; then
            compile_fail=$((compile_fail + 1))
            echo "FAIL $label (compile error)"
            echo "$compile_output" | head -5 | sed 's/^/  /'
            continue
        fi
        if [ "${VALGRIND:-0}" = "1" ]; then
            test_output=$(SKINK_COV_OUT="$cov_file" timeout 60 valgrind --error-exitcode=42 --leak-check=full --show-leak-kinds=definite,possible "$RESULTS_DIR/${slug}_bin" 2>&1)
        elif [ "${ASAN:-0}" = "1" ]; then
            # ASAN-instrumented binaries run slower; give them the same
            # headroom valgrind gets.
            test_output=$(SKINK_COV_OUT="$cov_file" timeout 60 "$RESULTS_DIR/${slug}_bin" 2>&1)
        else
            test_output=$(SKINK_COV_OUT="$cov_file" timeout 60 "$RESULTS_DIR/${slug}_bin" 2>&1)
        fi
        test_rc=$?
        rm -f "$RESULTS_DIR/${slug}_bin"
        total_tests=$((total_tests + 1))
        if [ $test_rc -eq 0 ]; then
            pass=$((pass + 1))
            echo "PASS $label (1 test)"
        else
            fail=$((fail + 1))
            total_failures=$((total_failures + 1))
            echo "FAIL $label (runtime failure)"
            echo "$test_output" | head -10 | sed 's/^/  /'
        fi
        continue
    fi

    # Module name is the file name without _test suffix and without path
    module_name="${base%_test}_test"

    # Get all Test* function names from the test file
    test_fns=$(grep -oP '^pub fn (Test\w+)' "$test_file" | sed 's/pub fn //')
    if [ -z "$test_fns" ]; then
        skip=$((skip + 1))
        echo "SKIP $label (no test functions)"
        continue
    fi

    # Generate test main
    main_file="$RESULTS_DIR/${slug}_main.skink"
    # Determine the import path for the test module, relative to std/.
    # e.g. std/web/web_test.skink -> "std/web/web_test"
    import_path="std/${rel_to_std%.skink}"

    {
        echo 'module main'
        echo 'import "std/testing"'
        echo "import \"${import_path}\""
        echo ''
        for fn in $test_fns; do
            # Named wrappers (not inline closures) keep the suite module
            # reference in a plain function body — the checker's
            # unused-import analysis does not scan fn literals.
            echo "fn __run_${fn}() {"
            echo "    ${module_name}.${fn}()"
            echo '}'
        done
        echo 'fn main() -> int {'
        echo '    passed := true'
        echo '    var results []string'
        for fn in $test_fns; do
            echo '    {'
            echo '        testing.Reset()'
            echo "        testing.RunProtected(__run_${fn})"
            echo '        if testing.Failed() {'
            echo '            passed = false'
            echo "            results = append(results, \"FAIL ${fn}\")"
            echo '        } else {'
            echo "            results = append(results, \"PASS ${fn}\")"
            echo '        }'
            echo '    }'
            total_tests=$((total_tests + 1))
        done
        # Per-test results print only after all tests finish — see
        # skink_test.sh for the stdout-capture rationale.
        echo '    for r in results {'
        echo '        println(r)'
        echo '    }'
        echo '    if passed {'
        echo '        return 0'
        echo '    }'
        echo '    return 1'
        echo '}'
    } > "$main_file"

    # Compile the test
    compile_output=$(SKINK_HOME="$SKINK_HOME" timeout "$COMPILE_TIMEOUT" "$SKINK_BIN" "${COV_ARGS[@]}" -o "$RESULTS_DIR/${slug}_bin" "$main_file" 2>&1)
    compile_rc=$?

    if [ $compile_rc -ne 0 ]; then
        compile_fail=$((compile_fail + 1))
        echo "FAIL $label (compile error)"
        echo "$compile_output" | head -5 | sed 's/^/  /'
        continue
    fi

    # Run the test (under valgrind if VALGRIND=1; ASAN binaries exit non-zero
    # on leak/error reports on their own).
    if [ "${VALGRIND:-0}" = "1" ]; then
        test_output=$(SKINK_COV_OUT="$cov_file" timeout 60 valgrind --error-exitcode=42 --leak-check=full --show-leak-kinds=definite,possible "$RESULTS_DIR/${slug}_bin" 2>&1)
    elif [ "${ASAN:-0}" = "1" ]; then
        test_output=$(SKINK_COV_OUT="$cov_file" timeout 60 "$RESULTS_DIR/${slug}_bin" 2>&1)
    else
        test_output=$(SKINK_COV_OUT="$cov_file" timeout 60 "$RESULTS_DIR/${slug}_bin" 2>&1)
    fi
    test_rc=$?
    rm -f "$RESULTS_DIR/${slug}_bin" "$main_file"

    if [ $test_rc -eq 0 ]; then
        pass=$((pass + 1))
        echo "PASS $label ($(echo "$test_fns" | wc -w) tests)"
    else
        fail=$((fail + 1))
        total_failures=$((total_failures + 1))
        echo "FAIL $label (runtime failures)"
        echo "$test_output" | head -10 | sed 's/^/  /'
        # Assertion diagnostics are emitted while tests run, but the
        # generated harness prints the per-test PASS/FAIL summary only at
        # the end (so stdout-capture tests do not observe harness output).
        # A bare head -10 can therefore hide the failing function names;
        # surface them explicitly while retaining the diagnostic prefix.
        failed_tests=$(printf '%s\n' "$test_output" | grep '^FAIL Test' | head -20 || true)
        if [ -n "$failed_tests" ]; then
            printf '%s\n' "$failed_tests" | sed 's/^/  /'
        fi
    fi
done

echo ""
echo "============================================"
echo "TEST RESULTS"
echo "============================================"
echo "Test suites passed:     $pass"
echo "Test suites failed:     $fail"
echo "Test suites compile-fail: $compile_fail"
echo "Test suites skipped:    $skip"
echo "Total test functions:   $total_tests"
echo "============================================"

# Auxiliary security regression tests (tests/*.sh): the win_regex.h C
# self-test (VULN-08) and the shell-harness injection test (VULN-23).
# Each script self-skips when its toolchain is unavailable.
aux_fail=0
if [ -d "$SCRIPT_DIR/tests" ]; then
    for aux_script in "$SCRIPT_DIR"/tests/*_test.sh "$SCRIPT_DIR"/tests/run_*.sh; do
        [ -e "$aux_script" ] || continue
        echo ""
        bash "$aux_script" || aux_fail=1
    done
fi

# Compile-test every code sample extracted from the book.
book_fail=0
if [ -f "$SCRIPT_DIR/book/test_examples.sh" ]; then
    echo ""
    echo "Book examples (book/example_code/):"
    bash "$SCRIPT_DIR/book/test_examples.sh" || book_fail=1
fi

# Merge suite coverage after all binaries have run. skinkcov is normally
# supplied by the sibling tools/skinkcov checkout; make coverage builds it
# first. SKINK_COV_MIN overrides the ratchet file when a maintainer needs a
# one-off stricter or diagnostic run.
if [ "${SKINK_COV:-0}" = "1" ]; then
    echo ""
    echo "Coverage report:"
    SKINKCOV_BIN="${SKINKCOV:-$SCRIPT_DIR/../tools/skinkcov/skinkcov}"
    if [ ! -x "$SKINKCOV_BIN" ]; then
        echo "coverage aggregation failed: skinkcov not found at $SKINKCOV_BIN" >&2
        cov_fail=1
    else
        cov_min="${SKINK_COV_MIN:-}"
        if [ -z "$cov_min" ] && [ -f "$SCRIPT_DIR/coverage-baseline.txt" ]; then
            cov_min="$(cat "$SCRIPT_DIR/coverage-baseline.txt")"
        fi
        min_args=()
        if [ -n "$cov_min" ]; then
            min_args=(-min "$cov_min")
        fi
        if ! "$SKINKCOV_BIN" "$COVERAGE_RAW" -lcov "$COVERAGE_DIR/coverage.info" "${min_args[@]}"; then
            cov_fail=1
        fi
    fi
fi

if [ $fail -gt 0 ] || [ $compile_fail -gt 0 ] || [ $book_fail -gt 0 ] || [ $aux_fail -gt 0 ] || [ $cov_fail -gt 0 ]; then
    exit 1
fi
exit 0
