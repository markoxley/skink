#!/bin/bash
# Copyright 2026 Mark Oxley. All rights reserved.
#
# Project: Skink — A self-hosted, statically-typed programming language
#          targeting LLVM IR, designed for systems programming with
#          modern ergonomics and a Go-inspired syntax.
#
# File:    tests/borrow_safety_test.sh
# Purpose: Codegen regression checks for borrow-elision safety: scan
#          completeness (match-expression arms, function literals), rooted
#          method calls, and caller-side protection of non-self-rooting
#          arguments.
# Author:  Mark Oxley
# Created: 2026
#
# SPDX-License-Identifier: MIT

set -u

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
SKINK_BIN="${SKINK:-$ROOT_DIR/skink}"
WORK="$(mktemp -d /tmp/skink_borrow_codegen.XXXXXX)"
trap 'rm -rf "$WORK"' EXIT

# 1. An assignment inside a match-expression arm must disqualify borrowing:
#    the parameter needs its own reference, so entry must retain.
cat > "$WORK/matcharm.skink" <<'SKINK'
module main

fn take(s: string) -> int {
    r := match len(s) {
        0 => {
            s = "replaced"
            1
        }
        _ => len(s)
    }
    return r
}

fn main() {
    println(take("hello"))
}
SKINK

if ! SKINK_HOME="$ROOT_DIR/std" "$SKINK_BIN" -emit-ll "$WORK/matcharm.skink" > "$WORK/match.ll" 2>"$WORK/err"; then
    echo "FAIL borrow_safety_test (matcharm emit-ll)"
    head -5 "$WORK/err"
    exit 1
fi
take_entry=$(sed -n '/^define .* @take(/,/store i8\* %arg0/p' "$WORK/match.ll")
if ! printf '%s\n' "$take_entry" | grep -q 'Skink_rc_retain(i8\* %arg0)'; then
    echo "FAIL borrow_safety_test (match-arm assignment does not disqualify borrow elision)"
    exit 1
fi

# 2. Caller-side protection: passing a map element to a borrow-elided callee
#    must retain the element before the call and release it after.
cat > "$WORK/alias.skink" <<'SKINK'
module main

fn victim(elem: string, m: map[string]string) -> int {
    delete(m, "k")
    return len(elem)
}

fn main() {
    m := make(map[string]string)
    m["k"] = "value"
    println(victim(m["k"], m))
}
SKINK

if ! SKINK_HOME="$ROOT_DIR/std" "$SKINK_BIN" -emit-ll "$WORK/alias.skink" > "$WORK/alias.ll" 2>"$WORK/err"; then
    echo "FAIL borrow_safety_test (alias emit-ll)"
    head -5 "$WORK/err"
    exit 1
fi
python3 - "$WORK/alias.ll" <<'PYEOF'
import re, sys
ir = open(sys.argv[1]).read()
main = re.search(r'define [^\n]* @_skink_main\(.*?\n\}', ir, re.S)
if not main:
    main = re.search(r'define [^\n]* @main\(.*?\n\}', ir, re.S)
body = main.group(0)
victim = re.search(r'call i32 @victim\(i8\* (%r\d+)', body)
if not victim:
    print("FAIL borrow_safety_test (no victim call in main)")
    sys.exit(1)
pos = victim.start(0)
before = body[:pos]
after = body[pos:]
retains = re.findall(r'call i8\* @Skink_rc_retain\(i8\* (%r\d+)\)', before)
releases = re.findall(r'call void @Skink_rc_release\(i8\* (%r\d+)\)', after)
argreg = victim.group(1)
if argreg not in retains:
    print("FAIL borrow_safety_test (map-element argument not retained before the call)")
    sys.exit(1)
if argreg not in releases:
    print("FAIL borrow_safety_test (map-element argument not released after the call)")
    sys.exit(1)
sys.exit(0)
PYEOF
if [ $? -ne 0 ]; then
    exit 1
fi

# 3. Self-rooting arguments must NOT be protected: passing a plain local
#    variable keeps the zero-overhead borrow path.
cat > "$WORK/selfroot.skink" <<'SKINK'
module main

fn take(s: string) -> int {
    return len(s)
}

fn main() {
    x := "hello"
    println(take(x))
}
SKINK

if ! SKINK_HOME="$ROOT_DIR/std" "$SKINK_BIN" -emit-ll "$WORK/selfroot.skink" > "$WORK/self.ll" 2>"$WORK/err"; then
    echo "FAIL borrow_safety_test (selfroot emit-ll)"
    exit 1
fi
python3 - "$WORK/self.ll" <<'PYEOF'
import re, sys
ir = open(sys.argv[1]).read()
main = re.search(r'define [^\n]* @_skink_main\(.*?\n\}', ir, re.S)
body = main.group(0)
call = re.search(r'call i32 @take\(i8\* (%r\d+)\)', body)
if not call:
    print("FAIL borrow_safety_test (no take call in main)")
    sys.exit(1)
pos = call.start(0)
before = body[:pos]
retains = re.findall(r'call i8\* @Skink_rc_retain\(i8\* (%r\d+)\)', before)
if call.group(1) in retains:
    print("FAIL borrow_safety_test (self-rooting argument was unnecessarily protected)")
    sys.exit(1)
sys.exit(0)
PYEOF
if [ $? -ne 0 ]; then
    exit 1
fi

echo "PASS borrow_safety_test"
exit 0
