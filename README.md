# skink

The self-hosted Skink compiler, written in Skink itself. This is the canonical
compiler toolset — no Go or other bootstrapping language is required once the
initial binary is installed.

- **Website:** <https://skink-lang.uk> — docs, StdLib reference, package index
- **Book:** [*Programming in Skink*](https://www.amazon.co.uk/Programming-Skink-Developer-Library-Book-ebook/dp/B0HMX1GWRW/ref=sr_1_1?crid=19T1IMU1A9QCS&dib=eyJ2IjoiMSJ9.KCfcTtEJvU5yXvJ988OkKQ.61Z7KR6fvfPDhMDZMtbestlhCLjtkcWK2mC_BGOxOb8&dib_tag=se&keywords=skink+programming&qid=1793730746&sprefix=skink+programming%2Caps%2C225&sr=8-1) (Amazon UK)

## Quick Install

Install the latest release from GitHub:

```bash
curl -fsSL https://raw.githubusercontent.com/markoxley/skink/main/install.sh | bash
```

This downloads the `skink` compiler, `skink-lsp` language server, `skinkfmt`
formatter, `scales` package manager, `skinkjs` JavaScript transpiler,
`skinkcov` coverage reporter, and the standard library to `~/.local/skink/`,
then updates your shell config (`.bashrc`, `.zshrc`, etc.) to add them to
`PATH` and set `SKINK_HOME`.

The installer detects your OS and CPU architecture automatically and fetches
the matching archive — **x86-64** and **arm64** (aarch64) are both supported
on Linux, including 64-bit Raspberry Pi OS, and on Windows. (32-bit ARM is
not supported.)

> **macOS note:** the toolchain is portable to macOS, but published releases
> do not yet ship darwin archives — so neither the installer nor a cold-clone
> `make` (which downloads a pinned stage-0 compiler) works on a Mac today.
> To build on macOS, compile Skink on a Linux or Windows host (or in a
> container), copy the resulting compiler over, and run
> `make STAGE0=/path/to/skink`. Shipping darwin release assets is tracked
> as release infrastructure work.

Install a specific version:

```bash
curl -fsSL https://raw.githubusercontent.com/markoxley/skink/main/install.sh | bash -s -- --version 0.2.0
```

Install to a custom prefix:

```bash
curl -fsSL https://raw.githubusercontent.com/markoxley/skink/main/install.sh | bash -s -- --prefix /opt/skink
```

Skip shell config updates:

```bash
curl -fsSL https://raw.githubusercontent.com/markoxley/skink/main/install.sh | bash -s -- --no-shell-rc
```

After installing, restart your shell (or `source ~/.bashrc`) and verify:

```bash
skink -v
```

### Windows

Windows is distributed as ZIP archives rather than a curl installer. Download
`skink-<version>-windows-x86_64.zip` (or `skink-<version>-windows-aarch64.zip`
on ARM64) from the [releases page](https://github.com/markoxley/skink/releases),
extract it, and run the bundled PowerShell installer:

```powershell
powershell -ExecutionPolicy Bypass -File install.ps1
```

Or install to a custom directory:

```powershell
powershell -ExecutionPolicy Bypass -File install.ps1 -InstallDir "C:\Skink"
```

The installer copies `skink.exe`, `skink-lsp.exe`, `skinkfmt.exe`, `scales.exe`,
`skinkjs.exe`, and the required DLLs to `%LOCALAPPDATA%\Skink\bin`, installs the
standard library and C runtime to `%LOCALAPPDATA%\Skink\std`, sets the
`SKINK_HOME` user environment variable, and adds the `bin` directory to your
user `PATH`. Open a new terminal afterward and verify with `skink -v`.

**Prerequisite:** LLVM/Clang must be installed and on `PATH` — Skink shells out
to `clang` to link every program it builds:

```powershell
winget install LLVM.LLVM
```

(or download an installer from <https://releases.llvm.org/>)

The `skink -t` and `skink -b` test/bench modes go through the bundled
`skink_test.cmd` / `skink_bench.cmd` wrappers, which locate Git Bash — install
[Git for Windows](https://git-scm.com/) if you want to run test suites.

## Building from Source

Building Skink requires a stage-0 `skink` binary because the compiler is
self-hosting. If `./skink` is missing, `make` downloads the release pinned by
`stage0.version` into `stage0/` and uses it only as the bootstrap compiler.
The build does not manufacture a stage-0 compiler from nothing:

```bash
make
```

This builds the self-hosted compiler against the canonical in-tree standard
library in `std/`. The resulting `./skink` binary is a full replacement. See
[docs/bootstrap.md](docs/bootstrap.md) for the exact provenance and recovery
procedure.

### Self-Hosting Verification

```bash
make stage2
```

This compiles `skink.skink` with the stage-1 binary, verifies the stage-2
binary can type-check itself, and replaces the stage-1 binary with stage-2.

### Installation from Source

```bash
make install        # builds and installs the toolset to ~/.local/skink
make install-only   # installs pre-built binaries without rebuilding
make uninstall      # removes the toolset and stdlib
```

This installs `skink`, `skink-lsp`, `skinkfmt`, `scales`, `skinkjs`,
`skink_test.sh`, and `skink_bench.sh` to `~/.local/skink/bin/`, plus the
standard library and C runtime to `~/.local/skink/std/` — the same layout
`install.sh` uses. Override the root with `make SKINK_PREFIX=/opt/skink install`.

### Companion tools ownership

`scales` (package manager), `skinkjs` (JavaScript transpiler), `skinkcov`
(coverage reporter), the LSP, and the formatter live in **separate sibling
repositories** under `../tools/` — they are documented external
dependencies, not source inside this repo. The `Makefile` builds them from
the sibling checkouts (`SCALES_DIR ?= ../tools/scales` etc.) when present;
release archives always ship matched binaries built together, so a fresh
install is reproducible from the pinned release version in `stage0.version`/
`version.txt`. See [docs/language-decisions.md](docs/language-decisions.md)
for language-level semantic decisions (reserved keywords, nil/error rules,
integer widening, time bases).

## Project Layout

```
skink/
├── skink.skink          Compiler driver (main entry point)
├── std/                 Standard library
│   ├── lexer.skink      Lexer
│   ├── parser.skink     Parser
│   ├── resolver.skink   Module/scope resolver
│   ├── checker.skink    Type checker
│   ├── emitter.skink    LLVM IR emitter
│   ├── ast.skink        AST types
│   ├── json.skink       JSON encoding/decoding
│   ├── str.skink        String utilities
│   ├── os.skink         OS/file operations
│   ├── ...              (70+ modules total)
│   └── runtime/         C runtime support files
├── install.sh           Curl install script
├── release.sh           Release packaging script
├── Makefile             Build system
└── version.txt          Version string
```

## License

Skink is licensed under the MIT License. See [LICENSE](LICENSE).
