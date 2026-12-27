#!/bin/bash
# Copyright 2026 Mark Oxley. All rights reserved.
#
# Project: Skink — A self-hosted, statically-typed programming language
#          targeting LLVM IR, designed for systems programming with
#          modern ergonomics and a Go-inspired syntax.
#
# File:    tests/ownership_codegen_test.sh
# Purpose: Codegen regression checks for owned-temporary move lowering,
#          static concatenation lengths, and self-append ARC elision.
# Author:  Mark Oxley
# Created: 2026
#
# SPDX-License-Identifier: MIT

set -u

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
SKINK_BIN="${SKINK:-$ROOT_DIR/skink}"
WORK="$(mktemp -d /tmp/skink_owner_codegen.XXXXXX)"
trap 'rm -rf "$WORK"' EXIT

cat > "$WORK/owner_codegen.skink" <<'SKINK'
module main

fn grow(iterations: int) -> int {
    var arr []int
    for i := 0; i < iterations; i = i + 1 {
        arr = append(arr, i)
    }
    return len(arr)
}

fn main() {
    beta := "beta"
    s := "alpha" + "-" + beta + "tail"
    println(len(s) + grow(8))
}
SKINK

if ! SKINK_HOME="$ROOT_DIR/std" "$SKINK_BIN" -emit-ll "$WORK/owner_codegen.skink" > "$WORK/out.ll" 2>"$WORK/err"; then
    echo "FAIL ownership_codegen_test (emit-ll)"
    head -10 "$WORK/err"
    exit 1
fi

if ! grep -q 'Skink_str_concat_many_lens' "$WORK/out.ll"; then
    echo "FAIL ownership_codegen_test (multi-concat does not receive static lengths)"
    exit 1
fi
if ! grep -q 'store i64 5, i64\*' "$WORK/out.ll" || ! grep -q 'store i64 1, i64\*' "$WORK/out.ll" || ! grep -q 'store i64 4, i64\*' "$WORK/out.ll"; then
    echo "FAIL ownership_codegen_test (literal concatenation lengths missing)"
    exit 1
fi

main_body=$(sed -n '/^define .* @main/,/^}/p' "$WORK/out.ll")
main_retains=$(printf '%s\n' "$main_body" | grep -c 'call .*@Skink_rc_retain' || true)
if [ "$main_retains" -ne 0 ]; then
    echo "FAIL ownership_codegen_test (owned concat initializer was retained instead of moved)"
    exit 1
fi

grow_body=$(sed -n '/^define .* @grow/,/^}/p' "$WORK/out.ll")
grow_retains=$(printf '%s\n' "$grow_body" | grep -c 'call .*@Skink_rc_retain' || true)
if [ "$grow_retains" -ne 0 ]; then
    echo "FAIL ownership_codegen_test (self-append loop emits compatibility retains)"
    exit 1
fi

echo "PASS ownership_codegen_test"
exit 0
