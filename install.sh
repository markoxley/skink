#!/usr/bin/env bash
# Copyright 2026 Mark Oxley. All rights reserved.
#
# Project: Skink — A self-hosted, statically-typed programming language
#          targeting LLVM IR, designed for systems programming with
#          modern ergonomics and a Go-inspired syntax.
#
# File:    install.sh
# Purpose: install.sh — Install the Skink compiler toolset from GitHub releases Usage: curl -fsSL https://raw.githubusercontent.com...
# Author:  Mark Oxley
# Created: 2026
#
# SPDX-License-Identifier: MIT
#
# See the LICENSE file in the repository root for the full license text.

#
# install.sh — Install the Skink compiler toolset from GitHub releases
#
# Usage:
#   curl -fsSL https://raw.githubusercontent.com/<repo>/main/install.sh | bash
#   curl -fsSL https://raw.githubusercontent.com/<repo>/main/install.sh | bash -s -- --version 0.2.0
#   curl -fsSL https://raw.githubusercontent.com/<repo>/main/install.sh | bash -s -- --prefix /opt/skink
#

set -euo pipefail

# ============================================================================
# Configuration (override with flags or environment variables)
# ============================================================================

# GitHub repo that hosts releases. Override with SKINK_REPO env var.
# Format: "owner/repo"
SKINK_REPO="${SKINK_REPO:-markoxley/skink}"

# Install prefix. Override with --prefix or SKINK_PREFIX env var.
SKINK_PREFIX="${SKINK_PREFIX:-$HOME/.local/skink}"

# Version to install. "latest" fetches the most recent release.
# Override with --version or SKINK_VERSION env var.
SKINK_VERSION="${SKINK_VERSION:-latest}"

# Architecture override. Empty = detect via uname. Accepts x86_64/amd64
# and arm64/aarch64; useful for fetching the arm64 archive from an x86
# machine (e.g. to side-load onto a Raspberry Pi).
SKINK_ARCH="${SKINK_ARCH:-}"

# Whether to update shell config files. Set to 0 to skip.
UPDATE_SHELL_RC="${UPDATE_SHELL_RC:-1}"

# Whether to install system dependencies (clang, dev libraries, git, SDL2).
# Set to 0 to skip, or pass --no-deps.
INSTALL_DEPS="${INSTALL_DEPS:-1}"

# ============================================================================
# Helpers
# ============================================================================

info()  { printf "\033[1;34m==>\033[0m %s\n" "$*"; }
warn()  { printf "\033[1;33mwarn:\033[0m %s\n" "$*"; }
error() { printf "\033[1;31merror:\033[0m %s\n" "$*" >&2; }
fail()  { error "$*"; exit 1; }

# ============================================================================
# Banner
# ============================================================================

printf "\033[1;96m   ███████╗██╗  ██╗██╗███╗   ██╗██╗  ██╗
   ██╔════╝██║ ██╔╝██║████╗  ██║██║ ██╔╝
   ███████╗█████╔╝ ██║██╔██╗ ██║█████╔╝ 
   ╚════██║██╔═██╗ ██║██║╚██╗██║██╔═██╗ 
   ███████║██║  ██╗██║██║ ╚████║██║  ██╗
   ╚══════╝╚═╝  ╚═╝╚═╝╚═╝  ╚═══╝╚═╝  ╚═╝\033[0m\n"

# ============================================================================
# Parse arguments
# ============================================================================

while [[ $# -gt 0 ]]; do
    case "$1" in
        --version)
            SKINK_VERSION="$2"
            shift 2
            ;;
        --arch)
            SKINK_ARCH="$2"
            shift 2
            ;;
        --prefix)
            SKINK_PREFIX="$2"
            shift 2
            ;;
        --repo)
            SKINK_REPO="$2"
            shift 2
            ;;
        --no-shell-rc)
            UPDATE_SHELL_RC=0
            shift
            ;;
        --no-deps)
            INSTALL_DEPS=0
            shift
            ;;
        --allow-unverified)
            # Explicit opt-out of archive checksum verification. Without
            # this flag the installer fails closed when it cannot verify
            # the downloaded archive (VULN-28).
            ALLOW_UNVERIFIED=1
            shift
            ;;
        --help|-h)
            cat <<EOF
