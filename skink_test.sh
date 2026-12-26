#!/bin/sh
# Copyright 2026 Mark Oxley. All rights reserved.
#
# Project: Skink — A self-hosted, statically-typed programming language
#          targeting LLVM IR, designed for systems programming with
#          modern ergonomics and a Go-inspired syntax.
#
# File:    skink_test.sh
# Purpose: Test runner invoked by 'skink -t <target>'.
# Author:  Mark Oxley
# Created: 2026
#
# SPDX-License-Identifier: MIT
#
# See the LICENSE file in the repository root for the full license text.

# Test runner invoked by 'skink -t <target>'. This script intentionally
# mirrors run_tests.sh semantics: the same SKINK_HOME, recursive discovery,
# '*_test*.skink' naming, module-main handling, subpackage imports, and
# compile/run timeouts. The two entry points must never test different
# standard libraries merely because one was invoked through 'skink -t'.

SKINK="${SKINK:-./skink}"
SKINK_HOME="${SKINK_HOME:-./std}"
TARGET="$1"

# SKINK_COV=1 builds test binaries with -cov instrumentation; each run
# then writes <bin>.skinkcov for the skinkcov report tool. Require the
# explicit value 1 so SKINK_COV=0 does not unexpectedly enable it.
COVFLAG=""
if [ "${SKINK_COV:-0}" = "1" ]; then
    COVFLAG="-cov"
fi

# timeout(1) is available on Linux and in Git for Windows but is not part of
# POSIX/macOS base systems. Use it when available; otherwise retain the
# historical unbounded behavior rather than making tests impossible to run.
# The compile guard is a hang detector, not a performance budget: coverage-
# instrumented whole-program compiles of large modules legitimately need
# five to twelve minutes on a loaded machine, so the bound must sit far
# above the slowest healthy compile or heavy suites die silently mid-test.
compile_file() {
    out="$1"
    src="$2"
    if command -v timeout >/dev/null 2>&1; then
        timeout 1200 "$SKINK" $COVFLAG -o "$out" "$src"
    else
        "$SKINK" $COVFLAG -o "$out" "$src"
    fi
}

run_binary() {
    bin="$1"
    if command -v timeout >/dev/null 2>&1; then
        timeout 60 "$bin"
    else
        "$bin"
    fi
}

