#!/usr/bin/env bash
# Copyright 2026 Mark Oxley. All rights reserved.
#
# Project: Skink — A self-hosted, statically-typed programming language
#          targeting LLVM IR, designed for systems programming with
#          modern ergonomics and a Go-inspired syntax.
#
# File:    release.sh
# Purpose: release.sh — Build and package a Skink release archive for GitHub This script builds the skink compiler and skink-lsp, t...
# Author:  Mark Oxley
# Created: 2026
#
# SPDX-License-Identifier: MIT
#
# See the LICENSE file in the repository root for the full license text.

#
# release.sh — Build, package, and publish a Skink release to GitHub
#
# This script builds the skink compiler, skink-lsp, skinkfmt, scales,
# skinkjs, and skinkcov, then packages them with the standard library and C runtime into a
# tarball. On Linux hosts it also produces the linux-arm64 (Raspberry Pi)
# archive via build_pi_dist.sh and the windows-x86_64 / windows-aarch64
# archives via build_windows.sh, then publishes everything to GitHub
# releases with the gh CLI — creating the v<version> release (and its git
# tag on the remote) or replacing the assets of an existing one.
#
# Version numbering lives HERE: this script bumps the patch component of
# version.txt unless an explicit version argument or --no-bump is given.
# The Makefile never advances version.txt — a plain `make` builds at
# whatever version the file already records.
#
# End-to-end pipeline stages — nothing is committed until every test is
# green, so a failed suite aborts before any repo changes land:
#   1. version.txt bump + version.skink rewrite in every bundled tool
#      (uncommitted — builds embed the version)
#   2. Builds: stage-2 compiler, then each tool (skink-lsp, scales,
#      skinkjs, skinkcov) against it
#   3. ALL unit tests: run_tests.sh (compiler), lsp_test.py, `skink -t`
#      for scales/skinkjs — any failure terminates the release;
#      --skip-tests opts out
#   4. Commit + push EVERY release repo (skink/ and each tool's own
#      repo): "Sync for release vN" (or "Bump version to N" when only
#      version files changed), so each GitHub tree — binaries included —
#      matches the released artifacts exactly
#   5. Archive packaging + sha256
#   6. linux-arm64 + Windows cross-builds
#   7. GitHub release publish via gh
#   8. Install verification: the public `curl ... install.sh | bash`
#      command, then `skink -v` must report the released version
#
# Usage:
#   ./release.sh                    # bump patch version, build, publish
#   ./release.sh 0.2.0              # explicit version (writes version.txt)
#   ./release.sh --no-bump          # build archives at current version.txt
#   ./release.sh --no-publish       # build archives only, no upload
#   ./release.sh --skip-windows     # skip the Windows archives
#   ./release.sh --skip-tests       # skip tool test suites (faster rebuilds)
#   ./release.sh --cross linux-x86_64  # cross-compile target
#

set -euo pipefail

# ============================================================================
# Configuration
# ============================================================================

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SKINK_HOME_DIR="${SCRIPT_DIR}/std"
LSP_DIR="${SCRIPT_DIR}/../tools/skink-lsp"
SCALES_DIR="${SCRIPT_DIR}/../tools/scales"
SKINKJS_DIR="${SCRIPT_DIR}/../tools/skinkjs"
SKINKCOV_DIR="${SCRIPT_DIR}/../tools/skinkcov"

# Version
VERSION=""
EXPLICIT_VERSION=0
if [[ $# -ge 1 ]] && [[ "$1" != --* ]]; then
    VERSION="$1"
    EXPLICIT_VERSION=1
    shift
else
    VERSION="$(cat "${SCRIPT_DIR}/version.txt" 2>/dev/null || echo "0.0.0")"
fi

# Strip leading 'v'
VERSION="${VERSION#v}"

# Output directory for archives
OUTPUT_DIR="${SCRIPT_DIR}/dist"

# Whether to publish the built archives to GitHub releases via the gh CLI.
# On by default (the "poor man's CI" flow: ./release.sh builds, packages,
# and publishes). Disable with --no-publish or PUBLISH=0. Skipped
# gracefully when gh is missing or not authenticated.
PUBLISH="${PUBLISH:-1}"
# --dry-run prints the gh commands without executing them.
DRY_RUN=0
# --no-bump keeps version.txt as-is (rebuilds of an existing release).
NO_BUMP="${NO_BUMP:-0}"
# --skip-windows skips the windows-x86_64/windows-aarch64 archives
# (e.g. on hosts without the MinGW/llvm-mingw cross toolchains).
SKIP_WINDOWS=0

# ============================================================================
# Helpers
# ============================================================================

info()  { printf "\033[1;34m==>\033[0m %s\n" "$*"; }
warn()  { printf "\033[1;33mwarn:\033[0m %s\n" "$*"; }
error() { printf "\033[1;31merror:\033[0m %s\n" "$*" >&2; }
fail()  { error "$*"; exit 1; }

# ============================================================================
# Detect platform
# ============================================================================

OS="$(uname -s)"
ARCH="$(uname -m)"

case "$OS" in
    Linux)  OS="linux" ;;
    Darwin) OS="darwin" ;;
    *)      fail "Unsupported OS: $OS" ;;
esac

case "$ARCH" in
    x86_64|amd64) ARCH="x86_64" ;;
    aarch64|arm64) ARCH="arm64" ;;
    *)             fail "Unsupported architecture: $ARCH" ;;
esac

TARGET="${OS}-${ARCH}"

