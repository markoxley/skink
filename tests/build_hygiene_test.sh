#!/bin/bash
# Copyright 2026 Mark Oxley. All rights reserved.
#
# Project: Skink — A self-hosted, statically-typed programming language
#          targeting LLVM IR, designed for systems programming with
#          modern ergonomics and a Go-inspired syntax.
#
# File:    tests/build_hygiene_test.sh
# Purpose: Regression tests for repository build hygiene: the template
#          bridge must be distributable rather than ignored, stray root
#          artifacts must stay out of the tree, and build/release/install
#          scripts must not regress to their pre-remediation behavior.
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
    echo "FAIL build_hygiene: $*" >&2
    exit 1
}

# The stage-0 compiler historically emits direct template dispatch calls
# satisfied by this weak bridge. It must exist in the canonical runtime and
# must not be hidden by the broad '*.ll' ignore rule. The old runtime/ and
# bootstrap-home/ copies were duplication hazards rather than extra sources
# of truth, so they must not return.
bridge=std/runtime/template_bridge.ll
[[ -f "$bridge" ]] || fail "missing $bridge"
if git check-ignore -q "$bridge"; then
    fail "$bridge is ignored and would be missing from a clean clone"
fi
if [[ -e runtime && ! -L runtime ]]; then
    fail "duplicate top-level runtime directory exists"
fi
if [[ -L runtime && "$(readlink runtime)" != "std/runtime" ]]; then
    fail "runtime compatibility symlink does not target std/runtime"
fi
[[ ! -e bootstrap-home ]] || fail "duplicate bootstrap-home directory exists"

# Build outputs and local databases must not be committed at the repository
# root again.
for artifact in main todos.db config.txt; do
    [[ ! -e "$artifact" ]] || fail "stray root artifact exists: $artifact"
done

# These scripts referenced deleted layouts or hard-coded install locations.
# They were removed rather than left as misleading entry points.
for stale_script in skink_wrapper.sh materialize_bootstrap_home.sh; do
    [[ ! -e "$stale_script" ]] || fail "stale script still exists: $stale_script"
done

# The Makefile must expose the documented test entry points and must not
# resurrect the stale hard-coded fallback version.
grep -q '^test:' Makefile || fail "Makefile lacks a test target"
grep -q '^test-asan:' Makefile || fail "Makefile lacks a test-asan target"
grep -q '^check:' Makefile || fail "Makefile lacks a check target"
if grep -q '0\.1\.7' Makefile; then
    fail "Makefile contains stale 0.1.7 fallback"
fi

# Release packaging uses the same broad test-file pattern as test discovery;
# otherwise json_test_marshal_string.skink leaks into release archives.
grep -q "\*_test\*\.skink" release.sh \
    || fail "release.sh does not exclude all *_test*.skink files"
grep -q 'test files remain in staged stdlib' release.sh \
    || fail "release.sh lacks the packaging regression guard"

# SKILL.md is part of the compiler-facing distribution: agents rely on it
# being present at $SKINK_HOME/SKILL.md after either curl installation or
# make install. Check every archive producer and both install paths so one
# platform cannot silently drop it again.
[[ -f SKILL.md ]] || fail "SKILL.md is missing from the repository root"
grep -Fq 'cp "${SCRIPT_DIR}/SKILL.md" "${STAGING_DIR}/std/SKILL.md"' release.sh \
    || fail "release.sh does not stage SKILL.md inside SKINK_HOME"
grep -Fq 'cp "${SCRIPT_DIR}/SKILL.md" "${STAGING_DIR}/std/SKILL.md"' build_pi_dist.sh \
    || fail "build_pi_dist.sh does not stage SKILL.md inside SKINK_HOME"
grep -Fq 'cp "${SCRIPT_DIR}/SKILL.md" "${STAGING_DIR}/std/SKILL.md"' build_windows.sh \
    || fail "build_windows.sh does not stage SKILL.md inside SKINK_HOME"
grep -Fq '"${SKINK_HOME_DIR}/SKILL.md"' install.sh \
    || fail "install.sh does not verify SKILL.md in installed SKINK_HOME"
grep -Fq 'install -m 644 SKILL.md $(STDLIB_DIR)/SKILL.md' Makefile \
    || fail "Makefile install-files does not install SKILL.md into SKINK_HOME"

# The installer must validate tar members before extraction and smoke-check
# the installed compiler.
grep -q '^validate_archive_members()' install.sh \
    || fail "install.sh lacks archive member validation"
grep -q "post-install 'skink -v' smoke check" install.sh \
    || fail "install.sh lacks post-install compiler verification"

# License hygiene: the project standardized on MIT. Source headers use the
# compact SPDX form and the full text lives in LICENSE. Scan tracked source
# extensions while pruning generated/vendor trees.
[[ -f LICENSE ]] || fail "LICENSE file is missing"
[[ -f SECURITY.md ]] || fail "SECURITY.md is missing"
[[ -f CONTRIBUTING.md ]] || fail "CONTRIBUTING.md is missing"
[[ -f CODE_OF_CONDUCT.md ]] || fail "CODE_OF_CONDUCT.md is missing"
grep -q '^MIT License' LICENSE || fail "LICENSE is not the MIT license"
grep -q '^Skink is licensed under the MIT License' README.md \
    || fail "README does not identify the MIT license"
apache_hits="$(python3 - <<'PY'
from pathlib import Path
repo = Path('.')
skip = {'.git', '.pi-build', 'dist', 'artifacts', 'bootstrap-home-arm64'}
exts = {'.skink', '.c', '.h', '.sh', '.py', '.ll'}
count = 0
for p in repo.rglob('*'):
    # The optional llama.cpp checkout is a local third-party dependency
    # documented by build_llama_cpp.sh, not Skink source requiring an MIT
    # header. Other vendored runtime headers still live under std/ and are
    # scanned when they carry project-owned source extensions.
    if len(p.parts) > 1 and p.parts[0] == 'vendor':
        continue
    if not p.is_file() or p.suffix not in exts or any(part in skip for part in p.parts):
        continue
    try:
        text = '\n'.join(p.read_text(encoding='utf-8').splitlines()[:35])
        if 'Licensed under the Apache License' in text or 'apache.org/licenses' in text:
            count += 1
    except UnicodeDecodeError:
        pass
print(count)
PY
)"
[[ "$apache_hits" == "0" ]] || fail "Apache license headers remain in $apache_hits source files"

# Repository scripts must derive the repo root rather than depending on one
# developer-machine checkout path.
if grep -q '/home/mark/Documents/GitHub/skink' scripts/apply_headers.py scripts/audit_comments.py; then
    fail "documentation scripts contain a hard-coded local repository path"
fi

echo "PASS build_hygiene"
