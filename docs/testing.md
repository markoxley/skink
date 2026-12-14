# Testing and coverage

This document describes the repository test entry points, what the harnesses
actually run, how coverage is produced, and the important limits of the results.
A passing run is strong regression evidence, but it is not proof of correctness
in every environment.

## Commands

The canonical commands are:

```bash
make           # build the stage-1 compiler
make stage2    # verify the compiler can compile itself; see docs/bootstrap.md
make test      # build, then run bash run_tests.sh
make test-fuzz # deeper parser fuzz run
make coverage  # instrumented suite plus merged coverage report
```

Useful variants are:

```bash
bash run_tests.sh       # run the repository suite using the existing ./skink
make test-asan          # full suite with AddressSanitizer/LeakSanitizer flags
make test-valgrind      # full suite with test binaries run under valgrind
make check              # currently equivalent to make test
```

`run_tests.sh` does not build the compiler. It uses `./skink` by default, or the
binary named by the `SKINK` environment variable. `make test` performs the build
first, so it is the safer normal entry point.

## Canonical standard library

`run_tests.sh` sets:

```bash
SKINK_HOME="$repo/std"
```

This is deliberate. `std/` is the single canonical standard-library tree and
contains `std/runtime/`; the top-level `runtime` symlink is only compatibility
for older commands. An ambient `SKINK_HOME` therefore does not redirect the
repository suite at a different standard library. The suite tests the same tree
that source builds, installation, and release packaging use.

## What `run_tests.sh` discovers

The main runner recursively scans `$repo/std` for files matching:

```text
*_test*.skink
```

while excluding anything below a `runtime/` directory. The broad pattern covers
both conventional names such as `base64_test.skink` and standalone regression
programs such as `json_test_marshal_string.skink`.

There are two test-file shapes.

### Generated-harness test modules

A conventional test module exports functions named:

```skink
pub fn TestSomething() { ... }
```

For these files the runner generates a temporary `module main` program that:

1. imports `std/testing`;
2. imports the test module by its canonical `std/...` path, including nested
   package paths such as `std/web/web_test`;
3. invokes each discovered `Test*` function through `testing.RunProtected`,
   so a panic — including `testing.FailNow` — fails only that test instead of
   killing the suite binary;
4. uses `testing.Reset()` and `testing.Failed()` so one failing test function
   does not prevent later functions in that suite from running; and
