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

## Binary data is `[]uint8`, not string

Skink strings are NUL-terminated text carriers, but their language-level
length is explicit logical length rather than a rescan of bytes: RC-managed
strings record it in the runtime and compiled literals register their
compile-time length at startup. This makes indexing loops linear and keeps
a string's length stable even if a low-level byte store writes a NUL byte
inside it. NUL is still rejected in string literals/builders and still
terminates text at foreign C boundaries. Binary data must use `[]uint8`
and the explicit-length APIs in `std/binary`, `std/fs`, and `std/io`
(`ReadAllBytes`, `WriteAllBytes`, Reader/Writer byte variants).
`binary.RawString` exists only as a carrier pointer for explicit-length
C/file APIs. Its logical string length normally equals the copied byte
count, but the value is still not semantic text when it contains NUL or
non-text bytes; keep the byte slice length authoritative. Foreign C strings
without Skink length metadata remain NUL-discovered and must not be treated
as authoritative binary containers.

Because logical length is no longer merely allocation size in effect, any
RC-managed capacity-backed buffer whose current contents are shorter than its
allocation must publish the exact length with `Skink_str_set_len` before the
buffer is exposed as a string. Reallocating such a buffer preserves the
logical length across growth and clamps/reterminates it if the allocation
shrinks; builders, filtered decoders, and network body assembly republish
their exact length after appending or completion.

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
- **`any` equality is raw erased-word identity unless the concrete type is
  supplied.** `reflect.Hash`/`reflect.Equals` never infer string-ness from
  memory layout. The concrete string type compares and hashes content;
  unknown/non-string type names compare the erased word itself. Generic
  containers should therefore use `reflect.HashOf<T>`/`EqualsOf<T>` or
  checker-proven concrete types, not an untyped `any` key, when value
  equality matters.

## 2026-12-14 branch-review decisions — PROPOSED, pending Mark's ratification

These are Devin's *proposed* resolutions of the decision items the branch
review explicitly deferred to Mark. **They are not ratified.** The
follow-up review correctly flagged that they were recorded as settled
when they were Mark's to make; the section is re-framed accordingly.
Each entry should be confirmed, amended, or reversed by Mark — until
then treat them as recommendations with implementation consequences,
not project policy.

- **Correctness over compat stands — PROPOSED..** Every review fix that conflicted
  with a legacy behaviour (Eigenvalues error tensor, `ValueBytes` raw
  wire bytes, HMAC length validation, qualified-export fallback) was
  resolved in favour of correctness; the migration notes live with each
  change.
- **Compile timeout 240s stays — PROPOSED..** The increase from 120s is load margin
  for saturated CI runners, not a masking of a compiler regression —
  self-compile time is unchanged (~8-10 min on the bootstrap linear-scan
  checker, see AGENTS.md). Shortening it reintroduces spurious CI kills.
- **Windows signal handling: Wine verification — RATIFIED by Mark
  2026-12-14, with caveat.** Wine evidence is accepted: the
  signal-keywords tests pass under Wine and the code paths are the
  documented Win32 console-control APIs. CAVEAT, per Mark's instruction:
  this acceptance stands only until a real-hardware/VM Windows run is
  possible — CI does NOT cover Windows natively (every job in
  `.github/workflows/ci.yml` is `ubuntu-latest`; Windows is
  cross-compiled, never executed), so Wine remains the only execution
  evidence. The caveat must stay visible in the documentation until a
  real Windows pass exists.
- **PBKDF2-HMAC-SHA512 vectors — PROPOSED..** RFC 7914 publishes no SHA-512 vectors,
  so the tests use independently generated vectors cross-checked against
  OpenSSL's own `PKCS5_PBKDF2_HMAC` output — the implementation under
  test and the reference are the same library, so the vectors pin the
  *wire format and iteration semantics* rather than re-deriving them.
- **Flat stdlib layout is intentional — PROPOSED..** `std/au_*`, `std/cv_*`,
  `std/tts_*`, `std/stt_*` keep the stdlib's flat convention (like
  `std/web_*` historically); only multi-file modules with internal
  structure (vox, compiler helpers) earn subdirectories. Import paths
  are public API.
- **skink-nest relicensing — PROPOSED. Apache-2.0 → MIT.** Authorized: Mark is the
  sole author of skink-nest, so re-licensing the code he wrote is within
  his rights; the moved files carry MIT SPDX headers like the rest of
  the stdlib.
- **External source repos (skink-zilla, skink-cv, skink-audio,
  skink-tts, skink-stt, skink-vox, skink-nest, skink-uuid).** Now that
  the move-ins are complete — including the zilla framework layer
  (app/ctx/authz) the first pass dropped — the external repos are
  historical. **RATIFIED and EXECUTED 2026-12-14:** skink-zilla,
  skink-audio, skink-tts, skink-stt, skink-vox, skink-nest, and
  skink-uuid are archived on GitHub (read-only, history preserved as
  the provenance record) — verified via the GitHub API. skink-cv is
  deliberately NOT archived (see the OpenCV entry). New work happens
  in-tree.
- **skink-uuid vs std/uuid — PROPOSED superseded.** Corrected comparison
  (the original record understated std): `std/uuid.skink` already exports
  `NewV1` through `NewV8` plus parsing and exact-format validation — it
  covers everything the external skink-uuid repo offers, and more
  (v6/v7/v8). The external repo is therefore strictly superseded; there
  is nothing left to port. Ratifying this means archiving skink-uuid.