Skink installer — installs the Skink compiler toolset from GitHub releases.

Usage:
  $0 [options]

Options:
  --version <ver>    Version to install (default: latest)
  --arch <arch>      Override detected architecture: x86_64 or arm64
                     (aarch64, e.g. a 64-bit Raspberry Pi)
  --prefix <path>    Install prefix (default: ~/.local/skink)
  --repo <owner/repo>  GitHub repo hosting releases (default: markoxley/skink)
  --no-shell-rc      Skip updating shell config files
  --no-deps          Skip installing system dependencies
  --allow-unverified Proceed even if the archive checksum cannot be verified
  --help             Show this help message

Environment variables:
  SKINK_REPO         Same as --repo
  SKINK_PREFIX       Same as --prefix
  SKINK_VERSION      Same as --version
  SKINK_ARCH         Same as --arch
  UPDATE_SHELL_RC    Set to 0 to skip shell config updates
  INSTALL_DEPS       Set to 0 to skip system dependency installation
EOF
            exit 0
            ;;
        *)
            fail "Unknown option: $1 (use --help for usage)"
            ;;
    esac
done

# ============================================================================
# Detect platform
# ============================================================================

OS="$(uname -s)"
ARCH="$(uname -m)"

case "$OS" in
    Linux)  OS="linux" ;;
    Darwin) OS="darwin" ;;
    *)      fail "Unsupported OS: $OS (only Linux and macOS are supported)" ;;
esac

# --arch / SKINK_ARCH wins over uname so the arm64 archive can be fetched
# from an x86 machine.
ARCH="${SKINK_ARCH:-$ARCH}"

case "$ARCH" in
    x86_64|amd64) ARCH="x86_64" ;;
    aarch64|arm64) ARCH="arm64" ;;
    *)             fail "Unsupported architecture: $ARCH (only x86_64 and arm64 are supported)" ;;
esac

if [[ -n "$SKINK_ARCH" ]]; then
    info "Platform: ${OS}/${ARCH} (architecture overridden)"
else
    info "Detected platform: ${OS}/${ARCH}"
fi

# The prebuilt release binaries are linked against glibc (the release
# archives are built on a Debian bookworm sysroot). On musl-libc systems —
# Alpine, some embedded/ARM boards — they install cleanly but cannot exec.
# Warn rather than fail: the user may still want the stdlib + sources, or
# to install deps ahead of a from-source build.
if [[ "$OS" == "linux" ]]; then
    IS_MUSL=0
    if ldd --version 2>&1 | grep -qi "musl"; then
        IS_MUSL=1
    elif [[ -e "/lib/ld-musl-$(uname -m).so.1" ]]; then
        IS_MUSL=1
    fi
    if [[ "$IS_MUSL" -eq 1 ]]; then
        warn "This system uses musl libc, but the prebuilt binaries are linked against glibc."
        warn "They will install but will NOT run — a from-source build is required on musl."
    fi
fi

# ============================================================================
# Install system dependencies
# ============================================================================
# Compiling a Skink program invokes clang on the emitted LLVM IR plus the C
# runtime sources, linking against OpenSSL, zlib, sqlite3, pthread/dl/m, and
# the OpenMP header (omp.h, used by std/runtime/tensor_rt.c). `scales`
# shells out to git when fetching packages, and programs that import std/ui
# additionally need the SDL2 dev files. Executing skinkjs output requires a
# JavaScript runtime (e.g. node), which is left to the user.

# SUDO is intentionally unquoted at call sites so an empty value disappears.
SUDO=""
if [[ "${EUID:-$(id -u)}" -ne 0 ]] && command -v sudo >/dev/null 2>&1; then
    SUDO="sudo"
fi

