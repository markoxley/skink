#!/bin/bash
# Copyright 2026 Mark Oxley. All rights reserved.
#
# Project: Skink — A self-hosted, statically-typed programming language
#          targeting LLVM IR, designed for systems programming with
#          modern ergonomics and a Go-inspired syntax.
#
# File:    tests/install_archive_validation_test.sh
# Purpose: Behavioral regression tests for install.sh archive validation:
#          normal release members are accepted while path traversal and
#          link members are rejected before extraction.
# Author:  Mark Oxley
# Created: 2026
#
# SPDX-License-Identifier: MIT
#
# See the LICENSE file in the repository root for the full license text.

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
TMPDIR_TEST="$(mktemp -d /tmp/skink_install_archive_test.XXXXXX)"
trap 'rm -rf "$TMPDIR_TEST"' EXIT

# Extract only the validator function from install.sh so the test exercises
# the shipped implementation rather than a copied reimplementation.
sed -n '/^validate_archive_members()/,/^}/p' "$REPO_ROOT/install.sh" > "$TMPDIR_TEST/validator.sh"
grep -q '^validate_archive_members()' "$TMPDIR_TEST/validator.sh"
# shellcheck source=/dev/null
. "$TMPDIR_TEST/validator.sh"

python3 - "$TMPDIR_TEST" <<'PY'
import io
import sys
import tarfile
from pathlib import Path

out = Path(sys.argv[1])

def write_tar(name, entries):
    with tarfile.open(out / name, "w:gz") as tf:
        for arcname, data, type_ in entries:
            info = tarfile.TarInfo(arcname)
            if type_ == "file":
                payload = data.encode()
                info.size = len(payload)
                info.mode = 0o644
                tf.addfile(info, io.BytesIO(payload))
            elif type_ == "dir":
                info.type = tarfile.DIRTYPE
                info.mode = 0o755
                tf.addfile(info)
            elif type_ == "symlink":
                info.type = tarfile.SYMTYPE
                info.linkname = data
                tf.addfile(info)

write_tar("safe.tar.gz", [
    ("./", "", "dir"),
    ("./std/", "", "dir"),
    ("./std/io.skink", "module io\n", "file"),
    ("./skink", "binary\n", "file"),
])
write_tar("traversal.tar.gz", [("../evil", "bad\n", "file")])
write_tar("nested_traversal.tar.gz", [("std/../../evil", "bad\n", "file")])
write_tar("symlink.tar.gz", [("std/evil", "/tmp/outside", "symlink")])
PY

if ! validate_archive_members "$TMPDIR_TEST/safe.tar.gz"; then
    echo "FAIL install_archive_validation: safe archive rejected" >&2
    exit 1
fi
for bad in traversal.tar.gz nested_traversal.tar.gz symlink.tar.gz; do
    if validate_archive_members "$TMPDIR_TEST/$bad" >/dev/null 2>&1; then
        echo "FAIL install_archive_validation: unsafe archive accepted: $bad" >&2
        exit 1
    fi
done

echo "PASS install_archive_validation"