# Whether to also build the linux-arm64 (Raspberry Pi) archive via
# build_pi_dist.sh. Only meaningful on Linux hosts; skipped automatically
# elsewhere.
SKIP_ARM64=0
# Raspberry Pi OS image for the arm64 sysroot (empty = auto-find under
# ../skink-extras); passed through to build_pi_dist.sh --image.
PI_IMAGE=""
# Run each tool's test suite after building it, before publishing
# (--skip-tests to opt out).
RUN_TESTS=1
# Run the public curl install command after publishing and verify the
# installed skink reports $VERSION (--skip-install-test to opt out).
INSTALL_TEST=1

# Parse remaining args
while [[ $# -gt 0 ]]; do
    case "$1" in
        --cross)
            TARGET="$2"
            shift 2
            ;;
        --output-dir)
            OUTPUT_DIR="$2"
            shift 2
            ;;
        --skip-arm64)
            SKIP_ARM64=1
            shift
            ;;
        --skip-windows)
            SKIP_WINDOWS=1
            shift
            ;;
        --skip-tests)
            RUN_TESTS=0
            shift
            ;;
        --skip-install-test)
            INSTALL_TEST=0
            shift
            ;;
        --no-bump)
            NO_BUMP=1
            shift
            ;;
        --no-publish)
            PUBLISH=0
            shift
            ;;
        --publish)
            PUBLISH=1
            shift
            ;;
        --dry-run)
            DRY_RUN=1
            shift
            ;;
        --pi-image)
            PI_IMAGE="$2"
            shift 2
            ;;
        --pi-image=*)
            PI_IMAGE="${1#--pi-image=}"
            shift
            ;;
        --help|-h)
            cat <<EOF
Skink release packager — builds and packages the toolset for distribution.

Builds the native archive plus, on Linux hosts, the linux-arm64 (Raspberry
Pi) cross-build via build_pi_dist.sh — both land in the output dir ready
for 'gh release create'.

Usage:
  $0 [version] [options]

Arguments:
  version            Version string (default: from version.txt)

