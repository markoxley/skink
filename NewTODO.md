# Skink — finish every stubbed, mocked or otherwise incomplete feature

## Who this is for

Devin. You are completing unfinished work in the Skink language
repository. Mark asked for every feature that is currently stubbed,
mocked or otherwise incomplete to be finished. This prompt is the
complete, unambiguous scope for that job. Nothing outside it is in
scope. If anything in it is unclear, stop and ask Mark (through the
usual relay) before guessing.

## Repository and starting point

- Main repository: `markoxley/skink` (public, on GitHub).
- Starting HEAD: `79ef5eda5bbf6c2d7cc6d6eae9b9ce84f57ffae1`
  ("Bump version to 0.2.125", 11 Dec 2026).
- Items 7, 10 and 11–18 live in other repositories, and each of
  those items names its own repository and HEAD. Do not move their
  code into the main repository unless the item explicitly says to.
  The repositories used by this prompt are:
  - `markoxley/skink` — `79ef5eda` (items 1–6, 8, 9)
  - `markoxley/skink-cv` — `06cc4d90` (item 7, OpenCV backend)
  - `markoxley/skink-zilla` — `82d59dba` (items 10, 11)
  - `markoxley/skink-audio` — `530f90f1` (item 13)
  - `markoxley/skink-tts` — `34fdffc0` (item 14)
  - `markoxley/skink-stt` — `01b2c7ef` (item 15)
  - `markoxley/skink-vox` — `759dfd18` (item 16)
  - `markoxley/skink-nest` — `add08b59` (item 17)
  - `markoxley/skink-postgres` — `3d8df134` (item 3)
  - `markoxley/skink-uuid` — `fb6e3ba7` (item 18)
- Every file and line number below refers to the stated HEAD. If a
  HEAD has moved when you start, re-verify each line reference before
  changing anything, and say so in your report if a reference moved.
- Work on a branch. One commit per item below. Do not push to
  `main` and do not cut a release — releases come only from
  `./release.sh`, which is Mark's job.

## What "complete" means

For each item in scope, all of the following must be true before the
item counts as done:

1. The feature works as specified in the item's acceptance criteria.
2. There are tests covering it, and they pass.
3. The full test suite (including integration tests) passes with the
   change in place.
4. Every document that described the old, incomplete behaviour has
   been updated to describe the new behaviour.
5. The item is marked done in the file that tracked it
   (`TODO.md` checkbox, `comp_error.md` entry, or the file's own
   header comment).

A feature is not done because the code compiles, or because the stub
was deleted. It is done when the behaviour exists, is tested, and is
documented.

## Item 1 — In-process llama.cpp backend (the largest item)

**Files:** `std/runtime/llm_rt.c`, `std/llm.skink`
(and its tests in `std/llm_test.skink`).

**Current behaviour, exactly:** `std/runtime/llm_rt.c` is deliberate
stubs. `Skink_llm_load_model` always returns 0 (no model loaded).
`Skink_llm_generate` always returns an empty string.
`Skink_llm_embeddings` always returns NULL with zero length.
`Skink_llm_free` does nothing. `Skink_llm_last_error` returns the
fixed string `"llm backend not available"`. `std/llm.skink` says this
in its HONEST BACKEND STATEMENT header, and
`docs/language-decisions.md` records "Native in-process LLM inference
is a stub."

**Required behaviour:**

- Implement the native llama.cpp shim behind the exact same C
  symbols, with the exact same signatures. Do not change the API:
  - `int64_t Skink_llm_load_model(const char *path, int n_ctx)`
  - `char *Skink_llm_generate(int64_t handle, const char *prompt, int max_tokens)`
  - `float *Skink_llm_embeddings(int64_t handle, const char *text, int *outLen)`
  - `void Skink_llm_free(int64_t handle)`
  - `char *Skink_llm_last_error(void)`
- `LoadModel` must load a real GGUF file and return a non-zero
  handle on success, and return 0 with a meaningful message
  available from `last_error` on failure (bad path, bad file,
  out of memory).
- `Generate` must return real generated text for a valid handle,
  honouring `max_tokens`.
- `Embeddings` must return a real embedding vector and set `*outLen`
  to its length.
- `Free` must release the model.
- The shim is **optional**, as the current design intends: the build
  must still succeed on a machine without llama.cpp installed, and
  on such a machine `LoadModel` must fail cleanly with a useful
  error (the current graceful-failure behaviour), not crash and not
  break the build.
- The pure-Skink HTTP backend in `std/llm.skink` (llama-server,
  Ollama, vLLM, LM Studio, OpenAI) must keep working exactly as it
  does now. Do not change the routing rules in the HONEST BACKEND
  STATEMENT: `LoadModel()` always attempts the native path; context
  methods route to the native backend when the handle is non-zero
  and otherwise to HTTP; the package-level helpers
  (`ChatCompletionEx` / `GenerateText` / `Embed`) always use HTTP.
