# Makefile for skink-pure (Self-Hosted Skink Compiler)
# Usage:
#   make              - build the self-hosted skink compiler binary
#   make stage2       - build stage 2 compiler using stage 1 to verify self-hosting
#   make install      - build and install the toolset to ~/.local/skink
#   make install-only - install pre-built binaries and standard library
#   make uninstall    - remove the toolset and standard library
#   make clean        - remove build artifacts
#   make help         - show this help message

# Installation directories (override with make SKINK_PREFIX=/custom/path).
# The default matches install.sh's layout so `make install` and the curl
# installer land in the same place:
#   $SKINK_PREFIX/bin/{skink, skink-lsp, skinkfmt, scales, skinkjs, skink_test.sh, skink_bench.sh}
#   $SKINK_PREFIX/std/    (stdlib sources + runtime/ C support + SKILL.md,
#                          as in the release archive — SKINK_HOME points here)
SKINK_PREFIX ?= $(HOME)/.local/skink
BINDIR       ?= $(SKINK_PREFIX)/bin
STDLIB_DIR   ?= $(SKINK_PREFIX)/std
# Sibling repos that supply the LSP + formatter, scales package manager, and skinkjs transpiler binaries
LSP_DIR      ?= $(abspath ../tools/skink-lsp)
SCALES_DIR   ?= $(abspath ../tools/scales)
SKINKJS_DIR  ?= $(abspath ../tools/skinkjs)
SKINKCOV_DIR ?= $(abspath ../tools/skinkcov)

# Compiler and tool settings. The self-hosted compiler must be built from a
# known stage-0 release rather than whatever skink happens to be on PATH:
# otherwise clean checkouts are unbootstrappable and different machines can
# silently compile different compilers. The pin can still be overridden
# explicitly with `make STAGE0=/path/to/skink` for cross/bootstrap work.
SKINK_BIN   := skink
STAGE0      ?= ./stage0/skink
STAGE0_VERSION_FILE := stage0.version
CLANG       ?= clang

# Version file handling
VERSION_FILE := version.txt
VERSION_SKINK := version.skink

# Read the current version for display and seeding
VERSION     ?= $(shell cat $(VERSION_FILE) 2>/dev/null || echo "0.0.0-dev")

# Helper: use sudo if not running as root
SUDO        := $(shell if [ `id -u` -ne 0 ]; then echo sudo; fi)

# Source directories. `std/` is the single canonical SKINK_HOME layout: it
# contains both the standard-library modules and runtime/. The historical
# bootstrap-home/ and top-level runtime/ mirrors only duplicated these files
# and made drift possible.
STD_DIR        ?= ./std
RUNTIME_DIR    ?= ./std/runtime

# Standard library files to install (test files and test fixtures are
# excluded, matching release.sh). The glob is '*_test*.skink' — the same
# pattern run_tests.sh uses to discover suites — so stray duplicates like
# "x_test (2).skink" are excluded too (their embedded spaces would
# otherwise split into bogus prerequisites and break the build).
STD_FILES     := $(shell find $(STD_DIR) -maxdepth 2 -name '*.skink' \
    ! -name '*_test*.skink' ! -name 'regress_helper.skink' \
    ! -path '$(STD_DIR)/runtime/*' ! -path '$(STD_DIR)/compilefail/*' \
    ! -path '$(STD_DIR)/diamond/*' ! -path '$(STD_DIR)/fixture_libmain/*')
