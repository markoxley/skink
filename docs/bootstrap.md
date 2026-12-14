# Bootstrap and repository layout

This document describes how the self-hosted Skink compiler is bootstrapped in
this repository, what the pinned stage-0 compiler is, and why there is now only
one standard-library/runtime tree.

## Canonical `SKINK_HOME` layout

`std/` is the single canonical `SKINK_HOME` tree in this repository. It contains
both:

- the Skink modules imported as `std/...`; and
- the native runtime support in `std/runtime/`.

When building or testing in a checkout, use:

```bash
export SKINK_HOME="$PWD/std"
```

Do **not** point `SKINK_HOME` at the repository root for the commands documented
here. The compiler's resolver has compatibility search behavior, but the build
and test entry points deliberately use the same `std/`-rooted layout that is
installed and released.

The top-level `runtime` path is only a compatibility symlink:

```text
runtime -> std/runtime
```

It exists for older commands and documentation that still reference
`runtime/`. It is not a second copy and it is not authoritative. New work should
reference `std/runtime/` directly.

`bootstrap-home/` has been removed intentionally. It formerly mirrored compiler,
standard-library, runtime, and harness files so that an older compiler could be
rebuilt from a copied tree. That arrangement made the copies easy to drift apart
and allowed a build or test run to exercise different sources from the ones
actually installed or shipped. There is no longer a bootstrap mirror to copy into
or synchronize: builds, tests, installation, and release packaging all consume
`std/` directly.

## What stage 0 is

Skink is self-hosting, so building the compiler requires an existing Skink
compiler. The first such compiler is called **stage 0**.

The default stage-0 binary is not selected opportunistically from `PATH`. The
Makefile pins a released compiler version in `stage0.version` and downloads it
to:

```text
stage0/skink
```

At the time this document was written, `stage0.version` contained `0.2.121`;
the file in the checkout is authoritative if it has since changed. This version
need not equal the compiler version in `version.txt`: one is the bootstrap input
and the other is the version being built.

The download URL is formed as:

```text
https://github.com/markoxley/skink/releases/download/v<version>/skink-<version>-<os>-<arch>.tar.gz
```

The Makefile currently supports automatic stage-0 download for:

- Linux on x86-64 or arm64; and
- macOS on x86-64 or arm64.

The download step also fetches the release archive's published `.sha256` file
and verifies the archive with `sha256sum` or `shasum` before extraction. Only
the exact `./skink` archive member is extracted; the rest of the release archive
is not unpacked for the bootstrap step. The downloaded binary is then smoke-
checked with `stage0/skink -v`.

### Provenance and trust boundary

The pin gives a precise version identity for the stage-0 input, and archive
checksum verification detects corruption or a mismatch with the checksum file.
It does **not** prove that the release binary was reproducibly built from a
particular source commit. Both the archive and its checksum are fetched from the
same GitHub release, so this provenance ultimately trusts the release publisher
and GitHub's release storage.

Once `stage0/skink` exists and is up to date relative to `stage0.version`,
Make treats it as the stage-0 input. It is a cached artifact, not a source-built
artifact, and Make does not independently re-authenticate a pre-existing binary
on every invocation. If a refresh is required, remove `stage0/skink` and run
`make` again so the pinned archive is downloaded and checked afresh.
`make clean` does not remove the stage-0 cache.

For cross-compilation or other controlled bootstrap work, the pin can be
overridden explicitly:

```bash
make STAGE0=/path/to/known/skink
```

That override is a deliberate trust decision: when `STAGE0` is not the default
`./stage0/skink`, the Makefile does not download or checksum the replacement.

## Build stages

```text
pinned release compiler
      stage0/skink
           |
           | compiles skink.skink using std/
           v
        stage 1 ./skink
           |
           | optional self-compile
           v
        stage 2 ./skink
```

### Stage 1: normal build

```bash
make
```

or equivalently:

```bash
make build
make stage1
```

This uses `stage0/skink` to emit LLVM IR for `skink.skink` with
`SKINK_HOME=$repo/std`, then links that IR with `clang` and the live runtime
sources from `std/runtime/`. The output is `./skink`.

The runtime sources linked here are the same sources shipped in the standard
library tree, aside from the conditional GUI runtime handled by the compiler
driver. They are not copied from a bootstrap mirror first.

A self-compile is a multi-minute compile on current machines. A long compile is
not necessarily a hang; use generous timeouts in automation.

### Stage 2: self-hosting verification

```bash
make stage2
```

This compiles `skink.skink` again using the stage-1 `./skink`, links the result
as a stage-2 binary, verifies that the stage-2 binary can type-check
`skink.skink`, and then replaces `./skink` with the stage-2 binary.

This is a useful self-hosting check, but it is not a bitwise reproducibility
proof. The target does not require stage 1 and stage 2 outputs to be identical,
and `-march=native` plus host toolchain differences can affect build products.

## Common build and verification commands

