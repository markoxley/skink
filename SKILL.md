---
name: skink
description: Write, check, test and debug Skink programs. Use whenever creating or editing .skink files, using the skink compiler or its standard library, or answering questions about Skink syntax and semantics. Skink is not Go, Rust or Swift — do not guess its syntax from them.
---

# Skink

Skink is a self-hosted, statically-typed systems language targeting LLVM IR.
It has Go-inspired syntax and concurrency (`spawn`, channels, `select`),
Swift-like readability, automatic reference counting (ARC — no garbage
collector, no lifetime annotations), and a large standard library.
Website and language reference: <https://skink-lang.uk>

This file was verified against Skink v0.9.9. Skink is pre-1.0 and still
changing: when in doubt, check the installed standard library source
(`$SKINK_HOME`, usually `~/.local/skink/std/`) and the `samples/` programs
in the compiler repository rather than inventing an API.

## Golden rules for agents

1. **Never invent syntax or stdlib functions.** Skink looks like Go but is
   not Go. If you are unsure a function exists, grep the stdlib source for
   `pub fn Name` before using it.
2. **Verify your work.** Type-check with `skink -check file.skink`, build
   with `skink file.skink`, run tests with `skink -t <target>`. Do not
   claim code works until it compiles and its tests pass.
3. **Errors are values with a `.message` field**, checked as
   `if err.message != ""`. There are no exceptions. `expr?` propagates a
   non-empty error from the current function.
4. **No `++` / `--`.** Write `i = i + 1` or `i += 1`.
5. **Output is `io.PrintLine`, not `Println`.** Import `"std/io"`.

## Hello world

```skink
module main

import "std/io"
import "std/strconv"

pub fn main() {
    name := "Skink"
    io.PrintLine("Hello from " + name)
    io.PrintLine("2 + 2 = " + strconv.Itoa(2 + 2))
}
```

Every file starts with a `module` declaration. Imports are string paths:
`import "std/io"`. The entry point is `pub fn main()` in `module main`.
Declarations are private unless marked `pub`.

## Toolchain

```bash
skink -v                  # version
skink file.skink          # compile (binary named after the file)
skink -o out file.skink   # compile to a named output
skink -check file.skink   # type-check only — use this constantly
skink -c <dir>            # compile a project directory (skink.toml)
skink -t <target>         # run tests (file, directory, or dir...)
skink -b <target>         # run benchmarks
skink fmt <args...>       # formatter (skinkfmt)
skink scales <args...>    # package manager
skink js <args...>        # JavaScript transpiler backend
skink cover <args...>     # coverage reporter (skinkcov)
```

A project directory may contain `skink.toml`; its `[package]` table can set
`name` and `entry` (default entry `main.skink`). Compilation shells out to
`clang` to link, so LLVM/Clang must be on `PATH`.

## Language essentials

### Variables and types

```skink
x := 42              // inferred int (32-bit)
const limit = 100
name := "Ada"        // string
pi := 3.14159        // float
ok := true           // bool
big := int64(9000000000)
```

Types include `int`, `int8`–`int64`, `uint8`–`uint64`, `float`,
`bool`, `string`, `any`, slices `[]T`, maps `map[K]V`, channels `chan<T>`,
pointers `*T`, and function types `fn(...) -> T`. Conversions are explicit:
`int64(x)`, `int(f)`, `string(...)`.

- Integer literals are range-checked at compile time; overflow is a
  compile error, never a silent wrap.
- Mixed-width integer arithmetic widens to the wider type; equal-width
  mixed signedness chooses unsigned. Narrowing needs an explicit conversion.
- `**` is right-associative exponentiation.
- `any` is a top type: values convert into it freely, but there is **no
  implicit conversion out** of `any` into a narrower type.
- `nil` is assignable to pointers, slices, maps, sets, channels, tensors,
  function values, interfaces, `any` and errors — not to structs or numbers.
- Strings are text. **Binary data is `[]uint8`**, using the explicit-length
  APIs in `std/binary`, `std/fs` and `std/io` (`ReadAllBytes`,
  `WriteAllBytes`). Never store binary data in a string.

### Functions and methods