5. prints one `PASS <TestName>` or `FAIL <TestName>` line per test function.
   These lines are the per-test reporting contract consumed by editor/IDE
   integrations (the VS Code extension's test controller parses them);
   assertion-level output uses the distinct `FAIL: <message>` prefix and is
   diagnostic only. `testing.Errorf` output is newline-terminated — the
   pre-2026-12-05 `print`-based output concatenated every failure onto one
   line and broke line-oriented parsers.

Compilation is limited to 240 seconds and execution to 60 seconds. A compile
failure, runtime failure, or timeout is reported as a failure rather than being
hidden as a skip.

### Standalone `module main` tests

A test file that declares `module main` is expected to provide its own
`fn main()`. It is compiled and executed directly. The runner does not wrap it
in a second generated main. Its process exit status determines whether the
standalone test passes.

### Suites with no test functions

A non-`module main` file with no exported `Test*` functions is reported as
`SKIP`. That is a harness-discovery result, not evidence that the file's
behavior was tested.

## Shell regression tests

After the Skink suites, `run_tests.sh` runs shell scripts matching both of these
patterns:

```text
tests/*_test.sh
tests/run_*.sh
```

These auxiliary regressions cover behavior that is easier to exercise outside a
Skink test module. At the time of writing they include, among others:

- build/repository hygiene checks;
- test-runner parity checks;
- harness filename-injection regressions;
- release install-archive validation;
- CI workflow validation;
- coverage/bootstrap infrastructure checks;
- the `win_regex` C self-test; and
- sample compilation/execution checks.

The scripts are run serially. Any failing script makes the overall run fail.
Some scripts deliberately skip or reduce their assertions when an optional
toolchain is unavailable; read the individual script before interpreting such a
result.

`run_tests.sh` also has a conditional hook for `book/test_examples.sh` when a
`book/` tree is present. In the current repository layout the book examples live
outside this repository, so that hook is normally absent and should not be
counted as part of a green run here.

## Sample compile and run checks

`tests/compile_samples_test.sh` compiles every top-level `samples/*.skink`
program. Compilation is parallelized, with `SAMPLE_COMPILE_JOBS` defaulting to
4.

A conservative whitelist of terminating, non-interactive samples is also run
with a 20-second timeout. At the time of writing that whitelist is:

```text
base64_encoding
csv_processing
file_io
graph_compute
hashmap_usage
json_parsing
logic
math_functions
nlp_processing
path_operations
random_numbers
reflect_demo
regex_matching
repo_stats
sort_examples
streaming
xml_parsing
yaml_config
```

All other samples are compile-only in this harness. Compile-only does not mean
broken; it means the sample may need a network server or client, hardware, a
windowing environment, user interaction, long-running concurrency, or benchmark
time, and therefore cannot be expected to terminate unattended. A compile-only
result exercises type checking, code generation, and linking for that sample,
but not its runtime behavior.

## `skink -t` and `skink_test.sh`

`skink -t <target>` delegates to the sibling `skink_test.sh` harness. The
compiler resolves that script beside the compiler binary or through `PATH`,
sets `SKINK` to the compiler binary, and passes along `SKINK_HOME`.

The harness intentionally mirrors the repository runner's core semantics:

- recursive directory discovery;
- the broad `*_test*.skink` naming rule;
- exclusion of runtime trees;
- generated mains for `pub fn Test*` suites;
- direct compile/run handling for `module main` tests;
- canonical nested `std/...` import paths; and
- compile/run timeouts when the `timeout` command is available.

Targets may be an individual test file, a directory, or the conventional
`directory...` recursive spelling. A non-test `.skink` file is compiled and run
as a program target.

The harness restricts generated module and import names to the identifier/path
grammar before interpolating them into generated Skink source. That is a
security regression guard, not just a convenience.

`skink_test.sh` is a per-target runner. It does not implement the repository
runner's end-of-run multi-suite coverage aggregation described below.

## Fuzz testing

`std/fuzz_test.skink` generates malformed and deeply nested inputs for several
data parsers. Its normal default is 100 iterations per parser so the regular
suite remains reasonably fast.

```bash
make test-fuzz
```

runs that suite through `skink -t` with `SKINK_FUZZ_ITERATIONS` defaulting to
1000. A different count can be supplied explicitly:

```bash
SKINK_FUZZ_ITERATIONS=5000 make test-fuzz
```

Compiler-level fuzz tests also feed bounded token-soup and generated inputs to
`skink -check` and require the compiler to terminate without crashing or
hanging. These are finite randomized regression tests. They are useful for
finding robustness bugs, but they are not exhaustive and do not prove the parser
or compiler correct.

## Sanitizer and valgrind modes

```bash
make test-asan
```

causes test binaries to be compiled with clang AddressSanitizer flags and
LeakSanitizer detection enabled. Sanitizer reports normally make the test
binary exit nonzero.

```bash
make test-valgrind
```

runs each test binary under valgrind with definite and possible leak checking.

These modes are slower and depend on the host having working sanitizer runtime
or valgrind support. They add memory-error evidence for the tested paths; they
do not make untested external or platform-specific paths meaningful.

## Coverage workflow

Coverage is opt-in. The main entry point is:

```bash
make coverage
```

That target builds `./skink`, tries to build the sibling `../tools/skinkcov`
checkout, then runs:

```bash
SKINK_COV=1 SKINKCOV="$repo/../tools/skinkcov/skinkcov" bash run_tests.sh
```

In coverage mode the repository runner:

1. compiles each Skink test binary with the compiler's `-cov` flag;
2. directs each run's output to a stable per-suite file in
   `coverage/raw/*.skinkcov` using `SKINK_COV_OUT`;
3. invokes the multi-input `skinkcov` tool on `coverage/raw`;
4. writes LCOV data to `coverage/coverage.info`; and
5. applies the minimum-percentage ratchet from `coverage-baseline.txt`.

`coverage/` is generated output and is ignored by git. Existing raw files in
`coverage/raw` are removed at the start of a new coverage run.

The sibling `tools/skinkcov` checkout is an external dependency of the coverage
target. If it is absent or its binary cannot be built, the test binaries may run
but final aggregation fails. `skinkcov` accepts individual `.skinkcov` files,
directories scanned for `*.skinkcov`, or single-`*` glob patterns. It merges all
inputs, can print a verbose per-function breakdown with `-v`, writes LCOV with
`-lcov`, and exits nonzero when `-min PCT` is not met. When installed or placed
beside the compiler, the compiler driver can forward `skink cover` or
`skink cov` to it.

### Coverage ratchet

`coverage-baseline.txt` supplies the default `-min` value. `SKINK_COV_MIN`
overrides it for one run:

```bash
SKINK_COV_MIN=42 make coverage
```

The baseline is currently `75` — the measured, reproducible merged total from
the 2026-12-05 instrumented full-suite run (30,160 of 39,768 lines, 126/126
suites green in coverage mode). It is a meaningful regression floor: a coverage
drop below 75% fails `make coverage`. Raise the baseline only from a measured,
reproducible merged total, and treat lowering it as a deliberate coverage
regression decision rather than a way to make CI pass.

### Measured coverage state (2026-12-05) and structural limits

The merged instrumented suite covers **75% of executable lines** across the 324
source files the test binaries embed. The largest gaps and their causes:

- **Compiler internals (`parser.skink` 14%, `ast.skink` 1%, `lexer.skink` 31%,
  `resolver.skink` 59%)** — mostly a *measurement artifact*, not missing tests:
  these files are the compiler itself, and the suite's test binaries only embed
  the fragments that stdlib modules import. The real exercise of the compiler
  is the suite itself — every one of the ~126 suite compiles plus all sample,
  compilefail, and stage-2 compiles parses/checks/emits hundreds of thousands
  of lines — but `./skink` is not coverage-instrumented, so that exercise is
  invisible to the merged report. Measuring it properly requires building the
  compiler itself with `-cov` and running the suite with it; that is the
  documented path for future compiler-internals coverage numbers.
- **`time.skink` 16%, `math.skink` 35%, `datasets.skink` 59%, `mcp.skink` 35%,
  `api.skink` 47%, `gpio.skink` 53%, `tensor.skink` 64%** — genuine test-surface
  gaps: breadth-first modules with many small pure functions whose tests cover
  the core paths but not every conversion, formatting, or error branch. These
  are the highest-value targets for future test additions.
- Hardware-facing modules (`gpio`, `i2c`, `spi`) additionally have
  environment-bound paths (ioctl error branches, device-present behaviour) that
  cannot execute in CI or non-Pi environments by design.
- `dom`/`js` natives are transpiler/browser surfaces; native tests cover
  argument validation and stub behaviour only, as documented in those test
  files. Browser semantics are not coverable from native runs.
- Defensive unreachable branches (allocation-failure panics, double-close
  guards, deadlock-detection paths) are intentionally present but not
  exercisable without fault injection, capping practical coverage below 100%.

For these structural reasons 100% line coverage is not a meaningful target for
this repository; the ratcheted baseline plus targeted improvement of the
genuine gaps listed above is the intended coverage discipline.

## What coverage measures

The compiler instruments executable statements. For each probe it records file,
line, column, enclosing function, and a runtime hit count. At process exit the
coverage runtime writes a self-describing `SKINKCOV1` file.

When merging inputs, `skinkcov`:

- keeps the maximum count for a source line within one input, because several
  statements or probes can share a line;
- sums hit counts across inputs; and
- treats a line as covered if its merged hit count is nonzero.

This is best described as **statement-derived line coverage**. It is not branch,
condition, path, or correctness coverage.

Important consequences:

- A line containing multiple statements can count as covered even if only one
  of those statements executed.
- Taking one side of a branch does not imply that the other side was tested.
- A zero-hit line means no probe on that line fired in the merged inputs; it
  does not explain why.
- A covered line can still compute the wrong result.
- Files with no instrumentation in any input are absent from the denominator.
  Therefore the total is coverage of the files actually compiled into the
  instrumented test programs, not coverage of every source file in `std/` and
  not coverage of shell scripts, C runtime code, or samples as a whole.
- The shell regression scripts and compile-only sample builds do not themselves
  contribute meaningful Skink statement coverage. The whitelisted sample runs
  are also outside the per-suite `SKINK_COV_OUT` aggregation unless separately
  built with `-cov`.
- Coverage files are written through the normal `atexit` path. Processes killed
  by a timeout or signal, or otherwise terminated abruptly, can leave missing
  coverage data. A failing or timed-out suite should not be interpreted as a
  reliable partial coverage measurement.
- The runtime has a large fixed probe capacity (currently 1,048,576 probes). It
  is intended to be far beyond normal programs, but it is still an
  implementation limit.
- The verbose per-function output is derived from probe hits and is diagnostic;
  it should not be read as a complete function-coverage or call-graph analysis.

## External dependencies and untestable ceilings

The suite intentionally uses local, hermetic setups where practical, but that
also creates ceilings. A green run does **not** establish the following:

- **Internet or external-service behavior.** Network tests primarily use
  loopback sockets. Several client smoke tests accept connection errors because
  no service is required at the target port. They show that the call path
  returns cleanly, not that a remote Internet service is reachable or compatible.
- **A live MQTT broker.** MQTT tests cover construction and invalid-context
  errors; they do not prove interoperability with a broker.
- **A real LLM model by default.** LLM tests always exercise missing-model,
  invalid-context, and HTTP protocol behavior. Native generation/embeddings
  run only when `SKINK_TEST_LLAMA_GGUF` points at a GGUF fixture (and
  `SKINK_LLAMA_CPP_LIB` points at the optional pinned llama.cpp shared
  library when it is not installed system-wide), so a default green run does
  not establish generation quality or validate a large production model.
- **External database servers beyond the optional PostgreSQL fixture.**
  SQLite/in-memory paths can be tested locally. `std/pg` has in-process
  wire-protocol mock coverage plus `tests/pg_live_test.sh`, which runs a real
  TLS PostgreSQL check when `SKINK_PG_LIVE_DSN` is supplied or when podman and
  a local `postgres:16` image are available; otherwise it skips explicitly.
  MySQL and other external database deployments are not validated.
- **Attached hardware.** GPIO, I2C, and SPI tests use validation logic, stubs,
  simulated filesystems/file descriptors, and negative strict-open checks. They
  do not verify electrical signaling or a real peripheral attached to a
  Raspberry Pi or other board.
- **Visual GUI correctness.** `std/ui` tests use SDL's dummy video driver and
  software renderer when available. They can exercise widget and frame logic
  headlessly, but they cannot judge appearance, input feel, compositor behavior,
  or platform-specific windowing bugs. If the dummy driver is unavailable, some
  window assertions can pass trivially.
- **Public PKI/TLS validation.** Live TLS tests use loopback sockets and
  self-signed certificates generated with the local `openssl` command, with
  client verification disabled. They exercise SNI/ALPN/session behavior in that
  setup, not certificate-chain validation against public PKI. If certificate
  generation is unavailable, affected tests can return early.
- **Every supported operating system or CPU target.** A Linux x86-64 run does
  not validate Windows, macOS, arm64, cross-compilation, or platform-specific
  runtime behavior. Some shell regressions compile host C self-tests even when
  the code they guard is intended for Windows compatibility.
- **Absence of races or port conflicts.** Several live-socket tests bind fixed
  loopback ports. Concurrent independent runs of the suite on one machine can
  interfere with each other even when either run would pass alone.
- **Exhaustive input correctness.** Unit, integration, fuzz, sanitizer, and
  coverage results are finite evidence. They cannot prove correctness for all
  inputs, schedules, inputs sizes, or hostile environments.

These ceilings are not necessarily gaps to eliminate at all costs: requiring
real hardware, Internet services, or interactive desktops would make the normal
suite non-hermetic. They should instead be explicit when interpreting a pass or
when deciding whether a change needs an additional environment-specific test.

## Interpreting a pass

A normal green `make test` means that, on the current host:

- the compiler built successfully from the pinned stage-0 input;
- all discovered non-skipped Skink suites compiled and exited successfully;
- the auxiliary shell regressions that were applicable exited successfully; and
- every sample compiled, with the whitelisted terminating samples also exiting
  successfully.

It does not imply stage-2 self-hosting verification unless `make stage2` was
also run, does not imply meaningful coverage unless coverage was run with a
nonzero baseline and interpreted within the limits above, and does not remove
the external-environment ceilings listed in this document.
