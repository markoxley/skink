# Skink language decisions and semantic notes

This document records deliberate language-design decisions that are not
obvious from the grammar, especially where a feature was evaluated and
consciously deferred, narrowed, or redesigned for correctness. It is the
in-repo companion to the language reference at <https://skink-lang.uk>.

## Reserved keywords: `unsafe`, `with`, `comptime`

`unsafe`, `with`, and `comptime` are lexed as reserved keywords but have
no grammar or semantics today. They are **reserved for future use** —
they cannot be used as identifiers, so a future implementation will not
break existing programs. There is currently no implementation of:

- an `unsafe` block or effect system,
- `with` resource-management syntax,
- `comptime` compile-time evaluation,

and no ruleset-based "safety override" wiring for them. The ruleset
engine that *does* exist (`ruleset`/`rule`/`service` declarations,
`std/rules`) is a runtime business-rules engine — strictly parsed,
codegen-backed, and unrelated to those keywords. Programs using the
keywords as identifiers fail to compile with a parse error, which is the
intended behavior until the features are designed.

## `any` is a top type — no implicit narrowing

Values convert **into** `any` freely; there is no implicit conversion
**out** of `any` into a narrower type (`int`, `float`, `[]T`,
`map[K]V`, ...). The pre-2026-12 behavior silently narrowed and could
miscompile or corrupt memory. Reflective downcasts belong in explicit
application code.

**Exception — typeless empty literals:** a zero-element composite
literal (`[]`, empty map/set literals) is assignable to any slice/map/
set type. This is sound because an empty literal carries no element that
could witness the element-type mismatch; it is what keeps idioms like
`return [], err` and `takes([])` legal. A non-empty `[]any` value or
variable remains unassignable to `[]T`.

## Nil assignability and error values

`nil` is assignable to, and comparable against, every genuinely nilable
type: pointers, slices, sets, tensors, channels, maps, function values,
interfaces, `any`, and error values. It is not assignable to structs,
integers, or other value types.

The builtin `error` type is structurally constrained: a value is
error-like only if it carries a `message: string` field **and** an
`Error()` method returning string (one pointer level is unwrapped).
`error == nil` is the nil test; comparing two non-nil error values with
`==` is a compile error because error aggregates have no meaningful
structural equality — compare contents instead.

## Integer semantics

- Literals are range-checked at compile time in every context —
  annotations, inference (`x := lit` is 32-bit `int`), constants,
  infix operands, returns, arguments, conversions — for decimal, hex,
  binary, octal, and underscore-separated forms, including parenthesized
  and unary-signed literals. Overflow is a compile error
  (`constant overflows <type>`), never a silent wrap.
- Mixed-width integer arithmetic **widens** to the wider operand type
  (`int16 + int32` is `int32`); equal-width mixed signedness chooses the
  unsigned type, matching the unsigned opcodes the emitter selects.
  Narrowing back requires an explicit conversion.
- `**` is right-associative exponentiation with the same widening
  semantics; float operands produce a `double` power.

## Match exhaustiveness and guards

