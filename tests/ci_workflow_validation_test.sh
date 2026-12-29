#!/bin/bash
# Copyright 2026 Mark Oxley. All rights reserved.
#
# Project: Skink — A self-hosted, statically-typed programming language
#          targeting LLVM IR, designed for systems programming with
#          modern ergonomics and a Go-inspired syntax.
#
# File:    tests/ci_workflow_validation_test.sh
# Purpose: Static regression test for the GitHub Actions CI workflow.
#          Asserts that .github/workflows/ci.yml exists and still
#          contains the required project commands, so an accidental
#          edit that drops a build/test/verification step fails loudly
#          instead of silently weakening CI coverage. This is a purely
#          static text check — it intentionally does NOT parse YAML or
#          contact external services.
# Author:  Mark Oxley
# Created: 2026
#
# SPDX-License-Identifier: MIT
#
# See the LICENSE file in the repository root for the full license text.

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
WORKFLOW="$REPO_ROOT/.github/workflows/ci.yml"

fail=0

check() {
    local desc="$1"
    local pattern="$2"
    if grep -q -- "$pattern" "$WORKFLOW" 2>/dev/null; then
        echo "PASS: $desc"
    else
        echo "FAIL: $desc (missing pattern: $pattern)"
        fail=1
    fi
}

if [ ! -f "$WORKFLOW" ]; then
    echo "FAIL: CI workflow not found at $WORKFLOW"
    exit 1
fi
echo "PASS: CI workflow exists at .github/workflows/ci.yml"

# Required build/verify commands — the core of the pipeline.
check "stage-1 build command present"            "make"
check "pinned stage-0 bootstrap documented"      "stage-0"
check "stage2 self-host build present"           "make stage2"
check "full test suite present"                  "run_tests.sh"

# Required hygiene/docs commands.
check "comment audit present"                    "scripts/audit_comments.py"
check "build hygiene test present"               "build_hygiene_test.sh"
check "install archive validation present"       "install_archive_validation_test.sh"

# actions/checkout@v4 still targets the deprecated Node.js 20 runtime.
# The workflow must use the Node.js 24-native major across every job;
# checking both presence and count catches partial or regressed edits.
checkout_v7_count="$(grep -c 'uses: actions/checkout@v7' "$WORKFLOW" 2>/dev/null || true)"
legacy_checkout_count="$(grep -Ec 'uses: actions/checkout@v[1-6]([^0-9]|$)' "$WORKFLOW" 2>/dev/null || true)"
if [ "$checkout_v7_count" -eq 3 ] && [ "$legacy_checkout_count" -eq 0 ]; then
    echo "PASS: all checkout steps use Node.js 24-native actions/checkout@v7"
else
    echo "FAIL: all checkout steps use Node.js 24-native actions/checkout@v7 (v7=$checkout_v7_count, legacy=$legacy_checkout_count)"
    fail=1
fi

# Required platform and toolchain setup.
check "runs on ubuntu-latest"                    "ubuntu-latest"
check "installs clang"                           "clang"
check "installs OpenSSL dev library"             "libssl-dev"
check "installs zlib dev library"                "zlib1g-dev"
check "installs sqlite dev library"              "libsqlite3-dev"

# Headless GUI test support — without SDL_VIDEODRIVER=dummy the ui
# tests would try to open a real display and fail on the runner.
check "headless SDL video driver for ui tests"   "SDL_VIDEODRIVER"

# Self-checkout — this very test should be wired into the workflow so
# workflow regressions are caught in CI itself.
check "workflow self-validation step present"    "ci_workflow_validation_test.sh"

if [ "$fail" -ne 0 ]; then
    echo ""
    echo "ci_workflow_validation_test: FAILED"
    exit 1
fi

echo ""
echo "ci_workflow_validation_test: all checks passed"