manual_deps_hint() {
    warn "Install the dependencies manually, or re-run with --no-deps:"
    case "$OS" in
        linux)
            echo "    Debian/Ubuntu:  apt-get install clang build-essential libssl-dev zlib1g-dev libsqlite3-dev libomp-dev libsdl2-dev git"
            echo "    Fedora/RHEL:    dnf install clang gcc openssl-devel zlib-devel sqlite-devel libomp-devel SDL2-devel git"
            echo "    Arch:           pacman -S clang gcc binutils openssl zlib sqlite openmp sdl2 git"
            echo "    Alpine:         apk add clang gcc musl-dev openssl-dev zlib-dev sqlite-dev sdl2-dev git"
            ;;
        darwin)
            echo "    xcode-select --install"
            echo "    brew install openssl@3 sqlite libomp sdl2"
            ;;
    esac
}

install_deps_linux() {
    local ok=1
    if command -v apt-get >/dev/null 2>&1; then
        $SUDO apt-get update || ok=0
        if [[ "$ok" -eq 1 ]]; then
            # DEBIAN_FRONTEND must come after sudo — a leading VAR=... would be
            # stripped by sudo's env_reset before reaching apt-get.
            $SUDO env DEBIAN_FRONTEND=noninteractive apt-get install -y \
                clang build-essential git \
                libssl-dev zlib1g-dev libsqlite3-dev libomp-dev libsdl2-dev || ok=0
        fi
    elif command -v dnf >/dev/null 2>&1; then
        $SUDO dnf install -y clang gcc git \
            openssl-devel zlib-devel sqlite-devel libomp-devel SDL2-devel || ok=0
    elif command -v yum >/dev/null 2>&1; then
        $SUDO yum install -y clang gcc git \
            openssl-devel zlib-devel sqlite-devel SDL2-devel || ok=0
        # libomp-devel is missing from some RHEL-family repos; keep it best-effort.
        $SUDO yum install -y libomp-devel \
            || warn "libomp-devel unavailable; omp.h may be missing (needed by the tensor runtime)"
    elif command -v pacman >/dev/null 2>&1; then
        $SUDO pacman -S --needed --noconfirm clang gcc binutils git \
            openssl zlib sqlite openmp sdl2 || ok=0
    elif command -v zypper >/dev/null 2>&1; then
        $SUDO zypper install -y clang gcc git \
            libopenssl-devel zlib-devel sqlite3-devel libomp-devel libSDL2-devel || ok=0
    elif command -v apk >/dev/null 2>&1; then
        $SUDO apk add clang gcc musl-dev git \
            openssl-dev zlib-dev sqlite-dev sdl2-dev || ok=0
        # The OpenMP dev package name varies across Alpine releases.
        $SUDO apk add libomp-dev 2>/dev/null || $SUDO apk add openmp-dev 2>/dev/null \
            || warn "OpenMP dev package not found; omp.h may be missing (needed by the tensor runtime)"
    else
        warn "No supported package manager found (apt-get, dnf, yum, pacman, zypper, apk)."
        manual_deps_hint
        return 0
    fi
    if [[ "$ok" -eq 0 ]]; then
        warn "Dependency installation reported errors; some packages may be missing."
        manual_deps_hint
    fi
}

install_deps_macos() {
    if ! xcode-select -p >/dev/null 2>&1; then
        warn "Xcode Command Line Tools not found (provides clang and git)."
        warn "Run 'xcode-select --install' to install them."
    fi
    # brew may be installed but not yet on PATH (e.g. fresh install where the
    # shellenv line has not been added to the shell profile).
    local brew_bin=""
    if command -v brew >/dev/null 2>&1; then
        brew_bin="brew"
    elif [[ -x /opt/homebrew/bin/brew ]]; then
        brew_bin="/opt/homebrew/bin/brew"
    elif [[ -x /usr/local/bin/brew ]]; then
        brew_bin="/usr/local/bin/brew"
    fi
    if [[ -n "$brew_bin" ]]; then
        "$brew_bin" install openssl@3 sqlite libomp sdl2 \
            || warn "brew install reported errors; some packages may be missing."
    else
        warn "Homebrew not found; cannot install OpenSSL/OpenMP/SDL2 automatically."
        manual_deps_hint
    fi
}