Options:
  --cross <target>   Cross-compile target (e.g. linux-x86_64, darwin-arm64)
  --output-dir <dir> Where to write the archive (default: ./dist)
  --skip-arm64       Build only the native archive
  --skip-windows     Skip the windows-x86_64/windows-aarch64 archives
  --skip-tests       Skip the tool test suites (lsp/scales/skinkjs)
  --skip-install-test  Skip the post-publish curl install verification
  --no-bump          Do not bump version.txt (rebuild current version)
  --no-publish       Build archives but do not upload to GitHub
  --publish          Upload to GitHub releases (default; needs gh auth)
  --dry-run          Print the gh commands instead of running them
  --pi-image <path>  Raspberry Pi OS image for the arm64 sysroot
                     (default: auto-find ../skink-extras/*.img[.xz])
  --help             Show this help message
EOF
            exit 0
            ;;
        *)
            fail "Unknown option: $1"
            ;;
    esac
done

# Split target into OS/ARCH
TARGET_OS="${TARGET%%-*}"
TARGET_ARCH="${TARGET##*-}"

# ============================================================================
# Git hygiene gate — must run BEFORE the version.txt bump (which dirties
# the tree intentionally). gh creates the release tag on the remote's
# pushed HEAD, so a release built from uncommitted or unpushed work
# ships code the tag does not contain.
#   1. Uncommitted changes           -> abort with the file list.
#   2. Clean tree, unpushed commits  -> push to the tracked upstream
#      first, then continue.
# ============================================================================
# Pre-flight git observations only — NO commits or pushes happen here.
# Pending changes in every release repo (skink/ and each tool) are
# committed automatically AFTER the test stage is green, so a dirty tree
# is fine now; committing early would ship code the tests never saw.
if command -v git >/dev/null 2>&1 && git -C "$SCRIPT_DIR" rev-parse --is-inside-work-tree >/dev/null 2>&1; then
    if [[ -n "$(git -C "$SCRIPT_DIR" status --porcelain 2>/dev/null)" ]]; then
        info "Working tree has uncommitted changes — will be committed after the test stage"
        git -C "$SCRIPT_DIR" status --short | sed 's/^/  /' || true
    fi
    if ! git -C "$SCRIPT_DIR" rev-parse --abbrev-ref '@{upstream}' >/dev/null 2>&1; then
        warn "no upstream tracking branch — 'gh release create' will tag the remote's HEAD,"
        warn "which may not include this release's code (push and set upstream to be safe)"
    fi
else
    warn "not inside a git work tree (or git unavailable) — skipping commit/push stages"
fi

# ============================================================================
# Version bump — release.sh is the single place version.txt advances.
# ============================================================================
# An explicit version argument is written back to version.txt so the built
# binaries report exactly the released version; otherwise the patch
# component is bumped (opt out with --no-bump). version.skink is
# regenerated from version.txt by `make build` below, so the compiler's
# -v output matches this release.
if [[ "$EXPLICIT_VERSION" -eq 1 ]]; then
    echo "$VERSION" > "${SCRIPT_DIR}/version.txt"
elif [[ "$NO_BUMP" -eq 0 ]]; then
    VERSION="$(awk -F. '{print $1"."$2"."($3+1)}' "${SCRIPT_DIR}/version.txt")"
    echo "$VERSION" > "${SCRIPT_DIR}/version.txt"
    info "Bumped version.txt to ${VERSION}"
fi

# The version.txt bump is deliberately NOT committed yet — it lands in
# the post-test commit stage so nothing is committed until every suite
# is green.

# ============================================================================
# Tool version sync (phase 1) — every tool in the release reports the
# compiler's version. Each tool repo keeps its version in version.skink
# (`pub const Version = "..."`, imported as `import "version"`). This step
# only rewrites the constant — the commit+push happens AFTER the builds
# (commit_push_tool_repo below) so rebuilt binaries land in the same commit
# and the GitHub tree exactly matches what ships.
# ============================================================================

# rewrite_tool_version <tool_dir> — writes pub const Version = "$VERSION".
rewrite_tool_version() {
    local tdir="$1" tname vfile
    tname="$(basename "$tdir")"
    vfile="${tdir}/version.skink"
    if [[ ! -f "$vfile" ]]; then
        warn "${tname}: no version.skink — version sync skipped"
        return 0
    fi
    if grep -q 'pub const Version = "' "$vfile"; then
        sed -i 's/^pub const Version = ".*"/pub const Version = "'"${VERSION}"'"/' "$vfile"
        info "${tname}: version.skink -> ${VERSION}"
    else
        warn "${tname}: version.skink has no 'pub const Version' line"
    fi
}

# commit_push_repo <dir> [version-path...] — commits ALL pending changes
# in the repo and pushes any unpushed commits to upstream. Runs only
# after the test stage is green. If every changed path is a version file
# (passed as extra args) the commit is "Bump version to ${VERSION}";
# otherwise the whole tree goes in one "Sync for release v${VERSION}"
# commit — the tool repos are separate from skink/ and track their built
# binaries, so this is what makes each GitHub tree match the release.
commit_push_repo() {
    local tdir="$1"; shift
    local tname
    tname="$(basename "$tdir")"
    if ! command -v git >/dev/null 2>&1 \
        || ! git -C "$tdir" rev-parse --is-inside-work-tree >/dev/null 2>&1; then
        warn "${tname}: not a git work tree — changes left uncommitted; GitHub will be behind"
        return 0
    fi
    local dirty
    dirty="$(git -C "$tdir" status --porcelain 2>/dev/null)"
    if [[ -n "$dirty" ]]; then
        # Are all changed paths version files? Then this is a pure
        # version bump; otherwise everything pending ships together.
        local msg="Sync for release v${VERSION}" nonversion="" p
        nonversion="$dirty"
        for p in "$@"; do
            nonversion="$(echo "$nonversion" | grep -vF "$p" || true)"
        done
        if [[ -z "$nonversion" ]]; then
            msg="Bump version to ${VERSION}"
        fi
        if [[ "$DRY_RUN" -eq 1 ]]; then
            info "[dry-run] git add -A + commit '${msg}' in ${tname}"
        else
            git -C "$tdir" add -A \
                && git -C "$tdir" commit -q -m "$msg" \
                || fail "failed to commit ${tname} release changes"
            info "${tname}: committed release changes ('${msg}')"
        fi
    fi
    local upstream unpushed
    upstream="$(git -C "$tdir" rev-parse --abbrev-ref '@{upstream}' 2>/dev/null || true)"
    if [[ -n "$upstream" ]]; then
        unpushed="$(git -C "$tdir" log --oneline "${upstream}..HEAD" 2>/dev/null || true)"
        if [[ -n "$unpushed" ]]; then
            if [[ "$DRY_RUN" -eq 1 ]]; then
                info "[dry-run] git push ${tname} to ${upstream}"
            else
                info "Pushing ${tname} to ${upstream}..."
                # Push is provenance, not product: a missing credential must
                # never abort artifact production. The repos are committed
                # locally either way — push manually when auth is available.
                if ! git -C "$tdir" push 2>/dev/null; then
                    warn "git push of ${tname} failed (auth?) — continuing; push manually afterward"
                fi
            fi
        fi
    else
        warn "${tname}: no upstream tracking branch — GitHub repo will not match the release"
    fi
}

for tooldir in "$LSP_DIR" "$SCALES_DIR" "$SKINKJS_DIR" "$SKINKCOV_DIR"; do
    if [[ -d "$tooldir" ]]; then
        rewrite_tool_version "$tooldir"
    fi
done

info "Building Skink release v${VERSION} for ${TARGET}"

# ============================================================================
# Portable OpenSSL linking (Linux only)
# ----------------------------------------------------------------------------
# Release binaries must run across distros, but modern Fedora ships OpenSSL
# 4 whose sonames (libssl.so.4) do not exist on Ubuntu/Debian (OpenSSL 3).
# A Fedora-built release therefore fails to start anywhere else — this is
# exactly what made the v0.2.121 stage-0 bootstrap die on CI runners.
#
# The fix: redirect -lssl/-lcrypto resolution to the OpenSSL 3 compatibility
# libraries (soname libssl.so.3), which exist on Fedora AND Debian/Ubuntu.
# We do this with a clang shim prepended to PATH — the compiler driver
# hardcodes -lssl/-lcrypto, and clang honors -L in argument order.
#
# The openssl3-devel + openssl3-libs contents are extracted unprivileged
# into a cache directory; on non-Fedora build hosts that already default to
# OpenSSL 3 (or on macOS/Windows) this whole step is unnecessary and skipped.
# ============================================================================

CLANG_SHIM_DIR=""
setup_portable_openssl() {
    [[ "$OS" == "linux" ]] || return 0
    # If the system default libssl is already soname-3, nothing to do.
    local syslib
    # awk must consume ALL input here: an early-exiting reader (grep -m1,
    # head -1, awk with exit) closes the pipe, the producer dies of SIGPIPE,
    # and pipefail surfaces that as a spurious failure (rc 141).
    syslib="$(ldconfig -p 2>/dev/null | awk '/libssl\.so/ && !f {print $NF; f=1}')"
    if [[ -n "$syslib" ]]; then
        local soname
        soname="$(objdump -p "$syslib" 2>/dev/null | awk '/SONAME/ && !f {print $2; f=1}')"
        if [[ "$soname" == "libssl.so.3" ]]; then
            info "System OpenSSL is already soname-3 — no redirect needed"
            return 0
        fi
    fi

    local cache="${XDG_CACHE_HOME:-$HOME/.cache}/skink-openssl3-compat"
    local libdir="$cache/lib64"
    if [[ ! -e "$libdir/libssl.so" ]]; then
        info "Preparing OpenSSL 3 compatibility libraries (one-time)..."
        mkdir -p "$cache/rpms" "$libdir"
        ( cd "$cache/rpms" && dnf download openssl3-devel openssl3-libs >/dev/null 2>&1 ) \
            || fail "cannot fetch openssl3-compat packages — install openssl3-devel or build on an OpenSSL-3 distro"
        local rpm extracted="$cache/extract"
        rm -rf "$extracted"; mkdir -p "$extracted"
        for rpm in "$cache/rpms"/openssl3-*x86_64.rpm; do
            [[ -f "$rpm" ]] || continue
            ( cd "$extracted" && rpm2cpio "$rpm" | cpio -idm --quiet )
        done
        cp -f "$extracted/usr/lib64/"libssl.so.3* "$extracted/usr/lib64/"libcrypto.so.3* "$libdir/" 2>/dev/null || true
        # Link the -lssl/-lcrypto resolution names at whatever 3.x version
        # the packages shipped — do not hardcode a point release.
        local sslreal cryptoreal
        sslreal="$(cd "$libdir" && ls libssl.so.3.* 2>/dev/null | sort -V | tail -1)"
        cryptoreal="$(cd "$libdir" && ls libcrypto.so.3.* 2>/dev/null | sort -V | tail -1)"
        [[ -n "$sslreal" && -n "$cryptoreal" ]] || fail "openssl3 libs missing after extraction"
        ln -sf "$sslreal" "$libdir/libssl.so"
        ln -sf "$cryptoreal" "$libdir/libcrypto.so"
        # Devel headers are not needed: the runtime C sources compile against
        # the system OpenSSL 4 headers but only use the stable OpenSSL 3 API.
    fi
    [[ -f "$libdir/libssl.so" ]] || fail "openssl3 compat cache incomplete at $libdir"

    CLANG_SHIM_DIR="$cache/clang-shim"
    mkdir -p "$CLANG_SHIM_DIR"
    cat > "$CLANG_SHIM_DIR/clang" <<SHIM
#!/bin/sh
# Generated by release.sh — redirect OpenSSL linking to portable soname-3.
exec /usr/bin/clang -L$libdir "\$@"
SHIM
    chmod +x "$CLANG_SHIM_DIR/clang"
    export PATH="$CLANG_SHIM_DIR:$PATH"
    info "OpenSSL-3 link redirect active via clang shim"
}

# Preserve the unmodified PATH: the shim redirects -lssl/-lcrypto to x86_64
# OpenSSL-3 libraries, which are incompatible with the aarch64/Windows
# cross-build linkers that run later. Native builds use the shimmed path;
# cross phases restore the original.
PRE_SHIM_PATH="$PATH"

setup_portable_openssl

# ============================================================================
# Build compiler
# ============================================================================

info "Building skink compiler..."
(
    cd "$SCRIPT_DIR"
    make clean
    # Bootstrap from the stage-0 binary already on disk when it runs. The
    # pinned-version download would otherwise chase stage0.version — which,
    # while cutting the very release it names, does not exist yet (circular
    # dependency). A missing or broken local stage-0 falls through to the
    # normal pinned download path.
    BOOTSTRAP_STAGE0=""
    if [[ -x ./stage0/skink ]] && ./stage0/skink -v >/dev/null 2>&1; then
        # The ABSOLUTE path matters: with the default './stage0/skink' string
        # the Makefile adds the file as a prerequisite, and a freshly-bumped
        # stage0.version is newer than the binary — so make would re-download
        # the very release being cut (which does not exist yet). A non-default
        # path skips the prerequisite entirely and uses the binary as-is.
        BOOTSTRAP_STAGE0="STAGE0=${SCRIPT_DIR}/stage0/skink"
        info "Bootstrapping release build from on-disk stage-0"
    fi
    # Baseline target CPU: release binaries must run on any host of their
    # architecture, not just machines as new as the build box — a binary
    # compiled -march=native can crash on older CPUs. x86-64 is the
    # architecture baseline; armv8-a is the arm64 baseline.
    RELEASE_MARCH="x86-64"
    if [[ "$ARCH" == "arm64" || "$ARCH" == "aarch64" ]]; then
        RELEASE_MARCH="armv8-a"
    fi
    SKINK_HOME="$SKINK_HOME_DIR" make build MARCH="$RELEASE_MARCH" $BOOTSTRAP_STAGE0
)
COMPILER_BIN="${SCRIPT_DIR}/skink"
[[ -f "$COMPILER_BIN" ]] || fail "Compiler build failed"

# Verify it runs
info "Verifying compiler..."
"$COMPILER_BIN" -v || fail "Compiler verification failed"

# ============================================================================
# Build LSP
# ============================================================================

LSP_BIN=""
FMT_BIN=""
if [[ -d "$LSP_DIR" ]]; then
    info "Building skink-lsp..."
    (
        cd "$LSP_DIR"
        make clean
        # Build against this repo's compiler and stdlib, not any ambient SKINK_HOME
        # (a stale /usr/local/lib/skink export would ship old sources).
        SKINK="$COMPILER_BIN" SKINK_HOME="$SKINK_HOME_DIR" make build
    )
    LSP_BIN="${LSP_DIR}/skink-lsp"
    [[ -f "$LSP_BIN" ]] || fail "LSP build failed"
    FMT_BIN="${LSP_DIR}/skinkfmt"
    [[ -f "$FMT_BIN" ]] || warn "skinkfmt not built, skipping formatter"
    info "Verifying LSP..."
    # LSP reads from stdin, just check it starts and exits on EOF
    echo "" | timeout 2 "$LSP_BIN" 2>/dev/null || true
else
    warn "skink-lsp directory not found at ${LSP_DIR}, skipping LSP"
fi

# ============================================================================
# Build scales
# ============================================================================

SCALES_BIN=""
if [[ -d "$SCALES_DIR" ]]; then
    info "Building scales..."
    (
        cd "$SCALES_DIR"
        make clean
        SKINK="$COMPILER_BIN" SKINK_HOME="$SKINK_HOME_DIR" make build
    )
    SCALES_BIN="${SCALES_DIR}/scales"
    [[ -f "$SCALES_BIN" ]] || fail "scales build failed"
    info "Verifying scales..."
    "$SCALES_BIN" -v || fail "scales verification failed"
else
    warn "scales directory not found at ${SCALES_DIR}, skipping scales"
fi

# ============================================================================
# Build skinkjs
# ============================================================================

SKINKJS_BIN=""
if [[ -d "$SKINKJS_DIR" ]]; then
    info "Building skinkjs..."
    (
        cd "$SKINKJS_DIR"
        make clean
        SKINK="$COMPILER_BIN" SKINK_HOME="$SKINK_HOME_DIR" make build
    )
    SKINKJS_BIN="${SKINKJS_DIR}/skinkjs"
    [[ -f "$SKINKJS_BIN" ]] || fail "skinkjs build failed"
    info "Verifying skinkjs..."
    "$SKINKJS_BIN" -v || fail "skinkjs verification failed"
else
    warn "skinkjs directory not found at ${SKINKJS_DIR}, skipping skinkjs"
fi

# ============================================================================
# Build skinkcov
# ============================================================================

SKINKCOV_BIN=""
if [[ -d "$SKINKCOV_DIR" ]]; then
    info "Building skinkcov..."
    (
        cd "$SKINKCOV_DIR"
        make clean
        SKINK="$COMPILER_BIN" SKINK_HOME="$SKINK_HOME_DIR" make build
    )
    SKINKCOV_BIN="${SKINKCOV_DIR}/skinkcov"
    [[ -f "$SKINKCOV_BIN" ]] || fail "skinkcov build failed"
    info "Verifying skinkcov..."
    "$SKINKCOV_BIN" -V || fail "skinkcov verification failed"
else
    warn "skinkcov directory not found at ${SKINKCOV_DIR}, skipping skinkcov"
fi

# ============================================================================
# Test stage — ALL unit tests on every project being released, run before
# ANY commit lands, so nothing uncommitted-but-tested vs committed-but-
# untested drift is possible. Suites run against the freshly built
# stage-2 compiler ($COMPILER_BIN) and this repo's stdlib, not the
# installed toolchain. Any failure terminates the release — fix, re-run.
# --skip-tests / --dry-run skip the whole stage.
# ============================================================================

if [[ "$RUN_TESTS" -eq 1 ]] && [[ "$DRY_RUN" -eq 0 ]]; then
    # skink compiler — full unit-test suite (run_tests.sh exercises every
    # std/*_test.skink plus book examples against the built binary).
    if [[ -f "${SCRIPT_DIR}/run_tests.sh" ]]; then
        info "Testing skink compiler (run_tests.sh — full suite)..."
        (cd "$SCRIPT_DIR" && bash run_tests.sh) \
            || fail "skink compiler test suite failed — release aborted"
    fi
    # skink-lsp — Python LSP-protocol suite (needs SKINK_LSP + SKINK_HOME)
    if [[ -n "$LSP_BIN" ]] && [[ -f "${LSP_DIR}/tests/lsp_test.py" ]] \
        && command -v python3 >/dev/null 2>&1; then
        info "Testing skink-lsp (tests/lsp_test.py)..."
        (cd "$LSP_DIR" && SKINK_LSP="$LSP_BIN" SKINK_HOME="$SKINK_HOME_DIR" \
            python3 tests/lsp_test.py) \
            || fail "skink-lsp test suite failed — release aborted"
    fi
    # scales / skinkjs — `skink -t` suites (harness resolves beside COMPILER_BIN)
    for _t in "$SCALES_DIR" "$SKINKJS_DIR"; do
        _tname="$(basename "$_t")"
        _tsuite="$(find "$_t" -maxdepth 1 -name '*_test.skink' 2>/dev/null | head -1 || true)"
        if [[ -n "$_tsuite" ]] && [[ -x "$COMPILER_BIN" ]]; then
            info "Testing ${_tname} ($(basename "$_tsuite"))..."
            (cd "$_t" && SKINK_HOME="$SKINK_HOME_DIR" \
                "$COMPILER_BIN" -t "$_tsuite") \
                || fail "${_tname} test suite failed — release aborted"
        fi
    done
    info "All test suites passed."
elif [[ "$RUN_TESTS" -eq 1 ]]; then
    info "[dry-run] would run all test suites (run_tests.sh, lsp_test.py, skink -t)"
else
    info "Skipping test suites (--skip-tests)"
fi

# ============================================================================
# Commit + push stage — only reached once every suite is green. Commits
# ALL pending changes in each release repo (source edits, rebuilt tracked
# binaries, version bumps) so every GitHub tree matches what ships, then
# pushes any unpushed commits to upstream. A pure version-file-only diff
# gets "Bump version to N"; anything else is one "Sync for release vN"
# commit per repo. The skink/ repo commits first — its pushed HEAD is
# what the gh release tag will point at.
# ============================================================================

# Test-stage leftovers must never land in a release commit.
for _repo in "$SCRIPT_DIR" "$LSP_DIR" "$SCALES_DIR" "$SKINKJS_DIR" "$SKINKCOV_DIR"; do
    [[ -d "$_repo" ]] && find "$_repo" -name '__skink_test_*' -delete 2>/dev/null || true
done

commit_push_repo "$SCRIPT_DIR" "version.txt" "version.skink"
for tooldir in "$LSP_DIR" "$SCALES_DIR" "$SKINKJS_DIR" "$SKINKCOV_DIR"; do
    if [[ -d "$tooldir" ]]; then
        commit_push_repo "$tooldir" "version.skink"
    fi
done

# ============================================================================
# Package archive
# ============================================================================

ARCHIVE_NAME="skink-${VERSION}-${TARGET}.tar.gz"
STAGING_DIR="$(mktemp -d)"
trap 'rm -rf "$STAGING_DIR"' EXIT

info "Packaging ${ARCHIVE_NAME}..."

# Copy binaries
cp "$COMPILER_BIN" "${STAGING_DIR}/skink"
chmod 755 "${STAGING_DIR}/skink"

if [[ -n "$LSP_BIN" ]] && [[ -f "$LSP_BIN" ]]; then
    cp "$LSP_BIN" "${STAGING_DIR}/skink-lsp"
    chmod 755 "${STAGING_DIR}/skink-lsp"
fi

if [[ -n "$FMT_BIN" ]] && [[ -f "$FMT_BIN" ]]; then
    cp "$FMT_BIN" "${STAGING_DIR}/skinkfmt"
    chmod 755 "${STAGING_DIR}/skinkfmt"
fi

if [[ -n "$SCALES_BIN" ]] && [[ -f "$SCALES_BIN" ]]; then
    cp "$SCALES_BIN" "${STAGING_DIR}/scales"
    chmod 755 "${STAGING_DIR}/scales"
fi

if [[ -n "$SKINKJS_BIN" ]] && [[ -f "$SKINKJS_BIN" ]]; then
    cp "$SKINKJS_BIN" "${STAGING_DIR}/skinkjs"
    chmod 755 "${STAGING_DIR}/skinkjs"
fi

if [[ -n "$SKINKCOV_BIN" ]] && [[ -f "$SKINKCOV_BIN" ]]; then
    cp "$SKINKCOV_BIN" "${STAGING_DIR}/skinkcov"
    chmod 755 "${STAGING_DIR}/skinkcov"
fi

# skink -t / -b resolve their harness scripts relative to argv[0], so they
# must sit beside the installed compiler binary.
for harness in skink_test.sh skink_bench.sh; do
    if [[ -f "${SCRIPT_DIR}/${harness}" ]]; then
        cp "${SCRIPT_DIR}/${harness}" "${STAGING_DIR}/${harness}"
        chmod 755 "${STAGING_DIR}/${harness}"
    fi
done

# Copy standard library (includes runtime/ subdirectory with C files)
cp -r "${SKINK_HOME_DIR}" "${STAGING_DIR}/std"
# SKILL.md is compiler-facing agent guidance. It must live at the root of
# the installed SKINK_HOME, which is the staged std/ directory.
cp "${SCRIPT_DIR}/SKILL.md" "${STAGING_DIR}/std/SKILL.md"
# Remove test files, test fixtures, and stray sync-tool temp files from
# the distributed stdlib
find "${STAGING_DIR}/std" -name '*_test*.skink' -delete
# Test data directories are fixtures for the removed test files — shipping
# them would bloat every release archive (std/vox/testdata alone is ~1 MB
# of audio/model fixtures, review 2026-12-14 follow-up 13).
find "${STAGING_DIR}/std" -type d -name testdata -prune -exec rm -rf {} +
find "${STAGING_DIR}/std" -name '__skink_test_*' -delete
find "${STAGING_DIR}/std" -name '*.insyncdl' -delete
rm -rf "${STAGING_DIR}/std/fixture_libmain" "${STAGING_DIR}/std/diamond" \
       "${STAGING_DIR}/std/compilefail" "${STAGING_DIR}/std/regress_helper.skink"
# Packaging regression guard: the test-discovery pattern is '*_test*.skink'
# rather than only '*_test.skink', because standalone regression programs
# such as json_test_marshal_string.skink carry '_test' in the middle. Fail
# the release rather than shipping test code in the stdlib.
if find "${STAGING_DIR}/std" -name '*_test*.skink' -print -quit | grep -q .; then
    fail "test files remain in staged stdlib"
fi

# Create output dir and archive
mkdir -p "$OUTPUT_DIR"
ARCHIVE_PATH="${OUTPUT_DIR}/${ARCHIVE_NAME}"
tar -czf "$ARCHIVE_PATH" -C "$STAGING_DIR" .

info "Created: ${ARCHIVE_PATH}"
info "  Size: $(du -h "$ARCHIVE_PATH" | cut -f1)"
info "  Contents:"
# tar|head can SIGPIPE under pipefail when the archive is large —
# capture the listing first, then display.
_archive_listing="$(tar -tzf "$ARCHIVE_PATH")"
echo "$_archive_listing" | head -5
echo "  ..."
info "  Total files: $(echo "$_archive_listing" | wc -l | tr -d ' ')"

# ============================================================================
# Generate SHA256 checksum
# ============================================================================

CHECKSUM_PATH="${ARCHIVE_PATH}.sha256"
sha256sum "$ARCHIVE_PATH" | awk '{print $1"  '"$(basename "$ARCHIVE_PATH")"'"}' > "$CHECKSUM_PATH"
info "Checksum: ${CHECKSUM_PATH}"

# ============================================================================
# Cross-build the linux-arm64 (Raspberry Pi) archive
# ============================================================================
# Delegates to build_pi_dist.sh, which reuses the just-built ./skink to emit
# target-agnostic LLVM IR and cross-links it against an aarch64 sysroot
# assembled from a Raspberry Pi OS image + Debian bookworm -dev packages.
# Linux hosts only — the image/sysroot tooling (fdisk, debugfs, ar) is
# Linux-specific.

ARM64_ARCHIVE_PATH=""
# Cross-builds must not see the OpenSSL-3 redirect shim: its -L path holds
# x86_64 libraries that the aarch64/Windows linkers rightly reject.
if [[ -n "$CLANG_SHIM_DIR" ]]; then
    PATH="$PRE_SHIM_PATH"
    info "OpenSSL-3 shim deactivated for cross-builds"
fi

if [[ "$SKIP_ARM64" -eq 0 && "$OS" == "linux" && "$TARGET_OS" == "linux" ]]; then
    if [[ -f "${SCRIPT_DIR}/build_pi_dist.sh" ]]; then
        info "Building linux-arm64 (Raspberry Pi) archive..."
        ARM64_ARGS=(--version "$VERSION" --output-dir "$OUTPUT_DIR")
        [[ -n "$PI_IMAGE" ]] && ARM64_ARGS+=(--image "$PI_IMAGE")
        bash "${SCRIPT_DIR}/build_pi_dist.sh" "${ARM64_ARGS[@]}"
        ARM64_ARCHIVE_PATH="${OUTPUT_DIR}/skink-${VERSION}-linux-arm64.tar.gz"
        [[ -f "$ARM64_ARCHIVE_PATH" ]] \
            || fail "arm64 build did not produce ${ARM64_ARCHIVE_PATH}"
    else
        warn "build_pi_dist.sh not found — skipping linux-arm64 archive"
    fi
elif [[ "$SKIP_ARM64" -eq 1 ]]; then
    info "Skipping linux-arm64 archive (--skip-arm64)"
fi

# ============================================================================
# Cross-build the Windows archives (x86_64 + aarch64)
# ============================================================================
# Delegates to build_windows.sh, which cross-compiles the whole toolset
# (skink, scales, skink-lsp, skinkfmt) with MinGW/llvm-mingw, bundles the
# required DLLs, the .cmd/.sh test and bench launchers, the stdlib, and
# the Linux sysroot for Windows→Linux cross builds — emitting
# dist/windows/skink-<ver>-windows-<arch>.zip.

WIN_X64_ZIP=""
WIN_A64_ZIP=""
if [[ "$SKIP_WINDOWS" -eq 0 && "$OS" == "linux" ]]; then
    if [[ -f "${SCRIPT_DIR}/build_windows.sh" ]]; then
        for warch in x86_64 aarch64; do
            info "Building Windows ${warch} archive..."
            SKINK="$COMPILER_BIN" bash "${SCRIPT_DIR}/build_windows.sh" "$VERSION" "$warch"
        done
        WIN_X64_ZIP="${SCRIPT_DIR}/dist/windows/skink-${VERSION}-windows-x86_64.zip"
        WIN_A64_ZIP="${SCRIPT_DIR}/dist/windows/skink-${VERSION}-windows-aarch64.zip"
        [[ -f "$WIN_X64_ZIP" ]] \
            || fail "Windows x86_64 build did not produce ${WIN_X64_ZIP}"
        [[ -f "$WIN_A64_ZIP" ]] \
            || fail "Windows aarch64 build did not produce ${WIN_A64_ZIP}"
    else
        warn "build_windows.sh not found — skipping Windows archives"
    fi
elif [[ "$SKIP_WINDOWS" -eq 1 ]]; then
    info "Skipping Windows archives (--skip-windows)"
fi

# ============================================================================
# Publish to GitHub releases
# ============================================================================
# Enabled by default (--no-publish / PUBLISH=0 to opt out). Creates the
# v<version> release — gh auto-creates the tag on the remote's default
# branch HEAD — or, for a rebuild of an existing version, replaces the
# assets in place with `gh release upload --clobber`.

ARTIFACTS=("$ARCHIVE_PATH" "$CHECKSUM_PATH")
if [[ -n "$ARM64_ARCHIVE_PATH" ]]; then
    ARTIFACTS+=("$ARM64_ARCHIVE_PATH" "${ARM64_ARCHIVE_PATH}.sha256")
fi
if [[ -n "$WIN_X64_ZIP" ]]; then
    ARTIFACTS+=("$WIN_X64_ZIP" "${WIN_X64_ZIP}.sha256")
fi
if [[ -n "$WIN_A64_ZIP" ]]; then
    ARTIFACTS+=("$WIN_A64_ZIP" "${WIN_A64_ZIP}.sha256")
fi

TAG="v${VERSION}"
GH_REPO=""
PUBLISH_OK=0

if [[ "$PUBLISH" -eq 1 ]]; then
    if ! command -v gh >/dev/null 2>&1; then
        warn "gh CLI not found — skipping GitHub publish (install gh to enable)"
    elif ! gh auth status >/dev/null 2>&1; then
        warn "gh is not authenticated — skipping publish (run 'gh auth login')"
    else
        # Resolve owner/repo from this repo's own remote so the release
        # lands on the right project regardless of the invoking directory.
        GH_REPO="$(git -C "$SCRIPT_DIR" remote get-url origin 2>/dev/null \
            | sed -E 's#(git@github\.com:|https://github\.com/)##; s#\.git$##')"
        [[ -n "$GH_REPO" ]] || fail "could not determine GitHub repo from ${SCRIPT_DIR}'s origin remote"

        # gh creates the tag at the remote's pushed HEAD — warn loudly if
        # local work would not be part of the tagged code.
        if [[ -n "$(git -C "$SCRIPT_DIR" status --porcelain 2>/dev/null)" ]]; then
            warn "working tree has uncommitted changes — the ${TAG} tag will NOT include them"
        fi
        UPSTREAM="$(git -C "$SCRIPT_DIR" rev-parse --abbrev-ref '@{upstream}' 2>/dev/null || true)"
        if [[ -n "$UPSTREAM" ]] && \
           [[ -n "$(git -C "$SCRIPT_DIR" log --oneline "${UPSTREAM}..HEAD" 2>/dev/null)" ]]; then
            warn "local commits are not pushed — the ${TAG} tag will NOT include them"
        fi

        if [[ "$DRY_RUN" -eq 1 ]]; then
            info "[dry-run] gh release view ${TAG} -R ${GH_REPO}"
            info "[dry-run] gh release upload ${TAG} ${ARTIFACTS[*]} -R ${GH_REPO} --clobber"
            info "[dry-run] gh release create ${TAG} ${ARTIFACTS[*]} -R ${GH_REPO} --title \"Skink v${VERSION}\" --generate-notes"
            PUBLISH_OK=1
        elif gh release view "$TAG" -R "$GH_REPO" >/dev/null 2>&1; then
            info "Release ${TAG} exists — replacing assets..."
            gh release upload "$TAG" "${ARTIFACTS[@]}" -R "$GH_REPO" --clobber
            PUBLISH_OK=1
        else
            info "Creating release ${TAG} on ${GH_REPO}..."
            gh release create "$TAG" "${ARTIFACTS[@]}" -R "$GH_REPO" \
                --title "Skink v${VERSION}" --generate-notes \
            || gh release create "$TAG" "${ARTIFACTS[@]}" -R "$GH_REPO" \
                --title "Skink v${VERSION}" --notes "Release v${VERSION}"
            PUBLISH_OK=1
        fi
    fi
else
    info "Skipping GitHub publish (--no-publish)"
fi

# ============================================================================
# Post-release install verification — runs the exact curl command the
# website publishes, installing the just-published release into the
# default prefix and asserting `skink -v` reports ${VERSION}. Only runs
# after a real publish (skipped for --no-publish / --dry-run, since the
# remote archive would be the previous release). install.sh may prompt
# for the sudo password for system dependencies — expected; this is the
# real end-user path. --skip-install-test opts out.
# ============================================================================

INSTALL_CMD="curl -fsSL https://raw.githubusercontent.com/${GH_REPO}/main/install.sh | bash"
if [[ "$PUBLISH_OK" -eq 1 ]] && [[ "$DRY_RUN" -eq 0 ]] \
    && [[ "$INSTALL_TEST" -eq 1 ]] && [[ "$OS" != "windows" ]]; then
    info "Verifying installation: ${INSTALL_CMD}"
    info "(install.sh may prompt for your sudo password for system dependencies)"
    if bash -c "$INSTALL_CMD"; then
        INSTALLED_BIN="${SKINK_PREFIX:-$HOME/.local/skink}/bin/skink"
        if [[ -x "$INSTALLED_BIN" ]]; then
            INSTALLED_VER="$("$INSTALLED_BIN" -v 2>/dev/null || true)"
            if [[ "$INSTALLED_VER" == "$VERSION" ]]; then
                info "Install verified: ${INSTALLED_BIN} reports ${INSTALLED_VER}"
            else
                fail "installed skink reports '${INSTALLED_VER}', expected '${VERSION}' — the published archive may not match this release"
            fi
        else
            fail "install.sh completed but ${INSTALLED_BIN} is missing"
        fi
    else
        fail "install.sh failed — the published release did not install cleanly"
    fi
elif [[ "$PUBLISH_OK" -eq 1 && "$DRY_RUN" -eq 0 && "$INSTALL_TEST" -eq 1 ]]; then
    info "Skipping install verification on ${OS} host"
elif [[ "$DRY_RUN" -eq 1 ]]; then
    info "[dry-run] would run: ${INSTALL_CMD}"
elif [[ "$INSTALL_TEST" -eq 0 ]]; then
    info "Skipping install verification (--skip-install-test)"
fi

# ============================================================================
# Done
# ============================================================================

echo ""
if [[ "$PUBLISH_OK" -eq 1 && "$DRY_RUN" -eq 0 ]]; then
    info "Release v${VERSION} built and published."
elif [[ "$PUBLISH_OK" -eq 1 ]]; then
    info "Release v${VERSION} built (publish dry-run only)."
else
    info "Release v${VERSION} built successfully!"
fi
echo ""
echo "  Archive:  ${ARCHIVE_PATH}"
echo "  Checksum: ${CHECKSUM_PATH}"
if [[ -n "$ARM64_ARCHIVE_PATH" ]]; then
echo "  Archive:  ${ARM64_ARCHIVE_PATH}  (linux-arm64 / Raspberry Pi)"
echo "  Checksum: ${ARM64_ARCHIVE_PATH}.sha256"
fi
if [[ -n "$WIN_X64_ZIP" ]]; then
echo "  Archive:  ${WIN_X64_ZIP}  (windows-x86_64)"
echo "  Checksum: ${WIN_X64_ZIP}.sha256"
fi
if [[ -n "$WIN_A64_ZIP" ]]; then
echo "  Archive:  ${WIN_A64_ZIP}  (windows-aarch64)"
echo "  Checksum: ${WIN_A64_ZIP}.sha256"
fi
echo ""
if [[ "$PUBLISH_OK" -eq 1 && "$DRY_RUN" -eq 0 ]]; then
    gh release view "$TAG" -R "$GH_REPO" --json url -q .url 2>/dev/null || true
elif [[ "$PUBLISH_OK" -ne 1 ]]; then
    echo "Publish manually with:"
    echo "  gh release create ${TAG} ${ARTIFACTS[*]} \\"
    echo "    --title \"Skink v${VERSION}\" --generate-notes"
fi
echo ""