# import_path_for determines the module import path for a test file. Files
# beneath $SKINK_HOME/std use their canonical std/... path so nested suites
# such as std/web/web_test resolve identically under both runners. Project
# tests outside the standard library retain the historical basename import,
# which resolves beside the generated test main.
abs_path() {
    p="$1"
    case "$p" in
        /*) printf '%s' "$p" ;;
        *) printf '%s/%s' "$(cd "$(dirname "$p")" 2>/dev/null && pwd)" "$(basename "$p")" ;;
    esac
}

import_path_for() {
    f="$(abs_path "$1")"
    home="$(abs_path "$SKINK_HOME")"
    if [ -d "$home/std" ]; then
        home="$home/std"
    fi
    base="$2"
    case "$f" in
        "$home"/*.skink)
            rel="${f#"$home"/}"
            printf '%s' "std/${rel%.skink}"
            ;;
        *)
            printf '%s' "$base"
            ;;
    esac
}

run_one() {
    f="$1"
    dir=$(dirname "$f")
    base=$(basename "$f" .skink)

    module_name=$(grep -m1 '^module ' "$f" 2>/dev/null | awk '{print $2}')

    # Standalone tests declare module main and provide fn main(). Compile and
    # execute them directly, matching run_tests.sh; wrapping them in another
    # main used to make these suites impossible to run through 'skink -t'.
    if [ "$module_name" = "main" ]; then
        bin="$dir/__skink_test_bin_$$"
        if compile_file "$bin" "$f"; then
            if run_binary "$bin"; then
                echo "PASS $f"
                rm -f "$bin"
                return 0
            fi
            echo "FAIL $f (runtime)"
            rm -f "$bin"
            return 1
        fi
        echo "FAIL $f (compile error)"
        rm -f "$bin"
        return 1
    fi

    # The import path is interpolated into generated Skink source. Restrict it
    # to the identifier/path grammar so a hostile filename cannot inject code
    # into the compiled test main (VULN-23).
    import_path=$(import_path_for "$f" "$base")
    case "$import_path" in
        *[!A-Za-z0-9_/]* | "" | [0-9]*)
            echo "SKIP $f (unsafe module path '$import_path')"
            return 0
            ;;
    esac
    if [ -z "$module_name" ]; then
        module_name="${base%_test}_test"
    fi
    case "$module_name" in
        *[!A-Za-z0-9_]* | "" | [0-9]*)
            echo "SKIP $f (unsafe module name '$module_name')"
            return 0
            ;;
    esac

    # PID-unique generated names so concurrent runs in the same dir cannot
    # clobber each other's mains/binaries.
    main=$dir/__skink_test_main_$$.skink
    bin=$dir/__skink_test_bin_$$

    fns=$(grep -oE '^pub fn (Test[A-Za-z0-9_]+)' "$f" | sed 's/pub fn //' | tr '\n' ' ')
    if [ -z "$fns" ]; then
        echo "SKIP $f (no test functions)"
        return 0
    fi

    {
        echo 'module main'
        echo 'import "std/testing"'
        echo "import \"$import_path\""
        echo ''
        for fn in $fns; do
            echo "fn __run_${fn}() {"
            echo "    $module_name.$fn()"
            echo '}'
        done
        echo 'fn main() -> int {'
        echo '    passed := true'
        echo '    var results []string'
        for fn in $fns; do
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
        done
        # Per-test results are printed only AFTER all tests have run: tests
        # that capture or re-read process stdout during execution must not
        # observe harness bookkeeping interleaved with program output
        # (compiler_fixes_test printf-capture regression). The lines still
        # reach line-oriented parsers such as IDE test integrations.
        echo '    for r in results {'
        echo '        println(r)'
        echo '    }'
        echo '    if passed { return 0 }'
        echo '    return 1'
        echo '}'
    } > "$main"

    if compile_file "$bin" "$main"; then
        rm -f "$main"
        if run_binary "$bin"; then
            echo "PASS $f"
            rm -f "$bin"
            return 0
        else
            echo "FAIL $f (runtime)"
            rm -f "$bin"
            return 1
        fi
    else
        rm -f "$main"
        echo "FAIL $f (compile error)"
        return 1
    fi
}

run_tree() {
    tree_target="$1"
    passed=0
    # Read find output linewise via a heredoc so the loop runs in the current
    # shell (passed survives) and paths containing spaces are not word-split.
    while IFS= read -r f; do
        [ -n "$f" ] || continue
        run_one "$f" || passed=1
    done <<EOF
$(find "$tree_target" -type f -name '*_test*.skink' ! -path '*/runtime/*' | sort)
EOF
    return $passed
}

if [ -f "$TARGET" ]; then
    case "$TARGET" in
        *_test*.skink)
            run_one "$TARGET"
            ;;
        *)
            bin="${TARGET%.*}_bin"
            if compile_file "$bin" "$TARGET"; then
                if run_binary "$bin"; then
                    echo "PASS $TARGET"
                    rm -f "$bin"
                    exit 0
                else
                    echo "FAIL $TARGET (runtime)"
                    rm -f "$bin"
                    exit 1
                fi
            else
                echo "FAIL $TARGET (compile error)"
                exit 1
            fi
            ;;
    esac
elif [ -d "$TARGET" ]; then
    run_tree "$TARGET"
    exit $?
else
    # Preserve the conventional 'dir...' recursive form as an alias, although
    # directory targets are recursive by default for parity with run_tests.sh.
    case "$TARGET" in
        *...)
            base="${TARGET%...}"
            if [ -z "$base" ]; then
                base="."
            fi
            if [ -d "$base" ]; then
                run_tree "$base"
                exit $?
            fi
            ;;
    esac
    echo "test target not found: $TARGET"
    exit 1
fi