if [[ "$INSTALL_DEPS" -eq 1 ]]; then
    info "Installing system dependencies..."
    if [[ "$OS" == "darwin" ]]; then
        install_deps_macos
    elif [[ -z "$SUDO" && "$(id -u)" -ne 0 ]]; then
        warn "Not running as root and sudo is unavailable; skipping dependency installation."
        manual_deps_hint
    else
        install_deps_linux
    fi
else
    info "Skipping dependency installation (--no-deps)"
fi

# ============================================================================
# Resolve version
# ============================================================================

if [[ "$SKINK_VERSION" == "latest" ]]; then
    info "Fetching latest release version from GitHub..."
    if command -v gh >/dev/null 2>&1; then
        SKINK_VERSION="$(gh release view --repo "$SKINK_REPO" --json tagName --jq .tagName 2>/dev/null || true)"
    fi
    if [[ -z "$SKINK_VERSION" ]]; then
        # Avoid parsing JSON with grep/sed: /releases/latest is a stable
        # redirect endpoint whose Location header carries the tag. This also
        # avoids the unauthenticated GitHub API rate limit for most users.
        latest_url="$(curl -fsSI "https://github.com/${SKINK_REPO}/releases/latest" 2>/dev/null \
            | tr -d '\r' | awk 'tolower($1) == "location:" {print $2}' | tail -1)"
        SKINK_VERSION="${latest_url##*/}"
    fi
    [[ -z "$SKINK_VERSION" ]] && fail "Could not determine latest release version"
fi

# Strip leading 'v' if present, then reject anything that does not look like
# the numeric release versions produced by release.sh. This prevents a bad
# network/API response from becoming part of a download path or URL.
SKINK_VERSION="${SKINK_VERSION#v}"
if ! [[ "$SKINK_VERSION" =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]]; then
    fail "Invalid Skink release version '${SKINK_VERSION}'"
fi

info "Installing Skink version ${SKINK_VERSION}"

# ============================================================================
# Download archive
# ============================================================================

ARCHIVE_NAME="skink-${SKINK_VERSION}-${OS}-${ARCH}.tar.gz"
DOWNLOAD_URL="https://github.com/${SKINK_REPO}/releases/download/v${SKINK_VERSION}/${ARCHIVE_NAME}"

TMPDIR="$(mktemp -d)"
trap 'rm -rf "$TMPDIR"' EXIT

ARCHIVE_PATH="${TMPDIR}/${ARCHIVE_NAME}"

info "Downloading ${ARCHIVE_NAME}..."
info "  ${DOWNLOAD_URL}"

curl -fsSL -o "$ARCHIVE_PATH" "$DOWNLOAD_URL" \
    || fail "Download failed. Check that release v${SKINK_VERSION} exists for ${OS}/${ARCH}."

# Verify the SHA256 checksum published alongside the archive. Fails
# closed: an unverifiable install (no checksum tool or no .sha256 file)
# aborts unless --allow-unverified was given, so a tampered release or
# stripped checksum can never silently install (VULN-28).
ALLOW_UNVERIFIED="${ALLOW_UNVERIFIED:-0}"

sha256_check() {
    # $1 = .sha256 file, run inside TMPDIR. Prefer sha256sum; fall back
    # to BSD/macOS shasum -a 256.
    if command -v sha256sum >/dev/null 2>&1; then
        sha256sum -c "$1"
    elif command -v shasum >/dev/null 2>&1; then
        shasum -a 256 -c "$1"
    else
        return 127
    fi
}

if curl -fsSL -o "${ARCHIVE_PATH}.sha256" "${DOWNLOAD_URL}.sha256"; then
    info "Verifying checksum..."
    verify_rc=0
    (cd "$TMPDIR" && sha256_check "${ARCHIVE_NAME}.sha256") || verify_rc=$?
    if [[ $verify_rc -eq 127 && "$ALLOW_UNVERIFIED" == "1" ]]; then
        warn "No sha256sum/shasum available; continuing unverified (--allow-unverified)"
    elif [[ $verify_rc -ne 0 ]]; then
        fail "Checksum verification failed for ${ARCHIVE_NAME}"
    fi
elif [[ "$ALLOW_UNVERIFIED" == "1" ]]; then
    warn "No checksum file for v${SKINK_VERSION}; continuing unverified (--allow-unverified)"