```skink
fn add(a: int, b: int) -> int {
    return a + b
}

fn divmod(a: int, b: int) -> (int, int) {
    return a / b, a % b
}

q, r := divmod(17, 5)     // multiple return values
_, err := fs.ReadAll(p)   // _ discards a value
```

Parameters are `name: type`; the return type follows `->`. Methods declare
an explicit receiver:

```skink
struct Counter {
    value: int
}

pub fn Inc(self: *Counter) {
    self.value = self.value + 1
}
```

### Structs, enums, match

```skink
struct User {
    name: string
    age:  int
}

u := User{name: "Alice", age: 30}
io.PrintLine(u.name)
```

Enums can be plain or tagged unions with payloads, destructured by `match`:

```skink
enum Shape {
    Circle(float)
    Rectangle(float, float)
}

fn area(s: Shape) -> float {
    return match s {
        Circle(r) => 3.14159 * r * r
        Rectangle(w, h) => w * h
        _ => 0.0
    }
}
```

`match` works as a statement or an expression. Arms may have `when` guards;
a guard is evaluated even on the final arm, and if no arm matches, control
falls through (expression position yields the zero value).

### Control flow

```skink
if x > 0 {
    io.PrintLine("positive")
} else if x == 0 {
    io.PrintLine("zero")
} else {
    io.PrintLine("negative")
}

for i := 0; i < 10; i = i + 1 { }   // C-style
for i in 0..10 { }                  // range, end-exclusive
for item in items { }               // iterate a slice
for condition { }                   // while-style
for { }                             // forever (break / return to exit)
```

`defer` runs a call at function exit: `defer wg.Done()`.

### Slices, maps, strings

```skink
nums := []int{1, 2, 3}
nums = append(nums, 4)
n := len(nums)
first := nums[0]

scores := make(map[string]int)
scores["Ada"] = 92
v := scores["Ada"]

joined := "a" + "b"              // string concatenation with +
```

For string work import `"std/str"` (length, split, trim, contains, …) and
`"std/strconv"` for number conversion (`strconv.Itoa`, …). Prefer building
output with concatenation and `strconv` over inventing format verbs; check
`std/fmt` for what formatting helpers actually exist.

### Generics and templates

Generic functions and types use angle brackets: `hashmap.New<int, string>()`,
`reflect.TypeOf<User>(user)`, `chan<int>`.

Interfaces are called **templates** — structural, no `implements` clause.
Template methods declare `self` explicitly:

```skink
template Reader {
    fn Read(self: Reader, buf: string, len: int) -> int
}
```

Any type with a matching `Read` method satisfies `Reader`.

### Concurrency

Go-style, with `spawn` instead of `go`:

```skink
import "std/io"
import "std/strconv"
import "std/waitgroup"

fn producer(ch: chan<int>, count: int, wg: *waitgroup.WaitGroup) {
    for i := 0; i < count; i = i + 1 {
        ch <- i
    }
    close(ch)
    wg.Done()
}

pub fn main() {
    ch := make(chan<int>, 10)   // buffered channel
    wg := waitgroup.New()
    wg.Add(1)
    spawn producer(ch, 5, wg)
    for i := 0; i < 5; i = i + 1 {
        v := <-ch
        io.PrintLine(strconv.Itoa(v))
    }
    wg.Wait()
    wg.Free()
}
```

`select` multiplexes channel operations, with receive-binding, send cases
and `default` for non-blocking behaviour:

```skink
select {
    case v := <-ch:
        io.PrintLine(strconv.Itoa(v))
    case ch2 <- 99:
        io.PrintLine("sent")
    default:
        io.PrintLine("nothing ready")
}
```

There is no deadlock detection: a deadlocked program hangs rather than
panicking. Design channel protocols so every sender/receiver pair completes,
and prefer `std/context` timeouts where a wait could block forever.

### Errors

```skink
import "std/fs"
import "std/io"

data, err := fs.ReadAll(path)
if err.message != "" {
    io.PrintErrorLine("read failed: " + err.message)
    return
}
```

An error value is error-like if it has a `message: string` field and an
`Error()` method returning string. `error == nil` is the nil test; comparing
two non-nil errors with `==` is a compile error. Inside a function returning
an error, `expr?` propagates a non-empty error automatically.

### Memory