Every match arm's `when` guard is evaluated when the arm is reached —
including the final arm. Only an *unguarded* wildcard `_` arm compiles
to an unconditional fallthrough. When no arm matches (possible at
runtime because guards are not part of the checker's coverage analysis)
control falls through the match without executing any body; in
expression position the result is the zero value.

## Time: epoch vs monotonic

- `time.NowUnixNano()` — wall-clock Unix epoch nanoseconds
  (`CLOCK_REALTIME`); can jump with clock adjustments. Use for
  timestamps.
- `time.MonotonicNano()` — monotonic nanoseconds (`CLOCK_MONOTONIC`);
  use for elapsed-time measurement, timeouts, and deadlines. Never mix
  the two timebases in one comparison.

## Randomness

`std/rand` is a non-cryptographic SplitMix64 generator (rejection
sampling for bounded draws — no modulo bias), auto-seeded from OS
entropy on first use and serialised for thread safety. `rand.Bytes` is
OS-entropy backed. Anything security-sensitive must use
`crypto.RandomBytes` instead.

## Memory management: RC, cycles, and weak references

Heap objects are reference-counted. Reference cycles are reclaimable
with `mem.CollectCycles()` — a conservative mark/sweep collector with a
documented **quiescent-point contract** (call only when no other thread
mutates heap references) and the standard conservative-scanning caveat
(false edges are possible in principle). `mem.WeakMake`/`mem.WeakGet`
provide weak references for long-lived cyclic structures; prefer them
where lifecycle matters.

## Error propagation and testing harnesses

`expr?` propagates non-empty errors; a struct error is empty when its
`message` is null or empty. `testing.FailNow` aborts only the current
test: generated harnesses invoke every test through
`testing.RunProtected`, which recovers panics (including `FailNow`'s)
into per-test failures so one crashing test cannot kill a suite binary.

## Known limitations (tracked, deliberate)

These are real constraints of the current implementation — documented here
so neither users nor reviewers rediscover them by accident:

- **The ORM is SQLite-only.** `orm.Open` hard-codes the sqlite3 driver and
  the generated SQL is SQLite dialect. Use `std/db` directly for Postgres.
- **No deadlock detection.** The runtime does not detect goroutine-style
  deadlocks (all senders/receivers blocked); a deadlocked program hangs
  rather than panicking. Go-style detection is possible future work.
- **Native in-process LLM inference is optional.** `std/llm` always ships a
  working pure-Skink HTTP backend (OpenAI-compatible: llama-server, Ollama,
  vLLM, LM Studio, OpenAI). In-process GGUF inference dynamically loads the
  pinned llama.cpp b10472 shared library when available; the library is not
  vendored or required, so `LoadModel` returns a normal error when it is
  absent. See the HONEST BACKEND STATEMENT in `std/llm.skink` and
  `docs/bootstrap.md` for `build_llama_cpp.sh`.
- **No prebuilt macOS (darwin) assets.** Published releases ship Linux and
  Windows archives only; macOS builds require a cross-built stage-0 and
  `make STAGE0=/path/to/skink` (see the README macOS note).
- **`any` map/set keys use conservative type-erasure heuristics** —
  `reflect_equals`/`reflect_hash` treat two distinct but byte-identical
  mapped structures as equal; inherent to type erasure and documented in
  `std/reflect.skink`.

## 2026-12-14 branch-review decisions

Resolutions of the decision items the branch review deferred to Mark,
recorded here so they stop being open questions:

- **Correctness over compat stands.** Every review fix that conflicted
  with a legacy behaviour (Eigenvalues error tensor, `ValueBytes` raw
  wire bytes, HMAC length validation, qualified-export fallback) was
  resolved in favour of correctness; the migration notes live with each
  change.
- **Compile timeout 240s stays.** The increase from 120s is load margin
  for saturated CI runners, not a masking of a compiler regression —
  self-compile time is unchanged (~8-10 min on the bootstrap linear-scan
  checker, see AGENTS.md). Shortening it reintroduces spurious CI kills.
- **Windows signal handling: Wine verification accepted.** The
  signal-keywords tests pass under Wine; the code paths are the
  documented Win32 console-control APIs. A real-Windows pass remains
  desirable but is not a merge blocker — CI covers Windows natively.
- **PBKDF2-HMAC-SHA512 vectors.** RFC 7914 publishes no SHA-512 vectors,
  so the tests use independently generated vectors cross-checked against
  OpenSSL's own `PKCS5_PBKDF2_HMAC` output — the implementation under
  test and the reference are the same library, so the vectors pin the
  *wire format and iteration semantics* rather than re-deriving them.
- **Flat stdlib layout is intentional.** `std/au_*`, `std/cv_*`,
  `std/tts_*`, `std/stt_*` keep the stdlib's flat convention (like
  `std/web_*` historically); only multi-file modules with internal
  structure (vox, compiler helpers) earn subdirectories. Import paths
  are public API.
- **skink-nest relicensing Apache-2.0 → MIT.** Authorized: Mark is the
  sole author of skink-nest, so re-licensing the code he wrote is within
  his rights; the moved files carry MIT SPDX headers like the rest of
  the stdlib.
- **External source repos (skink-zilla, skink-cv, skink-audio,
  skink-tts, skink-stt, skink-vox, skink-nest, skink-uuid).** Now that
  the move-ins are complete — including the zilla framework layer
  (app/ctx/authz) the first pass dropped — the external repos are
  historical. They should be archived, not deleted: their git history is
  the provenance record. New work happens in-tree.
- **skink-uuid vs std/uuid.** `std/uuid.skink` provides v4 generation and
  parsing with the exact-format validation the web layer needs; the
  external skink-uuid's additional v1/v3/v5 generators were never used
  by any consumer. If v1/v3/v5 are ever needed they should be added to
  `std/uuid` in-tree; the external repo is superseded.
- **Real llama.cpp GGUF loading: VERIFIED 2026-12-14.** With
  `SKINK_LLAMA_CPP_LIB=vendor/llama.cpp/build-skink/bin/libllama.so`
  (b10472, commit-pinned by `build_llama_cpp.sh`) and
  `SKINK_TEST_LLAMA_GGUF=SmolLM2-135M-Instruct-Q4_K_M.gguf` (105 MB),
  `TestNativeLlamaCppGenerationEmbeddingsAndLifetime` passes: the real
  model loads in-process, generation respects the maxTokens cap,
  oversized prompts fail with the explicit context-size diagnostic, and
  embeddings/lifetime management work. The test stays opt-in so CI and
  machines without the native library remain hermetic.