| Command | Meaning |
| --- | --- |
| `make` / `make build` / `make stage1` | Download pinned stage 0 if needed and build `./skink`. |
| `make stage2` | Build a second-generation compiler with stage 1 and install it as `./skink`. |
| `make test` | Build stage 1, then run `bash run_tests.sh`. |
| `make test-asan` | Run the suite with AddressSanitizer/LeakSanitizer flags. |
| `make test-valgrind` | Run test binaries under valgrind. |
| `make test-fuzz` | Run `std/fuzz_test.skink` with a larger fuzz iteration count (default 1000). |
| `make coverage` | Build `skinkcov` from the sibling checkout if available, run the suite with coverage instrumentation, merge reports, and enforce the coverage baseline. |
| `make check` | Currently an alias-style gate for `make test`. |
| `make install` | Build and install the compiler, available sibling tools, harnesses, `std/`, and runtime under `~/.local/skink` unless `SKINK_PREFIX` is overridden. |
| `make clean` | Remove compiler build artifacts; it does not remove `stage0/`. |

## Host dependencies and external requirements

A source build needs at least:

- a C toolchain with `clang` for linking generated LLVM IR and compiling the
  runtime shims;
- `make`;
- development libraries used by the runtime and standard library tests,
  notably OpenSSL, zlib, and SQLite;
- network access to GitHub when the pinned stage-0 archive is not already
  cached; and
- `curl` plus `sha256sum` or `shasum` for the download and verification step.

`make install-deps` attempts to install the common Linux or macOS dependencies
with the detected package manager. SDL2 is additional software needed for the
GUI runtime and headless `std/ui` tests.

### Optional in-process llama.cpp backend

`std/llm` always includes its pure-Skink OpenAI-compatible HTTP backend. It
can additionally run GGUF models in-process through llama.cpp, but llama.cpp
is deliberately **not** a required Skink build dependency and is not linked
into the compiler or user programs. `std/runtime/llm_rt.c` resolves the
shared library dynamically when `llm.LoadModel` is first called; if it is
absent, the call returns a normal error and the rest of the program remains
usable.

To build the pinned, supported library locally:

```bash
bash build_llama_cpp.sh
export SKINK_LLAMA_CPP_LIB="$PWD/vendor/llama.cpp/build-skink/bin/libllama.so"
```

The script clones `ggml-org/llama.cpp` at tag `b10472`, verifies the exact
pinned commit `60eeeb6082c1126bb8bc72902c83123cd056811b`, configures a
shared-library Release build, and prints the correct `SKINK_LLAMA_CPP_LIB`
path (adjust the printed path when the build layout differs by platform).
The environment variable is unnecessary only when `libllama.so.0` (or the
platform equivalent) is already installed in the system loader search path.
Set `SKINK_LLM_VERBOSE=1` to keep upstream llama.cpp/ggml log output; it is
silenced by default because runtime failures are reported through
`llm.LastError`.

The opt-in native integration test additionally requires a GGUF model:

```bash
export SKINK_TEST_LLAMA_GGUF=/path/to/model.gguf
SKINK_COV=1 bash run_tests.sh
```

Without `SKINK_TEST_LLAMA_GGUF`, the native generation/embeddings integration
test returns early; failure-path tests still verify that a missing or invalid
backend/model produces a diagnostic rather than a crash.

The automatic stage-0 download is not a Windows bootstrap path. Windows release
and cross-build flows are separate, and passing a Linux/macOS bootstrap does not
by itself validate those flows.

## Practical rules

1. Treat `std/` and `std/runtime/` as the only editable source of truth.
2. Do not recreate `bootstrap-home/` or replace the top-level `runtime` symlink
   with a copied directory.
3. Do not copy files into a bootstrap mirror before building; there is no such
   mirror. Change `std/`, rebuild, and test the result directly.
4. Treat the pinned stage-0 binary as an input artifact with the trust boundary
   described above, not as proof of reproducible provenance.
5. Use `make stage2` when a compiler change needs evidence that the new compiler
   can still compile itself.

## Release binary portability (added 2026-12-05)

The v0.2.121 release binaries were built on Fedora and dynamically linked the
OpenSSL 4 sonames (`libssl.so.4`/`libcrypto.so.4`). Those libraries do not
exist on Ubuntu/Debian (OpenSSL 3, soname `.so.3`), so the stage-0 bootstrap
died within a second on CI runners — and, more importantly, **the release
artifacts were broken for every non-Fedora Linux user**. The release process
now guards both portability axes:

1. **OpenSSL soname redirect.** `release.sh` extracts the OpenSSL 3
   compatibility libraries (unprivileged `dnf download` + `rpm2cpio` into a
   cache dir) and prepends a clang shim that resolves `-lssl`/`-lcrypto`
   against them. The resulting binaries need `libssl.so.3` — present on
   Fedora, Debian, and Ubuntu alike. On build hosts already defaulting to
   OpenSSL 3 the redirect detects that and does nothing.
2. **Baseline CPU targeting.** The Makefile's `MARCH` knob (default `native`
   for local speed) is overridden by `release.sh` to `x86-64`/`armv8-a` — a
   `-march=native` release binary can crash on CPUs older than the build
   host's.

Portability of a produced artifact is verifiable in a container:
`podman run --rm -v <dir>:/src:ro,z ubuntu:24.04 /src/skink -v` must print
the version rather than a loader error.

The remaining platform caveat stands independently: no prebuilt darwin
assets exist, so macOS cold-clone `make` cannot download a stage-0 — the
Makefile error message names the `make STAGE0=/path/to/skink` workaround.