RUNTIME_FILES := $(wildcard $(RUNTIME_DIR)/*.c)
RUNTIME_HEADERS := $(wildcard $(RUNTIME_DIR)/*.h)
RUNTIME_LL    := $(wildcard $(RUNTIME_DIR)/*.ll)
# Vendored headers (e.g. runtime/vendor/nuklear*.h) are included by
# ui_rt.c as "vendor/..." — they must install under runtime/vendor/.
RUNTIME_VENDOR := $(wildcard $(RUNTIME_DIR)/vendor/*.h)

# Default goal must be set before the first concrete target
.DEFAULT_GOAL := all

# Target CPU for the compiler binary. `native` is fastest for local use but
# produces binaries that can crash on older CPUs — release.sh overrides this
# with baseline x86-64 for portability across hosts.
MARCH ?= native

# Download the pinned stage-0 compiler. Only the exact `./skink` archive
# member is extracted, so even a malformed release tarball cannot use tar
# path traversal here. The published SHA-256 checksum is verified before
# extraction. This target is deliberately small and independent of install.sh:
# it is a bootstrap step, not a user installation.
./stage0/skink: $(STAGE0_VERSION_FILE)
	@set -e; \
	version=$$(cat $(STAGE0_VERSION_FILE)); \
	case "$$(uname -s)" in \
		Linux) os=linux ;; \
		Darwin) os=darwin ;; \
		*) echo "unsupported stage-0 bootstrap OS: $$(uname -s)" >&2; exit 1 ;; \
	esac; \
	case "$$(uname -m)" in \
		x86_64|amd64) arch=x86_64 ;; \
		arm64|aarch64) arch=arm64 ;; \
		*) echo "unsupported stage-0 bootstrap architecture: $$(uname -m)" >&2; exit 1 ;; \
	esac; \
	archive="skink-$${version}-$${os}-$${arch}.tar.gz"; \
	url="https://github.com/markoxley/skink/releases/download/v$${version}/$${archive}"; \
	tmpdir=$$(mktemp -d); \
	trap 'rm -rf "$$tmpdir"' EXIT; \
	echo "Downloading pinned stage-0 compiler v$$version ($$os/$$arch)..."; \
	if ! curl -fsSL -o "$$tmpdir/$$archive" "$$url"; then \
		echo "error: no stage-0 asset $$archive in release v$$version." >&2; \
		echo "Published releases currently ship linux-x86_64, linux-arm64, and" >&2; \
		echo "Windows assets only — macOS (darwin) has no prebuilt stage-0 yet." >&2; \
		echo "Workaround: build a stage-0 compiler on any supported host, copy it" >&2; \
		echo "here, and run 'make STAGE0=/path/to/skink'." >&2; \
		exit 1; \
	fi; \
	curl -fsSL -o "$$tmpdir/$$archive.sha256" "$$url.sha256"; \
	if command -v sha256sum >/dev/null 2>&1; then \
		(cd "$$tmpdir" && sha256sum -c "$$archive.sha256"); \
	elif command -v shasum >/dev/null 2>&1; then \
		(cd "$$tmpdir" && shasum -a 256 -c "$$archive.sha256"); \
	else \
		echo "sha256sum or shasum is required to verify stage0" >&2; exit 1; \
	fi; \
	mkdir -p "$$tmpdir/extract" ./stage0; \
	tar -xzf "$$tmpdir/$$archive" -C "$$tmpdir/extract" ./skink; \
	install -m 755 "$$tmpdir/extract/skink" ./stage0/skink; \
	./stage0/skink -v >/dev/null; \
	echo "stage0 ready: ./stage0/skink v$$version"

ifeq ($(STAGE0),./stage0/skink)
STAGE0_PREREQ := ./stage0/skink
else
STAGE0_PREREQ :=
endif

# version.txt is release-controlled source input. Refuse to invent a
# version silently: a missing file indicates a broken checkout or release
# tree, and falling back to a stale hard-coded version produced incorrect
# compiler version strings in the past.
$(VERSION_FILE):
	@echo "error: $(VERSION_FILE) is missing; restore it before building" >&2
	@exit 1

# Generate the Skink version module from version.txt
$(VERSION_SKINK): $(VERSION_FILE)
	@echo '// Copyright 2026 Mark Oxley. All rights reserved.' > $@
	@echo '//' >> $@
	@echo '// Project: Skink — A self-hosted, statically-typed programming language' >> $@
	@echo '//          targeting LLVM IR, designed for systems programming with' >> $@
	@echo '//          modern ergonomics and a Go-inspired syntax.' >> $@
	@echo '//' >> $@
	@echo '// File:    version.skink' >> $@
	@echo '// Purpose: Generated module that exports the current Skink version string.' >> $@
	@echo '// Author:  Mark Oxley' >> $@
	@echo '// Created: 2026' >> $@
	@echo '//' >> $@
	@echo '// SPDX-License-Identifier: MIT' >> $@
	@echo '//' >> $@
	@echo '// See the LICENSE file in the repository root for the full license text.' >> $@
	@echo '' >> $@
	@echo 'module version' >> $@
	@echo '' >> $@
	@echo 'pub const Version = "$(VERSION)"' >> $@

# Bump the build component of the version — invoked by release.sh only.
# Ordinary builds (stage1/stage2/install) must not advance version.txt.
bump-version: $(VERSION_FILE)
	@awk -F. '{print $$1"."$$2"."($$3+1)}' $(VERSION_FILE) > $(VERSION_FILE).tmp && mv $(VERSION_FILE).tmp $(VERSION_FILE)

.PHONY: all build stage1 stage2 test test-asan test-valgrind test-fuzz coverage check lsp-build scales-build skinkjs-build skinkcov-build install install-only install-files install-deps uninstall clean help release dist

# Default target: build stage 1 self-hosted compiler
all: build

# Install system dependencies (compiler toolchain and stdlib C libraries)
install-deps:
	@echo "Detecting operating system and package manager..."
	@OS=$$(uname -s); \
	if [ "$$OS" = "Linux" ]; then \
		if command -v dnf >/dev/null 2>&1; then \
			echo "Detected: dnf (Fedora/RHEL)"; \
			$(SUDO) dnf install -y clang make openssl-devel zlib-devel sqlite-devel; \
		elif command -v apt-get >/dev/null 2>&1; then \
			echo "Detected: apt (Debian/Ubuntu)"; \
			$(SUDO) apt-get update && $(SUDO) apt-get install -y clang make libssl-dev zlib1g-dev libsqlite3-dev; \
		elif command -v pacman >/dev/null 2>&1; then \
			echo "Detected: pacman (Arch Linux)"; \
			$(SUDO) pacman -S --needed --noconfirm clang make openssl zlib sqlite; \
		elif command -v zypper >/dev/null 2>&1; then \
			echo "Detected: zypper (openSUSE)"; \
			$(SUDO) zypper install -y clang make libopenssl-devel zlib-devel sqlite3-devel; \
		fi; \
	elif [ "$$OS" = "Darwin" ]; then \
		if command -v brew >/dev/null 2>&1; then \
			echo "Detected: Homebrew (macOS)"; \
			brew install openssl zlib sqlite; \
		fi; \
	fi

build: stage1

# Canonical test entry points. `run_tests.sh` is the repository-suite runner;
# keep these targets thin so CI, contributors, and release automation all use
# exactly the same compiler binary and SKINK_HOME layout.
test: build
	@bash run_tests.sh

test-asan: build
	@ASAN=1 bash run_tests.sh

test-valgrind: build
	@VALGRIND=1 bash run_tests.sh

# Deeper parser fuzzing. The normal suite uses a small iteration count so
# CI stays fast; this target raises it through SKINK_FUZZ_ITERATIONS.
test-fuzz: build
	@SKINK_HOME=$(CURDIR)/std SKINK_FUZZ_ITERATIONS=$${SKINK_FUZZ_ITERATIONS:-1000} ./$(SKINK_BIN) -t std/fuzz_test.skink

# Coverage uses the same full suite as `make test`, compiled with -cov and
# merged by the sibling skinkcov tool. coverage-baseline.txt is the ratchet:
# lower total coverage fails the run.
coverage: build skinkcov-build
	@SKINK_COV=1 SKINKCOV=$(CURDIR)/../tools/skinkcov/skinkcov bash run_tests.sh

# `make check` is the CI-oriented gate: build and run the full test suite
# once. Since std/ is now canonical, there is no bootstrap mirror to verify.
check: test

# Stage 1: Build the pure Skink compiler driver using stage 0
stage1: $(SKINK_BIN)

# Runtime sources linked into headless binaries (excludes ui_rt.c). These
# are the live std/runtime sources — the exact files installed and shipped —
# so stage-1 and stage-2 now test the same runtime users receive.
LIVE_RT      := $(filter-out $(RUNTIME_DIR)/ui_rt.c,$(RUNTIME_FILES)) $(RUNTIME_DIR)/template_bridge.ll
CLANG_LIBS   := -lpthread -ldl -lm -lssl -lcrypto -lz -lsqlite3

$(SKINK_BIN): skink.skink $(STD_FILES) $(RUNTIME_FILES) $(VERSION_SKINK) | $(STAGE0_PREREQ)
	@echo "Building Stage 1 self-hosted skink compiler..."
	SKINK_HOME=$(CURDIR)/std $(STAGE0) -emit-ll skink.skink > $(SKINK_BIN).ll
	$(CLANG) -Wno-override-module -march=$(MARCH) -O2 -o $(SKINK_BIN) $(SKINK_BIN).ll $(LIVE_RT) $(CLANG_LIBS)
	@rm -f $(SKINK_BIN).ll
	@echo "Built: $(SKINK_BIN)"

# Stage 2: Compile skink.skink using the Stage 1 binary (full self-hosting
# verification). Does NOT bump version.txt — releases own the version.
stage2: | $(SKINK_BIN)
	@echo "Regenerating version module..."
	@$(MAKE) $(VERSION_SKINK)
	@echo "Building Stage 2 self-hosted skink compiler with Stage 1 binary..."
	SKINK_HOME=$(CURDIR)/std ./$(SKINK_BIN) -emit-ll skink.skink > $(SKINK_BIN)_stage2.ll
	$(CLANG) -Wno-override-module -march=$(MARCH) -O2 -o $(SKINK_BIN)_stage2 $(SKINK_BIN)_stage2.ll $(LIVE_RT) $(CLANG_LIBS)
	@rm -f $(SKINK_BIN)_stage2.ll
	@echo "Verifying Stage 2 binary..."
	SKINK_HOME=$(CURDIR)/std ./$(SKINK_BIN)_stage2 -check skink.skink
	@cp -f $(SKINK_BIN)_stage2 $(SKINK_BIN)
	@rm -f $(SKINK_BIN)_stage2
	@echo "Stage 2 self-hosted compiler verified and updated: $(SKINK_BIN)"

# Build the LSP and formatter if the sibling skink-lsp repo is present.
# Built against this repo's compiler and stdlib — never an ambient SKINK_HOME.
lsp-build: | $(SKINK_BIN)
ifneq ($(wildcard $(LSP_DIR)/Makefile),)
	@$(MAKE) -C $(LSP_DIR) SKINK=$(CURDIR)/$(SKINK_BIN) SKINK_HOME=$(CURDIR)/std build
else
	@echo "skink-lsp not found at $(LSP_DIR), skipping LSP build"
endif

# Build the scales package manager if the sibling scales repo is present.
scales-build: | $(SKINK_BIN)
ifneq ($(wildcard $(SCALES_DIR)/Makefile),)
	@$(MAKE) -C $(SCALES_DIR) SKINK=$(CURDIR)/$(SKINK_BIN) SKINK_HOME=$(CURDIR)/std build
else
	@echo "scales not found at $(SCALES_DIR), skipping scales build"
endif

# Build the skinkjs transpiler if the sibling skinkjs repo is present.
skinkjs-build: | $(SKINK_BIN)
ifneq ($(wildcard $(SKINKJS_DIR)/Makefile),)
	@$(MAKE) -C $(SKINKJS_DIR) SKINK=$(CURDIR)/$(SKINK_BIN) SKINK_HOME=$(CURDIR)/std build
else
	@echo "skinkjs not found at $(SKINKJS_DIR), skipping skinkjs build"
endif

# Build the skinkcov coverage reporter if the sibling skinkcov repo is present.
skinkcov-build: | $(SKINK_BIN)
ifneq ($(wildcard $(SKINKCOV_DIR)/Makefile),)
	@$(MAKE) -C $(SKINKCOV_DIR) SKINK=$(CURDIR)/$(SKINK_BIN) SKINK_HOME=$(CURDIR)/std build
else
	@echo "skinkcov not found at $(SKINKCOV_DIR), skipping skinkcov build"
endif

# Install the whole toolset — compiler, LSP, formatter, scales, skinkjs,
# skinkcov, harness scripts, stdlib, and C runtime — into the same
# $SKINK_PREFIX layout install.sh uses.
install: build lsp-build scales-build skinkjs-build skinkcov-build install-files
	@echo ""
	@echo "Installation complete: toolset in $(BINDIR), stdlib in $(STDLIB_DIR)."
	@echo "Point SKINK_HOME at $(STDLIB_DIR) (install.sh-style export does this)."

# Install pre-built toolset and stdlib without re-compiling
install-only: install-files
	@echo ""
	@echo "Installation complete: toolset in $(BINDIR), stdlib in $(STDLIB_DIR)."

# Shared file-copying step for install / install-only
install-files:
	@echo "Installing skink toolset to $(SKINK_PREFIX)..."
	install -d $(BINDIR)
	cp -f $(SKINK_BIN) $(BINDIR)/
	chmod 755 $(BINDIR)/$(SKINK_BIN)
	@for f in skink_test.sh skink_bench.sh; do \
	    cp -f $$f $(BINDIR)/ && chmod 755 $(BINDIR)/$$f; \
	done
	@if [ -f "$(LSP_DIR)/skink-lsp" ]; then \
	    cp -f "$(LSP_DIR)/skink-lsp" $(BINDIR)/ && chmod 755 $(BINDIR)/skink-lsp; \
	    echo "  installed skink-lsp"; \
	else \
	    echo "  (skink-lsp binary not found at $(LSP_DIR), skipped)"; \
	fi
	@if [ -f "$(LSP_DIR)/skinkfmt" ]; then \
	    cp -f "$(LSP_DIR)/skinkfmt" $(BINDIR)/ && chmod 755 $(BINDIR)/skinkfmt; \
	    echo "  installed skinkfmt"; \
	else \
	    echo "  (skinkfmt binary not found at $(LSP_DIR), skipped)"; \
	fi
	@if [ -f "$(SCALES_DIR)/scales" ]; then \
	    cp -f "$(SCALES_DIR)/scales" $(BINDIR)/ && chmod 755 $(BINDIR)/scales; \
	    echo "  installed scales"; \
	else \
	    echo "  (scales binary not found at $(SCALES_DIR), skipped)"; \
	fi
	@if [ -f "$(SKINKJS_DIR)/skinkjs" ]; then \
	    cp -f "$(SKINKJS_DIR)/skinkjs" $(BINDIR)/ && chmod 755 $(BINDIR)/skinkjs; \
	    echo "  installed skinkjs"; \
	else \
	    echo "  (skinkjs binary not found at $(SKINKJS_DIR), skipped)"; \
	fi
	@if [ -f "$(SKINKCOV_DIR)/skinkcov" ]; then \
	    cp -f "$(SKINKCOV_DIR)/skinkcov" $(BINDIR)/ && chmod 755 $(BINDIR)/skinkcov; \
	    echo "  installed skinkcov"; \
	else \
	    echo "  (skinkcov binary not found at $(SKINKCOV_DIR), skipped)"; \
	fi
	@echo "Installing standard library to $(STDLIB_DIR)..."
	rm -rf $(STDLIB_DIR)
	install -d $(STDLIB_DIR)
	@for f in $(STD_FILES); do \
	    rel=$$(echo $$f | sed 's|^$(STD_DIR)/||'); \
	    target=$(STDLIB_DIR)/$$rel; \
	    install -d $$(dirname $$target); \
	    install -m 644 $$f $$target; \
	done
	install -m 644 SKILL.md $(STDLIB_DIR)/SKILL.md
	@echo "Installing runtime support to $(STDLIB_DIR)/runtime..."
	install -d $(STDLIB_DIR)/runtime
	install -m 644 $(RUNTIME_FILES) $(STDLIB_DIR)/runtime/
ifneq ($(RUNTIME_HEADERS),)
	install -m 644 $(RUNTIME_HEADERS) $(STDLIB_DIR)/runtime/
endif
ifneq ($(RUNTIME_LL),)
	install -m 644 $(RUNTIME_LL) $(STDLIB_DIR)/runtime/
endif
ifneq ($(RUNTIME_VENDOR),)
	install -d $(STDLIB_DIR)/runtime/vendor
	install -m 644 $(RUNTIME_VENDOR) $(STDLIB_DIR)/runtime/vendor/
endif

# Uninstall compiler, tools, and stdlib
uninstall:
	@echo "Removing toolset from $(BINDIR)..."
	rm -f $(BINDIR)/$(SKINK_BIN)
	rm -f $(BINDIR)/skink_test.sh
	rm -f $(BINDIR)/skink_bench.sh
	rm -f $(BINDIR)/skink-lsp
	rm -f $(BINDIR)/skinkfmt
	rm -f $(BINDIR)/scales
	rm -f $(BINDIR)/skinkjs
	rm -f $(BINDIR)/skinkcov
	@echo "Removing $(STDLIB_DIR)..."
	rm -rf $(STDLIB_DIR)
	@echo "Uninstall complete."

# Remove build artifacts
clean:
	@echo "Cleaning build artifacts..."
	rm -f $(SKINK_BIN) $(SKINK_BIN)_stage2 *.o *.ll $(VERSION_SKINK)
	rm -rf dist

# Build a distributable release archive
release:
	@./release.sh

# Alias for release
dist: release

help:
	@echo "Skink-Pure Build System (v$(VERSION))"
	@echo "Targets:"
	@echo "  make              - Build self-hosted skink binary"
	@echo "  make stage2       - Self-compile with stage 1 compiler"
	@echo "  make test         - Build and run the full test suite"
	@echo "  make test-asan    - Run the full test suite with AddressSanitizer"
	@echo "  make test-valgrind - Run the full test suite under valgrind"
	@echo "  make check        - Build plus full test suite"
	@echo "  make coverage     - Run instrumented tests and aggregate coverage"
	@echo "  make install      - Build + install toolset to ~/.local/skink (override: SKINK_PREFIX=...)"
	@echo "  make install-only - Install without rebuilding"
	@echo "  make uninstall    - Remove toolset and stdlib from SKINK_PREFIX"
	@echo "  make release      - Build distributable archive (dist/)"
	@echo "  make clean        - Remove build artifacts and dist/"