- **Real llama.cpp GGUF loading: VERIFIED 2026-12-14.** With
  `SKINK_LLAMA_CPP_LIB=vendor/llama.cpp/build-skink/bin/libllama.so`
  (b10472, commit-pinned by `build_llama_cpp.sh`) and
  `SKINK_TEST_LLAMA_GGUF=SmolLM2-135M-Instruct-Q4_K_M.gguf` (105 MB),
  `TestNativeLlamaCppGenerationEmbeddingsAndLifetime` passes: the real
  model loads in-process, generation respects the maxTokens cap,
  oversized prompts fail with the explicit context-size diagnostic, and
  embeddings/lifetime management work. The test stays opt-in so CI and
  machines without the native library remain hermetic.
- **pg legacy `ConnectParams` + `sslmode=prefer` — PROPOSED keep with
  documentation.** `ConnectParams` is plaintext-by-design and now says so
  in the first line of its doc comment, steering TLS users to
  `ConnectParamsMode`/DSN sslmode; it is an explicit escape hatch, not a
  silent default — the DSN path (what virtually all callers use) defaults
  remote hosts to verify-full. `sslmode=prefer` keeps libpq semantics:
  TLS attempted first, plaintext fallback only as an explicit opt-in
  choice by the user who wrote `prefer` — matching libpq is the least
  surprising behavior for a database driver, and the mode is never
  selected implicitly.
- **WebSocket client — assessed, not needed for the move-in.** zilla
  itself was server-only; no client existed there, so nothing was
  dropped. Nothing in the stdlib or moved modules requires a ws client
  today (server-push consumers inside Skink are served by the ws server
  side; outbound needs are HTTP, covered by `std/api`). If a client is
  ever wanted, the frame layer (`Read`/`Write` with explicit lengths)
  is already correct for the client role — what is missing is the
  client handshake (POST of the upgrade request, masking-by-default on
  writes, and the accept-key verification). That is additive work, not
  a move-in regression.
- **pg live test evidence: VERIFIED 2026-12-14.** `tests/pg_live_test.sh`
  ran against a real PostgreSQL 16 server (podman, local `postgres:16`
  image, TLS-enabled temporary container) and PASSED — not skipped. The
  skip path prints an explicit SKIP message; today's run printed PASS.
- **OpenCV/skink-cv completeness — assessed 2026-12-14.** skink-cv has two
  layers. The pure-Skink image layer (`cv`, `cv_img`, `cv_ops`, `cv_filter`,
  `cv_io`, `cv_png`, `cv_bmp`, `cv_ppm`, `cv_feat`) is moved in COMPLETE:
  all nine modules exist in-tree with identical line counts, the diffs
  being only the import-path rewrites (`cv_img` → `std/cv_img`). The
  second layer — `ocv/`, the bindings to the system OpenCV 4.x C++ library
  (1903-line `cvocv.skink` + `shim.cpp`, covering cascade/QR/ArUco object
  detection, video capture/writing, motion analysis, feature descriptors,
  DNN inference, camera calibration) — is NOT moved in. It requires
  system OpenCV (10 shared libraries + headers), which is not installed
  on this machine, so an in-tree move could not be tested here. PROPOSED:
  move `ocv/` into `std/ocv/` in a follow-up on a machine with OpenCV
  installed (its `[link]` manifest already integrates with the driver's
  linkspec support, so the move is mechanical); until then the external
  skink-cv repo remains authoritative FOR THE OCV LAYER ONLY.
  **RATIFIED by Mark 2026-12-14:** the ocv/ layer stays OUT of the
  stdlib permanently — the system-OpenCV dependency is too heavy for
  the standard library, and the parts needing those libraries belong in
  the module. skink-cv therefore stays an active (non-archived) repo
  because of ocv/. Mark has since installed OpenCV locally, so the ocv
  test suite can be executed for completeness evidence.
- **Windows DLL naming in the llama loader — already correct.** The
  candidate list is `libllama.dll` then `llama.dll` (and the ggml loader
  mirrors it): official llama.cpp Windows releases ship `llama.dll`,
  some build layouts produce `libllama.dll`; both are tried in order.
- **Language-level OOM (item 8 second half) — documented limitation, not
  fixed.** Generated code does not NULL-check every allocation; under
  genuine malloc-failure the process will typically fault rather than
  raise a catchable error. Fixing this properly means emitter-level
  allocation checking on every `make`/concat/closure — a compiler
  feature, not a review fix. The realistic mitigation today is that the
  runtime's RC layer is the authority on lifetimes, so the fault is a
  crash, never a silent corruption. PROPOSED: accept as a documented
  limitation unless a hard real-time/embedded target emerges.
- **OpenCV evidence: VERIFIED 2026-12-14.** With OpenCV 4.13.0 installed,
  the skink-cv harness passes completely: `cv_test` 19/19 (the pure
  layer — content-identical to the in-tree `std/cv_*` modules, verified
  by diff: only import paths differ) and `ocv_test` 39/39 (the system
  OpenCV bindings: image IO, colour, transforms, filtering, morphology,
  contours, Hough, histograms, features, template matching, cascade/QR/
  ArUco detection, video, motion, descriptors, DNN, calibration).
- **External repos: ARCHIVED 2026-12-14 per Mark's instruction.**
  skink-zilla, skink-audio, skink-tts, skink-stt, skink-vox, skink-nest,
  and skink-uuid are archived on GitHub (verified `archived: true` via
  API). skink-cv remains active as the home of the ocv/ layer.