else
    fail "No checksum file found for v${SKINK_VERSION} (refusing unverified install; pass --allow-unverified to override)"
fi

# ============================================================================
# Install
# ============================================================================

info "Installing to ${SKINK_PREFIX}..."

SKINK_BIN_DIR="${SKINK_PREFIX}/bin"
SKINK_HOME_DIR="${SKINK_PREFIX}/std"

mkdir -p "$SKINK_PREFIX"

# Extract into a temp staging dir, then move into place. Validate every
# archive member first: release tarballs should contain only regular files
# and directories beneath the extraction root. Rejecting absolute paths,
# parent traversal, and link members prevents a malicious or corrupt archive
# from writing outside the staging directory (the same tar-slip class fixed
# in scales, VULN-21).
validate_archive_members() {
    local archive="$1"
    local verbose_listing member type path
    verbose_listing="$(tar -tvzf "$archive" 2>/dev/null)" || return 1
    while IFS= read -r member; do
        [[ -z "$member" ]] && continue
        type="${member:0:1}"
        # bsdtar and GNU tar both use the first column for the entry type.
        # Accept directories and regular files only; symlinks/hardlinks can
        # point outside the extraction root even when their names look safe.
        case "$type" in
            d|-) ;;
            *) return 2 ;;
        esac
        # Strip the metadata columns. GNU tar's verbose format is:
        #   type+perms user/group size date time path
        # so the path is the sixth whitespace-separated field onward.
        path="$(printf '%s\n' "$member" | awk '{for (i=6; i<=NF; i++) { if (i > 6) printf " "; printf "%s", $i }}')"
        path="${path#./}"
        [[ -z "$path" || "$path" == "." ]] && continue
        case "$path" in
            /*|..|../*|*/..|*/../*|*//*|*:*) return 4 ;;
        esac
    done <<< "$verbose_listing"
    return 0
}

STAGING="${TMPDIR}/staging"
mkdir -p "$STAGING"
if ! validate_archive_members "$ARCHIVE_PATH"; then
    fail "Archive ${ARCHIVE_NAME} contains unsafe or unsupported members; refusing extraction"
fi
tar -xzf "$ARCHIVE_PATH" -C "$STAGING" --no-same-owner --no-same-permissions 2>/dev/null \
    || tar -xzf "$ARCHIVE_PATH" -C "$STAGING"

# Expected archive layout:
#   skink              (compiler binary)
#   skink-lsp          (LSP binary)
#   skinkfmt           (source formatter binary)
#   scales             (package manager binary)
#   skinkjs            (JavaScript transpiler binary)
#   skinkcov           (coverage reporter invoked by `skink cover`)
#   skink_test.sh      (test runner invoked by `skink -t`)
#   skink_bench.sh     (benchmark runner invoked by `skink -b`)
#   std/               (standard library .skink files plus SKILL.md agent guidance)
#   runtime/           (C runtime files)

# Install binaries
mkdir -p "${SKINK_PREFIX}/bin"
if [[ -f "${STAGING}/skink" ]]; then
    cp -f "${STAGING}/skink" "${SKINK_PREFIX}/bin/"
    chmod 755 "${SKINK_PREFIX}/bin/skink"
    info "  Installed: bin/skink"
else
    warn "  skink binary not found in archive"
fi

if [[ -f "${STAGING}/skink-lsp" ]]; then
    cp -f "${STAGING}/skink-lsp" "${SKINK_PREFIX}/bin/"
    chmod 755 "${SKINK_PREFIX}/bin/skink-lsp"
    info "  Installed: bin/skink-lsp"
else
    warn "  skink-lsp binary not found in archive (LSP support optional)"
fi

if [[ -f "${STAGING}/skinkfmt" ]]; then
    cp -f "${STAGING}/skinkfmt" "${SKINK_PREFIX}/bin/"
    chmod 755 "${SKINK_PREFIX}/bin/skinkfmt"
    info "  Installed: bin/skinkfmt"
fi

if [[ -f "${STAGING}/scales" ]]; then
    cp -f "${STAGING}/scales" "${SKINK_PREFIX}/bin/"
    chmod 755 "${SKINK_PREFIX}/bin/scales"
    info "  Installed: bin/scales"
fi

if [[ -f "${STAGING}/skinkjs" ]]; then
    cp -f "${STAGING}/skinkjs" "${SKINK_PREFIX}/bin/"
    chmod 755 "${SKINK_PREFIX}/bin/skinkjs"
    info "  Installed: bin/skinkjs"
fi

if [[ -f "${STAGING}/skinkcov" ]]; then
    cp -f "${STAGING}/skinkcov" "${SKINK_PREFIX}/bin/"
    chmod 755 "${SKINK_PREFIX}/bin/skinkcov"
    info "  Installed: bin/skinkcov"
fi

for harness in skink_test.sh skink_bench.sh; do
    if [[ -f "${STAGING}/${harness}" ]]; then
        cp -f "${STAGING}/${harness}" "${SKINK_PREFIX}/bin/"
        chmod 755 "${SKINK_PREFIX}/bin/${harness}"
        info "  Installed: bin/${harness}"
    fi
done

# Install standard library (includes runtime/ subdirectory with C files)
if [[ -d "${STAGING}/std" ]]; then
    rm -rf "${SKINK_PREFIX}/std"
    cp -r "${STAGING}/std" "${SKINK_PREFIX}/std"
    info "  Installed: std/ ($(find "${SKINK_PREFIX}/std" -name '*.skink' | wc -l | tr -d ' ') modules, $(find "${SKINK_PREFIX}/std/runtime" -name '*.c' 2>/dev/null | wc -l | tr -d ' ') runtime files)"
    if [[ -f "${SKINK_HOME_DIR}/SKILL.md" ]]; then
        info "  Installed: std/SKILL.md"
    else
        warn "  SKILL.md missing from archive; agent guidance will not be installed"
    fi
else
    warn "  std/ directory not found in archive"
fi

# ============================================================================
# Update shell config
# ============================================================================

add_to_rc() {
    local rc_file="$1"
    local shell_name="$2"

    # Check if already configured
    if [[ -f "$rc_file" ]] && grep -q "SKINK_HOME" "$rc_file" 2>/dev/null; then
        info "Shell config already has Skink paths: ${rc_file}"
        return 0
    fi

    info "Updating ${rc_file}..."

    {
        echo ""
        echo "# Skink compiler toolset"
        echo "export SKINK_HOME=\"${SKINK_HOME_DIR}\""
        echo "export PATH=\"${SKINK_BIN_DIR}:\$PATH\""
    } >> "$rc_file"
}

if [[ "$UPDATE_SHELL_RC" -eq 1 ]]; then
    # Detect which shell config files exist and update them
    UPDATED_ANY=0

    # Bash
    if [[ -f "$HOME/.bashrc" ]]; then
        add_to_rc "$HOME/.bashrc" "bash"
        UPDATED_ANY=1
    fi
    if [[ -f "$HOME/.bash_profile" ]]; then
        add_to_rc "$HOME/.bash_profile" "bash"
        UPDATED_ANY=1
    fi

    # Zsh
    if [[ -f "$HOME/.zshrc" ]]; then
        add_to_rc "$HOME/.zshrc" "zsh"
        UPDATED_ANY=1
    fi

    # Fish
    FISH_CONFIG="$HOME/.config/fish/config.fish"
    if [[ -f "$FISH_CONFIG" ]]; then
        if ! grep -q "SKINK_HOME" "$FISH_CONFIG" 2>/dev/null; then
            info "Updating ${FISH_CONFIG}..."
            {
                echo ""
                echo "# Skink compiler toolset"
                echo "set -gx SKINK_HOME \"${SKINK_HOME_DIR}\""
                echo "set -gx PATH \"${SKINK_BIN_DIR}\" \$PATH"
            } >> "$FISH_CONFIG"
            UPDATED_ANY=1
        else
            info "Shell config already has Skink paths: ${FISH_CONFIG}"
        fi
    fi

    # Generic .profile (fallback)
    if [[ "$UPDATED_ANY" -eq 0 ]] && [[ -f "$HOME/.profile" ]]; then
        add_to_rc "$HOME/.profile" "sh"
        UPDATED_ANY=1
    fi

    if [[ "$UPDATED_ANY" -eq 0 ]]; then
        warn "No shell config file found (.bashrc, .zshrc, .profile, config.fish)."
        warn "Add these lines to your shell config manually:"
        echo ""
        echo "  export SKINK_HOME=\"${SKINK_HOME_DIR}\""
        echo "  export PATH=\"${SKINK_BIN_DIR}:\$PATH\""
        echo ""
    fi
fi

# ============================================================================
# Post-install verification
# ============================================================================

# Fail closed if the installed compiler cannot execute at all. This catches
# wrong-architecture archives, truncated copies, and missing runtime linkage
# before the user discovers them in a later shell.
if [[ ! -x "${SKINK_BIN_DIR}/skink" ]]; then
    fail "Installed compiler is missing or not executable: ${SKINK_BIN_DIR}/skink"
fi
if ! SKINK_HOME="$SKINK_HOME_DIR" "${SKINK_BIN_DIR}/skink" -v >/dev/null 2>&1; then
    fail "Installed compiler failed its post-install 'skink -v' smoke check"
fi

# ============================================================================
# Done
# ============================================================================

echo ""
info "Skink ${SKINK_VERSION} installed successfully!"
echo ""
echo "  Binary:     ${SKINK_BIN_DIR}/skink"
if [[ -f "${SKINK_BIN_DIR}/skink-lsp" ]]; then
    echo "  LSP:        ${SKINK_BIN_DIR}/skink-lsp"
fi
if [[ -f "${SKINK_BIN_DIR}/skinkfmt" ]]; then
    echo "  Formatter:  ${SKINK_BIN_DIR}/skinkfmt"
fi
if [[ -f "${SKINK_BIN_DIR}/scales" ]]; then
    echo "  Scales:     ${SKINK_BIN_DIR}/scales"
fi
if [[ -f "${SKINK_BIN_DIR}/skinkjs" ]]; then
    echo "  SkinkJS:    ${SKINK_BIN_DIR}/skinkjs"
fi
if [[ -f "${SKINK_BIN_DIR}/skinkcov" ]]; then
    echo "  Coverage:   ${SKINK_BIN_DIR}/skinkcov"
fi
echo "  Stdlib:     ${SKINK_HOME_DIR}"
echo "  Runtime:    ${SKINK_HOME_DIR}/runtime"
if [[ -f "${SKINK_HOME_DIR}/SKILL.md" ]]; then
    echo "  Agent skill: ${SKINK_HOME_DIR}/SKILL.md"
fi
echo ""

if [[ "$UPDATE_SHELL_RC" -eq 1 ]]; then
    echo "Restart your shell or run:"
    echo "  source ~/.bashrc   (or ~/.zshrc, etc.)"
    echo ""
fi

# Post-install sanity check: skink shells out to clang to compile programs
# and scales shells out to git to fetch packages. Warn if either is still
# missing so a skipped/failed dependency install is visible.
MISSING_TOOLS=""
command -v clang >/dev/null 2>&1 || MISSING_TOOLS="${MISSING_TOOLS} clang"
command -v git   >/dev/null 2>&1 || MISSING_TOOLS="${MISSING_TOOLS} git"
if [[ -n "$MISSING_TOOLS" ]]; then
    warn "Missing tools:${MISSING_TOOLS}"
    warn "  clang is required to compile Skink programs; git is required by scales."
fi
if [[ -f "${SKINK_BIN_DIR}/skinkjs" ]] && ! command -v node >/dev/null 2>&1; then
    info "Note: executing skinkjs output requires a JavaScript runtime (e.g. node),"
    info "  which was not installed."
fi

echo "Verify with:"
echo "  skink -v"
echo ""
echo "Learn more at:"
echo "  https://skink-lang.uk"
echo ""
echo "Modules:"
echo "  https://github.com/markoxley/awesome-skink"
echo ""
echo "Let's get skinking! 🦎"
echo ""
