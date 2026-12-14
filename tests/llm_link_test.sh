#!/bin/bash
# Copyright 2026 Mark Oxley. All rights reserved.
#
# Project: Skink — A self-hosted, statically-typed programming language
#          targeting LLVM IR, designed for systems programming with
#          modern ergonomics and a Go-inspired syntax.
#
# File:    tests/llm_link_test.sh
# Purpose: Regression test for conditional llama.cpp shim linking: ordinary
#          binaries must not pay for or carry llm_rt.c, while a transitive
#          std/llm import must link the shim so native backend symbols
#          resolve.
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
    echo "FAIL llm_link: $*" >&2
    exit 1
}

if ! command -v nm >/dev/null 2>&1; then
    echo "SKIP llm_link (nm unavailable)"
    exit 0
fi

[[ -x ./skink ]] || fail "./skink compiler binary is missing"

tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT

cat >"$tmp/plain.skink" <<'EOF'
module main

fn main() -> int {
    return 0
}
EOF

cat >"$tmp/helper.skink" <<'EOF'
module helper

import "std/llm"

pub fn BackendName() -> string {
    return llm.Backend()
}
EOF

cat >"$tmp/uses_llm.skink" <<'EOF'
module main

import "helper"

fn main() -> int {
    println(helper.BackendName())
    return 0
}
EOF

SKINK_HOME="$REPO_ROOT/std" ./skink -o "$tmp/plain_bin" "$tmp/plain.skink" \
    || fail "plain fixture did not compile"
SKINK_HOME="$REPO_ROOT/std" ./skink -o "$tmp/llm_bin" "$tmp/uses_llm.skink" \
    || fail "transitive std/llm fixture did not compile"

# Capture nm output before grep: with pipefail enabled, grep -q can close
# the pipe early and make a correct positive lookup look like an nm failure.
nm "$tmp/plain_bin" >"$tmp/plain.nm" 2>/dev/null || true
nm "$tmp/llm_bin" >"$tmp/llm.nm" 2>/dev/null || true
if grep -q 'Skink_llm_load_model' "$tmp/plain.nm"; then
    fail "plain binary contains the optional llama.cpp shim"
fi
if ! grep -q 'Skink_llm_load_model' "$tmp/llm.nm"; then
    fail "transitive std/llm import did not link the llama.cpp shim"
fi

echo "PASS llm_link"