Heap objects are reference-counted (ARC); there is no GC pause and no manual
freeing in normal code. Cycles can be reclaimed with `mem.CollectCycles()`
(only at a quiescent point — no other thread mutating heap references), and
`mem.WeakMake` / `mem.WeakGet` provide weak references for long-lived cyclic
structures. Prefer weak references where lifecycle matters.

Reserved keywords with no semantics yet — never use as identifiers:
`unsafe`, `with`, `comptime`.

## Testing

A test module exports `pub fn Test*` functions and imports `"testing"`
(note: bare `"testing"`, not `"std/testing"`, in test modules):

```skink
module mylib_test

import "testing"

pub fn TestAddition() {
    testing.AssertEqualInt(4, 2 + 2, "2+2 is 4")
    testing.AssertTrue(1 < 2, "ordering")
    testing.AssertEqualString("a", "a", "strings")
}
```

Run with `skink -t <file-or-directory>`. Each test prints `PASS <name>` or
`FAIL <name>`; assertion failures print `FAIL: <message>`. A panic in one
test fails only that test. Useful assertions include `AssertTrue`,
`AssertFalse`, `AssertEqualInt`, `AssertEqualString`, `AssertEqualFloat`,
`AssertEqualBool`, `AssertContains`, `AssertLen`, `AssertNil`,
`AssertNotNil`, `Errorf`, `FailNow`. Check `std/testing.skink` for the full
list before inventing one.

## Standard library map

Import as `import "std/<name>"`. This is a map, not an API reference —
always confirm exact function signatures in the stdlib source.

- **Core:** `io`, `fs`, `os`, `path`, `str`, `strconv`, `fmt`, `errors`,
  `time`, `math`, `rand` (non-cryptographic; use `crypto.RandomBytes` for
  security), `sort`, `sets`, `hashmap`, `buf`, `binary`, `reader`, `writer`,
  `streams`, `reflect`, `mem`, `runtime`, `testing`, `benchmark`
- **Data:** `json`, `xml`, `yaml`, `csv`, `base64`, `compress`, `regex`,
  `uuid`, `datasets`
- **Concurrency:** `sync`, `waitgroup`, `context`
- **Network/web:** `net`, `api` (HTTP client), `web` (server), `mqtt`,
  `mcp`, `nest`
- **Databases:** `db`, `pg` (PostgreSQL), `orm` (SQLite only — use `std/db`
  directly for Postgres)
- **Crypto:** `crypto`, `encrypt`
- **AI/ML:** `tensor`, `nn`, `graph`, `llm` (HTTP backend always works;
  in-process GGUF needs the optional llama.cpp library), `logic`
  (Prolog-style), `nlp`
- **Media/hardware:** `audio` and `au_*`, `cv_*` (image processing),
  `tts_*`, `stt_*`, `ui`, `gpio`, `i2c`, `spi`
- **Rules:** `rules` — a runtime business-rules engine
  (`ruleset`/`rule`/`service` declarations)

## Common agent mistakes

- Writing Go: `go f()` (Skink: `spawn f()`), `fmt.Println` (Skink:
  `io.PrintLine`), `interface{}` (Skink: `any` or a `template`),
  `func` (Skink: `fn`), `:=` is right but parameter syntax is `name: type`
  and returns use `->`.
- Writing Rust: lifetimes, `impl` blocks, `let mut`, `println!` — none of
  these exist in Skink.
- Forgetting the `module` declaration or `pub` on `main`.
- Checking errors with `err != nil` when the API returns a struct error —
  the idiom is `err.message != ""`.
- Assuming a stdlib function exists because Go has it. Grep first.
- Using `i++`. It does not exist.
- Storing binary data in strings. Use `[]uint8`.
- Leaving a channel protocol that can deadlock; nothing will rescue it.

## When working in the compiler repository

- `std/` is the single canonical standard library; never recreate a
  `bootstrap-home/` tree.
- Build with `make`, verify self-hosting with `make stage2`, test with
  `make test`. The compiler is self-hosting: a stage-0 binary (pinned in
  `stage0.version`) bootstraps it.
- `skink -c` only type-checks modules reachable from the entry point's
  import graph, so wire new modules to an importer or a test in the same
  change, or they are never checked.
- Read `docs/language-decisions.md` before changing semantics, and
  `docs/testing.md` before interpreting a test run.