- You decide how llama.cpp is obtained and linked (system package
  or a vendored build), but the choice must be written down in the
  build documentation, must be reproducible from a clean checkout,
  and must not require a manual step that is not documented.

**Acceptance criteria:**

- A Skink program can call `llm.LoadModel` on a real GGUF file,
  get a non-zero handle, generate text from a prompt, get an
  embedding vector, and free the model, with no llama-server
  running.
- The same program with llama.cpp absent fails cleanly at
  `LoadModel` with an error message, and the HTTP backend still
  works in that configuration.
- `std/llm_test.skink` no longer asserts stub behaviour
  unconditionally: the old stub-behaviour tests become conditional
  (real-backend assertions when a backend is present, graceful
  failure assertions when it is not), and new tests cover load,
  generate, embeddings, free, and failure paths.
- The HONEST BACKEND STATEMENT in `std/llm.skink` is rewritten to
  describe the real backend, and `docs/language-decisions.md` no
  longer says in-process inference is a stub.

## Item 2 — Signal handling on Windows

**File:** `std/runtime/fs_rt.c`, around line 861.

**Current behaviour, exactly:** on Windows, `Skink_signal_handle`
is a stub that always returns -1 ("signal handling not yet
supported"). The POSIX side works: it keeps a registry of Skink
closure handles per signal number and dispatches through a C
trampoline (`skink_signal_tramp`), with a documented note that a
Skink handler that allocates is not async-signal-safe and should
only set flags or do trivial work.

**Required behaviour:**

- Implement the Windows equivalent behind the same C signature:
  `int Skink_signal_handle(int sig, void *fn)`.
- Use the Windows console-control mechanism for the signals that
  have a Windows counterpart (SIGINT, SIGTERM, SIGBREAK at minimum).
  The same registry-and-trampoline semantics as the POSIX side
  must hold: registering a Skink closure handle for a signal number,
  dispatching to it when the event arrives, returning 0 on success
  and -1 on failure (bad signal number, null handler, registration
  failure).
- The async-signal-safety note that applies on POSIX must be stated
  for Windows too, in `std/os` documentation, with whatever
  Windows-specific wording applies.

**Acceptance criteria:**

- A Skink program on Windows can register a handler for SIGINT
  and have it invoked on Ctrl-C, and can register and receive the
  other mapped signals.
- Registering an invalid signal number or a null handler returns -1
  without crashing.
- The POSIX behaviour is unchanged, and its tests still pass.
- **Verification note:** CI is Ubuntu-only and Windows is
  cross-compiled, never tested natively. There is no Windows CI run
  to prove this. Verify by cross-compiling and then running the
  test on a real Windows machine or Windows VM, and state in your
  report exactly where and how it was run. Do not mark this item
  done on a cross-compile alone.

## Item 3 — PostgreSQL driver: reconcile, then complete

**Files:** `std/pg.skink` (main repository) and
`markoxley/skink-postgres`, HEAD `3d8df134` (postgres.skink,
pg_conn.skink, pg_dbx.skink, pg_msg.skink, pg_type.skink).

**Current behaviour, exactly:** there are two PostgreSQL drivers,
and the one in the standard library is the stale one.
`std/pg.skink` documents four limitations in its own header:

1. SSLRequest/TLS negotiation is not implemented: connections are
   unencrypted and should only be used on localhost or trusted
   private networks. The header says "TLS support may be added on
   top of std/tls in the future."
2. All result values use the text format; binary-format decoding is
   not implemented.
3. LISTEN/NOTIFY, COPY, prepared-statement caching, and pipelining
   are not implemented.
4. Password strings are measured with `strlen`: a password
   containing an embedded NUL byte is truncated (the header notes
   the same limitation exists in `std/crypto`).

`std/pg.skink` does already have SCRAM-SHA-256 authentication.
`markoxley/skink-postgres` is a pure-Skink implementation of the
v3 wire protocol built on `skink-dbx`, and its README claims
things `std/pg.skink` lacks: TLS upgrade, extended query
protocol, parameter binding, and typed result decoding.

**Required behaviour — reconcile first, do not implement from
scratch what already exists:**

1. Compare the two drivers function by function: connection and
   startup, authentication, query protocols, parameter binding,
   result decoding, transactions, error handling. For each
   capability, the better implementation wins, and the result is
   a single PostgreSQL driver in `std/` that replaces
   `std/pg.skink`. Do not keep two drivers. Do not copy code
   blindly from one to the other: understand each piece before
   moving it, and keep the `std/pg.skink` public API where the
   two disagree, unless the `skink-postgres` API is clearly
   better, in which case say so in your report and use it.
2. After the reconciliation, implement whatever remains of the
   four limitations above:
   - TLS connections, built on `std/tls`, with peer verification
     on by default. Plaintext must remain available for
     localhost and trusted networks, explicitly opted into, and
     must not become the silent default for remote hosts.
   - Binary-format result decoding for the types the driver
     already decodes in text format (int2/4/8, float4/8, bool,
     bytea, timestamp/date/time as raw strings where the text
     path already returns raw strings).
   - LISTEN/NOTIFY, COPY, prepared-statement caching, and
     pipelining.
   - Passwords containing an embedded NUL byte must not be
     silently truncated. Fix it in the driver and in
     `std/crypto` if the same measurement is the cause there;
     if the PostgreSQL wire protocol itself forbids NUL in a
     password, return an explicit error instead of truncating
     silently.

**Acceptance criteria:**

- One PostgreSQL driver exists in `std/`. `std/pg.skink` is
  replaced, not duplicated, and no second driver remains in the
  main repository.
- Each of the four sub-items has tests: a TLS connection to a
  local TLS-enabled Postgres, binary-format decoding of each
  supported type, a LISTEN/NOTIFY round trip, a COPY in and out,
  a prepared statement executed more than once (proving caching
  is used, not just re-prepared), pipelined queries, and a NUL
  password either working or producing an explicit error.
- The LIMITATIONS header is updated to remove each limitation
  as it is fixed. Nothing that is fixed may remain listed as a
  limitation.
- Existing `std/pg.skink` behaviour for plaintext localhost
  connections is unchanged, and its existing tests still pass.
- Your report states, capability by capability, which driver
  each part came from and why.

## Item 4 — Global map initialisation with `make()`

**File:** `std/lexer.skink`, around line 284 (comment), and the
code generator.

**Current behaviour, exactly:** the comment in `std/lexer.skink`
says "global map initialization with make() is not yet supported
by the codegen", so `lookupKeyword` classifies keywords with a
series of string comparisons instead of a hash map.

**Required behaviour:**

- The code generator must support global-scope map initialisation
  with `make()`, so a program can declare a global map with
  `make()` and use it. The construct that is currently unsupported
  must compile and run correctly at global scope, with the same
  semantics as a map created with `make()` inside a function.

**Acceptance criteria:**

- A test program with a global map created by `make()` compiles,
  runs, and the map reads and writes correctly.
- After the codegen fix, simplify `lookupKeyword` in
  `std/lexer.skink` to use a map — but only if that is a pure
  simplification with the full test suite still green. If the
  simplification is not clean, leave the string comparisons in
  place and say so in your report.
- The comment at `std/lexer.skink` line 284 is removed or
  rewritten to describe the new behaviour.

## Item 5 — Tensor eigenvalues beyond 2x2

**File:** `std/tensor.skink`, around line 580.

**Current behaviour, exactly:** `Eigenvalues` panics with
"Eigenvalues: only 2x2 matrices are supported" for anything that
is not 2x2, and panics with "Eigenvalues: complex eigenvalues are
not supported" when the discriminant is negative.

**Required behaviour:**

- `Eigenvalues` must work for NxN real matrices with real
  eigenvalues, not only 2x2.
- For a matrix whose eigenvalues are complex, it must return an
  error value instead of panicking. (Do not invent a complex
  number type for this; an error value is the correct result.)

**Acceptance criteria:**

- Tests cover a 2x2 case (existing behaviour preserved), a 3x3
  and a 4x4 case with known real eigenvalues, and a case with
  complex eigenvalues that returns an error instead of panicking.
- Neither panic message remains reachable from `Eigenvalues`.

## Item 6 — Spawn-thunk struct receiver leak (`comp_error.md` #169)

**File:** `comp_error.md`, entry #169, and the emitter/spawn code
it refers to.

**Current behaviour, exactly:** entry #169 is the only open entry
in `comp_error.md`. It reads: "passByRef struct receivers in spawn
thunks leak retained fields — OPEN (tracked, bounded)". A struct
passed by reference as a spawn-thunk receiver retains fields that
are never released.

**Required behaviour:**

- Fix the leak: retained fields of a passByRef struct receiver
  must be released when the spawn thunk completes.
- Add a regression test that would have caught the leak (a spawn
  thunk with a passByRef struct receiver, run to completion, with
  the retained fields provably released).

**Acceptance criteria:**

- The regression test passes and fails on the old code.
- The full test suite passes.
- Entry #169 in `comp_error.md` is marked FIXED, with the fix
  described in the entry.
- **Only if you can demonstrate the fix is infeasible:** do not
  silently leave it. Document the bound on the leak and the
  workaround (pointer receiver) in `comp_error.md` and in the
  language documentation, and report back to Mark for a decision.
  "Infeasible" means you tried the fix and can show why it cannot
  be done, not that it looks hard.

## Item 7 — Complete OpenCV bindings

**Repository:** `markoxley/skink-cv`, HEAD
`06cc4d9045c998e265c6115250f3d3fbee9fabc4`. This item does not
live in the main repository. Do not move it there.

**Current state, exactly:** `skink-cv` has a pure-Skink core
(codecs, geometry, filters, features) and an optional OpenCV
backend in the `ocv/` subpackage. The backend is minimal: five
operations only. `ocv/shim.cpp` (a tiny C ABI bridge) exposes
`skinkcv_free`, `skinkcv_write` (imwrite), `skinkcv_blur`
(GaussianBlur), `skinkcv_canny` (Canny) and `skinkcv_detect_faces`
(Haar cascade). `ocv/cvocv.skink` exposes `Load`, `Save`,
`GaussianBlur`, `Canny` and `DetectFaces`. The subpackage links
`opencv_core`, `opencv_imgproc`, `opencv_imgcodecs`,
`opencv_objdetect` and `opencv_videoio`. The pure-Skink core works
without OpenCV; the backend needs system OpenCV 4.x
(`libopencv-dev` on Debian/Ubuntu, `opencv-devel` on Fedora).

**Required behaviour:** complete bindings. Skink is built for
robotics and AI, and vision is crucial, so a five-function backend
is not enough. Extend the `ocv/` backend (shim + Skink side) to
cover the vision pipeline end to end:

- Video capture (`VideoCapture`): camera input, frame grabbing,
  camera properties. This is the one the robotics work needs
  most and it is currently missing entirely.
- Colour conversion, geometric transforms (resize, rotate, flip,
  warp), and the full filter/morphology set in `imgproc`.
- Contours, Hough transforms, feature detection, descriptor
  extraction and matching.
- Optical flow and background subtraction (video analysis).
- Object detection: Haar cascades (already present) plus
  DNN-based detection.
- Camera calibration.
- Anything else in the five linked libraries
  (`opencv_core`, `opencv_imgproc`, `opencv_imgcodecs`,
  `opencv_objdetect`, `opencv_videoio`) that operates on images,
  video or detection results and has a sensible Skink mapping.

**Acceptance criteria:**

- Before implementing, write the coverage table into
  `ocv/README.md`: every function the backend exposes, grouped by
  OpenCV module, with the functions added by this item marked.
  "Complete" is judged against that table: a function on the
  table must be implemented and tested, and a function left out
  must be listed with a reason (for example, "no meaningful Skink
  mapping"). Do not leave functions unlisted.
- Every new binding has a test. Tests that need a camera must be
  marked so they skip cleanly on a machine with no camera; tests
  that need only files must run anywhere OpenCV is installed.
- The pure-Skink core is untouched except where the backend
  delegates to it. The backend stays optional: the core works
  with no OpenCV installed, and the build works with no OpenCV
  installed.
- The `TODO.md` item in the main repository ("Bindings for
  OpenCV — deferred") is checked off once this item is done, with
  a note pointing at `markoxley/skink-cv`.

## Item 8 — `prod_fixes.md` items 3 and 4 (verify first, then fix)

**File:** `prod_fixes.md` (Production Readiness Remediation Plan).

**Current state, exactly:** items 1 and 2 of this plan are already
done and are NOT part of this job — slice expressions
(`emitSliceExpr`, `std/emitter.skink` line 12147) do real work, and
the `**` power operator has a case in `emitInfixExpr`
(`std/emitter.skink` line 7426). Do not redo them. Items 3 and 4
have unknown status; verify each one before touching it:

- **Item 3 — null checks after every runtime allocation.**
  `malloc` / `calloc` / `realloc` results in `std/runtime/*.c`
  were dereferenced without null checks, causing segfaults under
  memory pressure. Follow the steps in the file: audit every
  allocation in the runtime C files, return an error value on
  failure, surface failures as errors where the Skink-facing API
  allows it, and add tests that simulate allocation failure where
  feasible.
- **Item 4 — RC string lifetime for map keys.** `str.Concat`
  returns RC-managed strings, but maps did not retain their keys,
  so keys could be freed while still in the map. Follow the steps
  in the file: make map insertion retain keys (and values) and
  release them on removal/free, remove the manual
  `mallocString` / `concatMalloc` workarounds in `std/logic.skink`
  once the language handles it correctly, and add stress tests
  using `str.Concat`-produced strings as map keys.

**Acceptance criteria (per item):**

- First reproduce the problem and confirm it is still open. If
  it is already fixed, do not re-fix it: record the evidence
  (file, line, test) that shows it is fixed, and move on.
- If it is open, fix it following the steps in `prod_fixes.md`,
  with tests that fail on the old code and pass on the new code.
- Update `prod_fixes.md` to record the outcome for each item.

## Item 9 — HMAC-SHA512 (security — cannot be skipped)

**File:** `std/crypto.skink` (main repository).

**Current behaviour, exactly:** `std/crypto.skink` provides MD5,
SHA1, SHA256 and HMAC-SHA256, plus PBKDF2-HMAC-SHA256. There is
no SHA-512 anywhere in `std/`: no `Sha512`, no `HmacSha512`, no
`EVP_sha512`. This is a security gap, not a nice-to-have: Nexus
bearer authentication depends on HMAC-SHA512, and the port
readiness review lists its absence as a blocker.

**Required behaviour:** add the SHA-512 counterparts of the
existing SHA-256 functions, following the same naming, shape and
security discipline. Specifically:

- `Sha512Bytes` / `Sha512` / `Sha512Hex`, built on OpenSSL's
  `SHA512()` C function the same way `Sha256Bytes` is built on
  `SHA256()`.
- `HmacSha512Bytes` / `HmacSha512`, built the same way
  `HmacSha256Bytes` is built: block size 128, digest 64 bytes,
  key longer than the block size hashed down to 64 bytes,
  ipad `0x36` / opad `0x5c`, inner then outer hash, and
  `OPENSSL_cleanse` on every key-derived intermediate before
  freeing. The explicit-length `Bytes` variants are the safe
  ones; the `strlen`-based variants carry the same deprecation
  note as their SHA-256 equivalents (they truncate at NUL bytes).
- A PBKDF2-HMAC-SHA512 path, built the same way the existing
  PBKDF2-HMAC-SHA256 path is built (`PKCS5_PBKDF2_HMAC` with an
  `EVP_sha512()` digest instead of `EVP_sha256()`).
- Update the module header comment, which currently lists "MD5,
  SHA1, SHA256, HMAC-SHA256" and "PBKDF2-HMAC-SHA256", to include
  SHA-512 and HMAC-SHA512.

**Acceptance criteria:**

- SHA-512 verified against the FIPS 180-4 / RFC 4634 test
  vectors.
- HMAC-SHA512 verified against the RFC 4231 test vectors
  (including the long-key cases).
- PBKDF2-HMAC-SHA512 verified against the RFC 7914 test vectors.
- Tests cover the `Bytes` (explicit-length, NUL-safe) variants
  with inputs containing NUL bytes.
- No change to the existing SHA-256 / HMAC-SHA256 behaviour, and
  their tests still pass.

## Item 10 — WebSocket server (verify — do not build one)

**Repository:** `markoxley/skink-zilla`, HEAD
`82d59dba3ff161fbcdb679740cff888f56d76e4a`. This item is
verification only. No new WebSocket code belongs in the main
repository.

**Current state, exactly:** the main repository has no native
WebSocket server module, but one already exists in
`markoxley/skink-zilla`: `zilla_ws.skink` is a WebSocket
(RFC 6455) server implementation. `Upgrade()` validates the
handshake headers, hijacks the connection through
`ResponseWriter.Hijack`, and runs a frame loop. Frames are
decoded and encoded with masking (client-to-server masked,
server-to-client unmasked), and both plain-TCP and TLS
connections are supported. Its public API is `Read`, `Write`,
`WriteText`, `WriteBinary`, `Ping`, `Pong`, `Close`, `Upgrade`,
and the opcode constants. `zilla.skink` says importing `zilla`
is enough for the common WebSocket modules. It has
`live_test.skink` and `cov_test.skink`.

**Required behaviour:**

- Do not build a WebSocket server in the main repository. It
  already exists in zilla.
- Verify it: run zilla's own tests (`live_test.skink`,
  `cov_test.skink`), and run a live upgrade test of `zilla_ws`
  against the main repository's `std/web` server through the
  hijack path — a real HTTP upgrade to 101 Switching Protocols,
  then text and binary frames both ways, a ping/pong round trip,
  and a clean close.
- If the verification finds a bug or a gap in `zilla_ws`, fix it
  in `skink-zilla` (one commit, tests included) and report it.
- If the verification shows a WebSocket *client* is also needed
  (zilla_ws is server-side only), do not build one unprompted.
  Report it to Mark as a scoped follow-up.

**Acceptance criteria:**

- A written record of the verification: which tests were run,
  where, and their result, plus the live upgrade test described
  above passing.
- No WebSocket server code added to the main repository.

## How a move-in works (applies to items 11–17)

Each of these items moves a module from its own repository into
the main repository's standard library. The procedure is the same
for all of them:

1. Copy the module files listed in the item into `std/`.
   Single-file modules go directly in `std/` (for example
   `std/nest.skink`). Multi-file modules go in a subdirectory
   named after the module (for example `std/audio/`,
   `std/vox/`), with their data files preserved (for example
   `skink-vox`'s `internal/` model and wordlist files move with
   the modules that need them).
2. Update the import paths from `mod/markoxley/<repo>/...` to
   `std/...`, in the moved files and in any other file that
   imports them.
3. Mirror the moved files into `bootstrap-home/std/`. The
   compiler builds itself from that copy, and the two copies
   must stay in sync — the three-way drift in `TODO.md` item 1
   is what happens when they do not.
4. Move the module's own tests with it. They must pass in their
   new location. Demo and example files (`demo/`, `*_test`
   files that are tours rather than tests) stay out; if a file
   is an example rather than part of the module, leave it and
   say so in your report.
5. Do not change the module's behaviour during the move. A move
   is a relocation, not a rewrite. Any behaviour change is a
   separate commit after the move is proven good.
6. Leave the source repository untouched. Do not delete it and
   do not edit it. Mark decides what happens to it.
7. Update the documentation that referenced the old import path.

## Item 11 — Move `skink-zilla` into `std/` (WebSocket, plus audit)

**Repository:** `markoxley/skink-zilla`, HEAD `82d59dba`.
Files: `zilla.skink`, `zilla_app.skink`, `zilla_authz.skink`,
`zilla_cors.skink`, `zilla_ctx.skink`, `zilla_jwt.skink`,
`zilla_ratelimit.skink`, `zilla_session.skink`,
`zilla_upload.skink`, `zilla_ws.skink`.

**Current state, exactly:** zilla is a web framework, not just a
WebSocket module. It contains the WebSocket server (`zilla_ws`),
plus app, authorisation, CORS, context, JWT, rate limiting,
sessions and upload modules. `std/web` already has a web server
(`server.skink`, `auth.skink`, `types.skink`, `tmpl.skink`) with
JWT, sessions, CSRF and cookies.

**Required behaviour:**

1. Move `zilla_ws.skink` into `std/` as the WebSocket module.
   This is the definite part: the main repository has no native
   WebSocket server, and this is it.
2. Audit the remaining zilla modules against `std/web`. Move in
   only the ones that add capability `std/web` lacks. Do not
   duplicate anything `std/web` already has. For each module,
   your report must state: moved in, or already covered by
   `std/web` (with the file and line that covers it).

**Acceptance criteria:**

- `zilla_ws` works from `std/`, with its tests passing in their
  new location, and the live upgrade test from item 10 still
  passes against it.
- No capability is duplicated between `std/web` and the moved
  zilla modules.
- The audit in your report covers every zilla module by name.

## Item 12 — Move the `skink-cv` pure core into `std/`

**Repository:** `markoxley/skink-cv`, HEAD `06cc4d90`.
Files: `cv.skink`, `cv_img.skink`, `cv_png.skink`,
`cv_bmp.skink`, `cv_ppm.skink`, `cv_io.skink`, `cv_ops.skink`,
`cv_filter.skink`, `cv_feat.skink`, and their tests.

**Current state, exactly:** the pure-Skink core — image codecs
(PNG/BMP/PPM), geometry ops, convolution filters, and feature
extraction. No native dependencies. The `ocv/` OpenCV backend
stays out (item 7); this item moves only the pure core.

**Acceptance criteria:**

- The core works from `std/`, with its tests passing in their
  new location.
- The `ocv/` backend is untouched and still works against the
  moved core.
- Nothing in the move introduces a native dependency into the
  main repository's build.

## Item 13 — Move `skink-audio` into `std/`

**Repository:** `markoxley/skink-audio`, HEAD `530f90f1`.
Files: `audio.skink`, `au_pcm.skink`, `au_wav.skink`,
`au_dsp.skink`, `au_fft.skink`, `au_synth.skink`,
`au_play.skink`, and their tests.

**Current state, exactly:** pure-Skink audio processing — PCM
buffers, WAV codec, DSP, FFT spectrum analysis, synthesis, and
subprocess playback. No external libraries; playback shells out
to whatever system player exists.

**Acceptance criteria:**

- The module works from `std/`, with its tests passing in their
  new location.
- The two known gaps stay known and are not silently fixed or
  hidden by the move: no WSOLA time-stretch, no reverb. If you
  fix either, that is a separate commit after the move, and your
  report must say so.

## Item 14 — Move `skink-tts` into `std/`

**Repository:** `markoxley/skink-tts`, HEAD `34fdffc0`.
Files: `tts.skink`, `tts_iface.skink`, `tts_http.skink`,
`tts_proc.skink`, `tts_rest.skink`, and their tests.

**Current state, exactly:** text-to-speech with a pluggable
provider interface — an OpenAI-compatible REST provider and
subprocess providers for offline engines (espeak/espeak-ng,
piper, macOS `say`). Engines are discovered at runtime; none is
a build dependency.

**Acceptance criteria:**

- The module works from `std/`, with its tests passing in their
  new location. Tests that need a real engine must skip cleanly
  on a machine with no engine installed.
- No engine becomes a build dependency of the main repository.

## Item 15 — Move `skink-stt` into `std/`

**Repository:** `markoxley/skink-stt`, HEAD `01b2c7ef`.
Files: `stt.skink`, `stt_iface.skink`, `stt_http.skink`,
`stt_proc.skink`, `stt_rest.skink`, and their tests.

**Current state, exactly:** speech-to-text with a pluggable
provider interface — an OpenAI-compatible REST provider
(`/v1/audio/transcriptions`) and subprocess providers
(whisper.cpp CLI, plus a generic command-template provider for
vosk wrappers or any custom CLI). Engines are discovered at
runtime; none is a build dependency.

**Acceptance criteria:**

- The module works from `std/`, with its tests passing in their
  new location. Tests that need a real engine must skip cleanly
  on a machine with no engine installed.
- No engine becomes a build dependency of the main repository.

## Item 16 — Move `skink-vox` into `std/`

**Repository:** `markoxley/skink-vox`, HEAD `759dfd18`.
Files: `main.skink`, `ner.skink`, `segment.skink`, the
`internal/` directory (model, wordlist and data files), and
their tests.

**Current state, exactly:** natural-language processing —
tokenization, sentence segmentation, part-of-speech tagging,
named-entity extraction, case conversion, readability and usage
statistics. A behavioral port of the Go `prose` toolkit,
verified byte-identical against its shipped test corpus. The
module itself is pure Skink.

**Acceptance criteria:**

- The module works from `std/`, with its tests passing in their
  new location, including the corpus verification.
- The `internal/` data files move with the modules that need
  them. The `demo/` directory stays out.
- The files `.w1.skink` and `.wp.skink` in the repository root:
  check whether they are generated. If generated, do not move
  them; regenerate them in the new location if needed. If they
  are source, move them. Your report must state which it was.

## Item 17 — Move `skink-nest` into `std/`

**Repository:** `markoxley/skink-nest`, HEAD `add08b59`.
Files: `nest.skink`, and its tests. (`main.skink` in that
repository: move it only if it is part of the module, not an
example — check and report.)

**Current state, exactly:** configuration management — loading
from environment variables and configuration files (JSON, YAML,
XML) with a cascading priority system (file values, then
environment variables, then defaults), field-tag based
declaration, and nested struct support. A port of the Go `nest`
module, adapted to Skink's compile-time reflection model.

**Acceptance criteria:**

- The module works from `std/`, with its tests passing in their
  new location.

## Item 18 — `skink-uuid`: verify against `std/uuid.skink`, do not move

**Repository:** `markoxley/skink-uuid`, HEAD `fb6e3ba7`.
File: `uuid.skink`.

**Current state, exactly:** `std/uuid.skink` already exists in
the main repository and already covers RFC 9562 versions
v1/v2/v5/v6/v7, with `NewV7`, `NewV5`, namespace support, and
GUID interop. `skink-uuid` is a standalone UUID module.

**Required behaviour:**

- Compare `skink-uuid/uuid.skink` with `std/uuid.skink`
  function by function. If they are the same code, report that
  to Mark: the repository is redundant and he can retire it.
  If they differ, report the differences and which
  implementation is better, and do not move anything.
- Do not delete the `skink-uuid` repository. Do not change
  `std/uuid.skink`.

**Acceptance criteria:**

- A written comparison in your report: same code, or a list of
  differences with a recommendation.

## Out of scope — do not touch these

These are deliberate, and changing them would be wrong. They are
listed here so you do not "fix" them by mistake.

1. **GPIO / I2C / SPI workstation stub backends**
   (`std/gpio.skink` `BACKEND_STUB`, `std/i2c.skink`,
   `std/spi.skink`). The in-memory stub backend on desktop is
   intentional: it lets code run on a workstation with no hardware
   attached. It stays. The requirement is that the real backends
   work on a Pi (character device / sysfs for GPIO, `/dev/i2c-*`
   for I2C, real SPI). Do not remove or "complete" the stub
   backends. If you find a real-backend bug on Pi hardware, report
   it to Mark separately; it is not part of this job.
2. **`std/js` and `std/dom` natives on native runs.** These are
   transpiler/browser surfaces. On native runs they are stubs by
   design (methods return zero handles / "undefined"); they only
   do real work when transpiled to JavaScript for a browser.
   That is correct behaviour, not an incomplete feature.
3. **`std/resolver_min.skink`.** A minimal resolver stub that
   always returns "ok", used only during early bootstrap stages
   before the full resolver is available. Bootstrap-only; leave it.
4. **Everything else.** The v1 roadmap, Skink Studio, the
   Nexus/Keyhole Skink ports, and documentation rewrites are not
   this job. Do not expand the scope.
5. **MySQL, MSSQL, MongoDB and Redis drivers, and `skink-dbx`.**
   These live in their own ecosystem repositories
   (`markoxley/skink-mysql`, `markoxley/skink-mssql`,
   `markoxley/skink-mongo`, `markoxley/skink-redis`,
   `markoxley/skink-dbx`), not in the main repository. They are
   not part of this job. The only database bundled out of the box
   is SQLite. (PostgreSQL is different: it is a module in the
   main repository, `std/pg.skink`, and it is incomplete, so it
   is in scope as item 3.)
6. **`skink-tegu` (ORM), `skink-game`, and `skink-gnome`.**
   Tegu is the Skink ORM; an ORM is a big opinionated layer, not
   stdlib — the same reason `skink-mud` stays external. The game
   toolkit is a domain library, and its SDL2 backend needs system
   SDL2. The GNOME bindings need GTK4, libadwaita and
   GtkSourceView. None of these move in.
7. **Tooling, docs and sites.** `skinkjs`, `skink-lsp`,
   `skinkcov`, `skink-scales`, the editor plugins, `baby-skink`,
   the website, the books, tutorials, cookbook, samples and
   `awesome-skink` are not stdlib and are not part of this job.

## Working rules

1. One commit per item. Each commit message names the item number
   and what it does.
2. **Test after every item, before you commit it.** After each
   item, run the FULL test suite — `run_tests.sh`, including
   integration tests — with coverage on (`SKINK_COV=1`). The
   runtime writes one `.skinkcov` file per suite and `skinkcov`
   merges them into summary and LCOV reports. Do not batch the
   testing to the end, and do not commit an item you have not
   just tested.
3. **Add the missing tests.** For each item, list the tests that
   cover it. If any behaviour the item adds or changes has no
   test, write the test before you commit. The target is as close
   to 100% coverage as possible on the code the item added or
   changed. A line may only remain uncovered if you can
   demonstrate it is unreachable or untestable, and you must say
   so in your report for that item. Report the coverage figure
   for each item's new/changed code.
4. **Commit only when the item is proven good.** An item may be
   committed only when: the full test suite passes with coverage
   on, the coverage for its new/changed code is reported, and
   its documentation is updated. Never commit failing or
   untested work.
5. **Commit as Mark.** Author each commit as Mark Oxley
   <moxley71@gmail.com>, with Devin as co-author
   (`Co-Authored-By: Devin`), matching the existing history in
   the repository. Do not commit under any other name.
6. If a commit's tests fail after committing (for example on a
   different machine), fix forward in a new commit. Do not
   rewrite history.
7. If an item requires a change to the compiler beyond what the
   item describes, stop and ask Mark (through the relay) how to
   proceed. Do not redesign the compiler on your own initiative.
   (`TODO.md` states this rule for stdlib work; it applies to
   this whole job.)
8. Do not change any public API except where an item explicitly
   requires it. Do not renumber enums, change stored formats, or
   alter behaviour that existing tests rely on, except as an item
   directs.
9. Do not cut a release and do not touch the stage-0 version pin.
   Releases come only from `./release.sh`.
10. Update the documentation that described the old behaviour for
    every item you complete: the file's own header comments,
    `docs/language-decisions.md` where it records a stub,
    `comp_error.md` for item 6, `TODO.md` for item 7's report, and
    `prod_fixes.md` for item 8.
11. If you find another stub, mock or incomplete feature that is
    not listed above, do not silently add it to the scope. List it
    in your report and ask Mark whether it belongs in this job.

## Definition of done

The job is done when:

- Items 1–18 are implemented, tested and documented as above.
- After every item, the full test suite was run with coverage on,
  the coverage for that item's new/changed code was reported, and
  the item was committed as Mark Oxley with Devin as co-author
  only after it was proven good.
- The full test suite (including integration tests) passes.
- `TODO.md` has no unchecked items left.
- `comp_error.md` has no open entries left.

## Report back

When you finish (or when you are blocked), report back to Mark
with one section per item:

- What changed (files, with line references where useful).
- Tests run and their result.
- Documentation updated.
- Anything you could not do, and why.

Do not report "done" for an item that is only partly done. Say
exactly which acceptance criteria are met and which are not.
