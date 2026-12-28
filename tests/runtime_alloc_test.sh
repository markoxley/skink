#!/bin/bash
# Copyright 2026 Mark Oxley. All rights reserved.
#
# Project: Skink — A self-hosted, statically-typed programming language
#          targeting LLVM IR, designed for systems programming with
#          modern ergonomics and a Go-inspired syntax.
#
# File:    tests/runtime_alloc_test.sh
# Purpose: Build and run the runtime allocation-failure fault-injection
#          regression harness (prod_fixes.md item 3).
# Author:  Mark Oxley
# Created: 2026
#
# SPDX-License-Identifier: MIT
#
# See the LICENSE file in the repository root for the full license text.

set -u

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
CC_BIN="${CC:-cc}"

if ! command -v "$CC_BIN" >/dev/null 2>&1; then
    echo "SKIP runtime_alloc_test (no C compiler)"
    exit 0
fi

TMPDIR_TEST="$(mktemp -d /tmp/skink_alloc_test.XXXXXX)"
trap 'rm -rf "$TMPDIR_TEST"' EXIT

# Rename allocation calls only while compiling rc_rt.c. The harness defines
# those renamed symbols and can therefore fail individual allocation classes
# without affecting the C library or the harness itself.
if ! "$CC_BIN" -std=gnu11 -D_GNU_SOURCE -pthread \
    -Dmalloc=skink_test_malloc -Dcalloc=skink_test_calloc -Drealloc=skink_test_realloc -Dfree=skink_test_free \
    -c "$ROOT_DIR/std/runtime/rc_rt.c" -o "$TMPDIR_TEST/rc_rt_wrapped.o" \
    >"$TMPDIR_TEST/build.log" 2>&1; then
    echo "FAIL runtime_alloc_test (runtime compile)"
    head -20 "$TMPDIR_TEST/build.log"
    exit 1
fi

if ! "$CC_BIN" -std=gnu11 -D_GNU_SOURCE -pthread \
    "$SCRIPT_DIR/runtime_alloc_test.c" "$TMPDIR_TEST/rc_rt_wrapped.o" \
    -o "$TMPDIR_TEST/runtime_alloc_test" >>"$TMPDIR_TEST/build.log" 2>&1; then
    echo "FAIL runtime_alloc_test (harness link)"
    head -20 "$TMPDIR_TEST/build.log"
    exit 1
fi

if ! timeout 20 "$TMPDIR_TEST/runtime_alloc_test" >"$TMPDIR_TEST/run.log" 2>&1; then
    echo "FAIL runtime_alloc_test (fault injection)"
    cat "$TMPDIR_TEST/run.log"
    exit 1
fi

echo "PASS runtime_alloc_test"
exit 0
