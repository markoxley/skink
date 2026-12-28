# Compiler errors / limitations — active list

New issues discovered since the archive at `artifacts/comp_error.md` (#1–#138). Continue numbering from #139.

## #139 — `fn main(args: []string)` compiles but `args` is always empty — FIXED 2026-10-19

- **Severity:** medium — silent wrong behavior; the program builds and runs but can never see command-line arguments.
- **Symptom:** `fn main(args: []string) -> int { println(len(args)) ... }` prints `0` no matter how many arguments are passed. No diagnostic.
- **Root cause:** the emitted C entry point calls `@_skink_main()` with no parameters (`emitRuntimeMain` in `std/emitter.skink`), so a `main` that declares an `args` parameter is invoked with it uninitialized/empty. argc/argv are only stored into runtime globals for `os.Args()` / `os.ArgsCount()`.
- **Fix:** `emitRuntimeMain` now detects a `main` with exactly one `[]string` parameter and passes the result of `@_skink_runtime_get_argv()` (argv as a slice header, identical to `os.Args()`, including argv[0]). `checkFnDecl` rejects any other parameter signature on module-main `main` (e.g. `fn main(n: int)`) with "main must take no parameters or a single []string parameter...". Library-module and method `main`s are unaffected.
- **Regression:** `std/main_args_test.skink` (standalone; asserts args == os.Args() and re-execs itself to verify argv passthrough), `std/compilefail/cf_main_args.skink` (rejected signature).
- **Found via:** skink-tutorials `16-building-a-small-project.md` uses this signature in `main.skink`; it now works as documented.

## #140 — `x in s` and `for v in s` segfault on a null set — FIXED 2026-10-20

- **Severity:** high — hard crash (SIGSEGV) at runtime.
- **Symptom:** `for v in h.s` or `x in h.s` where `s` is an uninitialized `set<T>` struct field (or any other null set value) segfaults. `len()` on the same null set was already guarded (#138); `in` and `for` were not.
- **Root cause:** `emitSetInOp` and `emitForInSetStmt` in `std/emitter.skink` GEP'd and loaded `{data, count}` fields through the set pointer unconditionally — a null set hits address ~8 and dies.
- **Fix:** both emitters now emit `icmp eq %set.T* reg, null` first and branch to the shared end label — `in` reports false, `for` iterates zero times. (The `in` fix uses the result-alloca path already present; `endLabel` was hoisted above the field loads in both functions.)
- **Regression:** `std/sets_test.skink` `TestNullNativeSetOps` / `TestFromSetEmpty`.
- **Workaround (pre-fix):** always assign a non-empty `set{...}` literal to set fields, or guard with `len(s) > 0`.

## #141 — erased `i8*` element comparisons use `strcmp`/`Skink_str_hash` — FIXED 2026-10-21

- **Severity:** high — hard crash inside generic (template) code.
- **Symptom:** inside a generic function/type, `x in s` on `set<T>`, `a == b` on two erased values, or `m[k]`/`m[k]=v`/`delete(m,k)`/ `for k in m` on `map[K]V` crashes when the concrete element/key type is not a string — erased `i8*` values are `inttoptr`'d integers and `strcmp`/`Skink_str_hash` dereferences them.
- **Fix (sets):** `emitSetElemCompare` calls `reflect_equals(a, b, "")` for `i8*` elements — mapped pointers compare by string content, unmapped values by raw bits — so `in` and literal dedup work for erased int/bool/float/pointer elements. Real `set<string>` behavior is unchanged.
- **Fix (maps):** new `emitMapKeyHash`/`emitMapKeyCompare` route `i8*` keys through `reflect_hash`/`reflect_equals` with a type-name hint from `mapKeyReflectName` — `"string"` when `exprTypeLookup` proves the map's semantic key type is builtin string (same hash/compare semantics as `Skink_str_hash`/`strcmp`, no heuristic overhead), `""` for erased keys (mapped-memory heuristic). Threaded through `emitMapIndex`, `emitMapIndexOk`, `emitMapIndexAssignment`, `emitDeleteCall`, and map literals. `reflect_hash` is declared beside `reflect_equals` in the runtime preamble.
- **Fix (== / !=):** `emitInfixExpr`'s `i8*` equality path previously `strcmp`'d both operands (a literal-only `isIntegerLiteralExpr` escape existed, but `x == y` on two generic vars still crashed). Both operands now go through `reflect_equals` with a `"string"` hint only when both sides are provably builtin string — a mixed string/erased pair keeps the heuristic so `inttoptr` values are never dereferenced. Real string `==` semantics are preserved.
- **Regression:** `std/sets_test.skink` (set side); `std/compiler_types_test.skink` `TestGenericMapScalarKeys`, `TestGenericMapStringKeys`, `TestGenericErasedEquality` (map and ==/!= sides — all segfaulted before the fix).
- **Final resolution (2026-12-25):** the interim mapped-memory heuristic described above was removed in #183. The same call sites now supply checker-proven type names; unknown/non-string erased words use raw-bit equality and are never dereferenced.

## #142 — field access on an instantiated generic struct returns the erased type — FIXED 2026-10-21

- **Severity:** medium — wrong static type; runtime crash if the value is used as its concrete type.
- **Symptom:** `w := WrapA<int>{elems: []int{3,4}}` then `w.elems[0]` (field `elems: []T`) yielded an erased `i8*` element — `println(w.elems[0])` treated it as a string pointer and segfaulted (`strlen` on `inttoptr(3)`). Scalar `v: T` fields similarly read raw `inttoptr` boxes. By contrast, inside `fn f(w: WrapA<int>)`, `w.elems[0]` was correctly `int`.
- **Root cause:** not the checker — `checkFieldAccessExpr` already substitutes `T→int` via `genericArgs`, and the struct literal records them. The emitter's `exprFieldLLType`/`emitFieldAccessExpr` derived the field type solely from the single erased `StructLayout` slot (`[]T → i8**`, `T → i8*`), so `exprLLType(w.elems)` reported `i8**` and every downstream consumer (index loads, for-in, append, println) used the erased element type.
- **Fix:** when the receiver's semantic type is an instantiated generic (`receiverIsGenericInstance` — `genericArgs` non-empty on the named or pointed-to type), `exprFieldLLType` returns `llvmType` of the checker's substituted field type instead of the layout slot type, and `emitFieldAccessExpr` casts the loaded slot value to that type via the new `emitCastLL` (i8\* → concrete unboxes through `emitSetElemUnbox`, pointer → pointer bitcasts). Compound assignment (`w.v += 1`) unboxes before arithmetic and reboxes for the store. Indexing, `for-in`, `append`, `len`, and `delete` then see `[]int`/`int`/`map[int]V` automatically because they all derive element types through `exprLLType`.
- **Regression:** `std/compiler_types_test.skinkTestGenericStructFieldAccess`, `TestGenericStructFieldWrite`, `TestGenericStructStringFields`, `TestGenericStructNestedFields` — `w.elems[0]` on `GenWrap<int>` segfaulted before the fix.

## #143 — `set<T>` element storage is element-sized, so erased generic reads misalign — FIXED 2026-10-20

- **Severity:** high — silent data corruption inside generic code.
- **Symptom:** passing a concrete `set<int>` to a generic `s: set<T>` parameter produced garbage on `for v in s` / `x in s` — the erased reader walks the backing array as `i8*` (8-byte stride) while the literal stored raw `i32` elements (4-byte stride). `sets.FromSet[int]` returned a `Set` full of misaligned values and `Has`/`Contains` missed real members.
- **Root cause:** set backing arrays were `elemLL*` — element-sized — but `set<T>` parameters lower to `%set.i8Ptr*`, whose readers assume an `i8*` element stride. Unlike `[]T` and `map[K]V` (which the checker rejects for non-pointer-sized instantiation), `set<T>` params were not guarded, so the mismatch compiled silently.
- **Fix:** uniform boxing. `emitSetTypeDecl` now always declares `{ i8**, i32 }`; `emitSetLiteral` boxes every element via the new `emitSetElemBox` (`inttoptr` for integers, `bitcast`-through-`inttoptr` for floats, `bitcast` for pointers/strings/structs, RC-heap-copy for by-value composites); `emitSetInOp`, `emitForInSetStmt`, and the literal's dedup scan read `i8*` and unbox via `emitSetElemUnbox`. Concrete semantics are unchanged (int `in` still lowers to `icmp` after the unbox); generic `set<T>` now reads the same layout the literals write.
- **Regression:** `std/sets_test.skink` — all `TestNative*` cases plus `TestFromSet`/`TestFromSetEmpty` exercise a concrete `set<int>` across a generic `set<T>` boundary.
- **Residual (re-assessed 2026-12-25):** monomorphized generic containers no longer depend on the original erased `set<T>` representation, and release is table-guarded (`rc_table_find` in `rc_release_locked` returns early for pointers not in the live-allocation table), so ordinary `inttoptr`'d scalars are safe no-ops rather than wild frees. The related `reflect_equals`/`reflect_hash` memory-shape hazard called out here was eliminated in #183. Untagged `any` words still have no scalar/pointer tag: in the theoretical case that an integer-sized `any` payload numerically aliases a live RC allocation, releasing that `any` is indistinguishable from releasing the allocation. Eliminating that residual requires a tagged/boxed `any` representation and is separate from #183. By-value composite set elements remain unhandled (`icmp` cannot compare aggregates); the box path merely keeps storage correct.

## #144 — libc `size_t`/`ssize_t` externs declared as `int` — FIXED 2026-10-21

- **Severity:** High (latent memory corruption; flaky crash dependent on register allocation)
- **Symptom:** `std/web/server_live_test` segfaulted intermittently inside `__memmove_avx_unaligned_erms` called from `server.Server.readRequest`, with the copy length register holding e.g. `0x10000002f` — a valid 32-bit length (47) in the low dword and unrelated register residue (`1`) in the high dword.
- **Root cause:** `std/libc.skink` declared `memcpy`/`memset`/`strncpy` with `n: int` (i32) where C expects `size_t` (i64). LLVM passes the i32 argument in `edx` and is free to leave garbage in the upper 32 bits of `rdx`; the libc callee reads the full 64-bit `size_t` and copies gigabytes. Whether a given build leaves dirty upper bits depends on register-allocation choices, which is why identical sources produced both crashing and passing binaries.
- **Fix:** audited every extern taking C `size_t`/`ssize_t`/`off_t`/`socklen_t`-style parameters (and `size_t`/`ssize_t` returns) across `std/libc.skink`, `std/io.skink`, `std/os.skink`, `std/path.skink`, `std/crypto.skink`, `std/net.skink`, `std/i2c.skink`, and `std/mcp.skink`; all now use `int64`. Call-site arguments auto-coerce (`int` args are `sext`'d to `i64` at extern calls), so no call sites needed changes.
- **Diagnostic note:** the crash reproduced only via `skink -t`, which honors the ambient `SKINK_HOME` env var — it was building test binaries against a stale `~/.local/skink/std` install that still carried the old `int` declarations. Repo builds (`SKINK_HOME=<repo>`) always emitted the fixed `i64` calls.
- **Residual hazard:** any third-party/new extern declaration with `size_t`-family parameters declared `int` reintroduces the same silent corruption; there is no checker rule yet that warns on width-mismatched libc prototypes.

## #145 — `skink_is_mapped` page cache races under spawn routines — FIXED 2026-10-21

- **Severity:** Medium (wrong comparison results; theoretical misclassification crash)
- **Symptom:** none observed directly — found by inspection while diagnosing #144.
- **Root cause:** `std/runtime/reflect_rt.c` kept a process-wide 1-entry `{cached_page, cached_result}` cache. Concurrent spawn routines could observe `page == cached_page` written by another thread while reading their own stale `cached_result`, returning the wrong mapped/unmapped verdict for erased `i8*` values in `reflect_hash`/`reflect_equals`.
- **Fix:** cache moved to `__thread` storage — per-thread memoization, no locking.
- **Residual hazard — RESOLVED 2026-12-25:** the mapped-memory heuristic classified an erased value as "string" if its _start_ page was mapped. The heuristic and its probing/signal-handler machinery were removed entirely in #183; reflect equality and hashing are now type-directed.

## #146 — std/web has no trusted client-IP plumbing; `web_ctx.IP()` headers are forgeable — FIXED 2026-10-24

- **Severity:** Medium (security-sensitive API returning attacker-controlled data)
- **Symptom:** `modules/skink-web/web_ctx.skink`'s `IP()` reads `remote_addr` then `x-forwarded-for` from the request headers, but `std/web`'s server never injects either — both can arrive as ordinary client-supplied headers, so any consumer (rate limiter keys, IP allowlists, audit logs) can be spoofed.
- **Root cause:** `net.Connection` exposes no peer-address accessor (no `getpeername` wrapper), and `web/types.Request` has no field to carry it — the server layer has nothing trustworthy to hand the request.
- **Fix:** `net.Connection.PeerAddr()` wraps `getpeername`+`inet_ntoa` and returns `(ip, port)`; `types.Request` gained a `peer` field with `PeerAddr()`/`SetPeer()`; `server.readRequest` records `ip:port` from the socket on every accepted request; `web_ctx.IP` returns the socket peer when present, then `remote_addr`, then XFF. Priority: real peer > remote_addr > XFF.
- **Regression:** `modules/skink-web/mw_test.skink` `TestIpRemoteAddrWins` + `TestIpPeerFieldWins`; `net.PeerAddr` verified live (loopback dial/accept).

## #147 — `match` used as an identifier produces a confusing parser error — FIXED 2026-10-24

- **Severity:** Low (diagnostic quality)
- **Symptom:** `match := true` inside a block yields `expected { (got 'true' "true")` / `expected => (got 'for')` cascades — nothing tells the user `match` is a contextual keyword that can't be a variable name.
- **Root cause:** the parser treats `match` as starting a match-expression in statement position without checking the following token, so `match :=` is parsed as `match` on a bogus scrutinee.
- **Fix:** `parseStatement` now checks the token after `match` — when it is `:=`, `=`, `,`, `;`, `.`, or `[` (none of which can begin a match subject), the parser emits `cannot use 'match' as an identifier` at the keyword and drops it so follow-on errors stay local instead of cascading through match-arm parsing.
- **Regression:** `std/compilefail/cf_match_ident.skink` — `match := true` now yields the clear diagnostic.

## #148 — generic `hashmap`/`reflect_hash` string-key lookups are binary-layout-dependent — FIXED 2026-10-24

- **Severity:** High (nondeterministic wrong results, no crash)
- **Symptom:** `modules/skink-vox/internal/wordlist.skink` kept `hashmap.New<string,int>` lazily populated; `basic.Has("the")` returned `false` inside `internal_test` in the full-suite binary while returning `true` in an otherwise-identical binary missing only the `std/testing` import from `main` — and from a probe module it always returned `true`. Same sources, same call path, different link layout → different result.
- **Root cause (confirmed):** `skink_looks_like_string` in `std/runtime/reflect_rt.c` scanned only `skink_probe_span` bytes for a NUL terminator, and on POSIX `skink_probe_span` returns bytes-to-end-of-page — so a string literal whose bytes+NUL straddled a page boundary was classified as an int, hashed by pointer value, and looked up in the wrong bucket (`reflect.Equals` pointer-compared too). Every observation explained: caller-dependence (different literal addresses → different page offsets), binary-layout dependence (literal packing decides which literals straddle boundaries), determinism per binary, and why any unrelated change shifted the outcome.
- **Fix:** `skink_looks_like_string` now walks forward across page boundaries — each new page is re-verified mapped+readable (VULN-17 contract preserved) and scanned for the NUL, capped at 64 pages (~256KB) to bound probing of non-string pointers. The earlier `wordlist` workaround (builtin `map[string]bool`) is retained regardless.
- **Final resolution (2026-12-25):** #183 removed `skink_looks_like_string` and all memory-shape guessing. Generic containers recover the concrete key type through monomorphization (`reflect.HashOf`/`EqualsOf`), while native map/set emission passes an explicit string/non-string type hint, so layout-dependent classification is impossible.
- **Regression:** `std/reflect_test.skink` `TestPageBoundaryStringHash` — builds `"the\0"` at pageSize-3 via `posix_memalign` so the NUL lands on the next page; fails on the unfixed runtime (pointer-hash `177266685` vs content-hash `114801`) and passes after. Also verified against the original `internal_test` binary shape.

## #149 — string element access was not bounds-checked (OOB read/write) — FIXED 2026-10-26

- **Severity:** high — OOB read (info leak) and OOB write (heap corruption).
- **Symptom:** `s[i]` and `s[i] = c` on a string emitted no bounds check (only slices were checked); an out-of-range index read past the allocation or wrote into adjacent heap. The write path was a reachable heap overflow; the read path leaked adjacent bytes.
- **Root cause:** `emitIndexBoundsCheck` explicitly skipped strings ("Plain strings are also unchecked… a strlen per index would make per-char loops quadratic").
- **Fix:** strings are now checked in both the read and write paths. New runtime `Skink_str_len` reads the RC header size field at payload-8 (O(1) for RC strings — allocation is always len+1) and falls back to strlen for literals/foreign text. Reads are bounded by the allocation length (len+1, so the NUL terminator byte reads as 0); writes are bounded by the string length (len) so the terminator cannot be overwritten. Because the stdlib built byte buffers with indexed writes (`buf[len] = 0` terminators and data writes into not-yet-terminated buffers), new raw byte helpers `Skink_mem_write_byte`/`Skink_mem_byte` were added and ~60 stdlib/tool sites converted (str Builder/Concat/Substr/ToLower/ToUpper/Repeat, fs ReadAll/Stat/ReadDir, net Recv, path, strconv Itoa/Itoa64, fmt, compress, crypto HMAC padding, os Exec status, web server/static/tmpl/types, i2c/spi/base64/reader/buf/csv/encrypt/api/regex, LSP, scales).
- **Regression:** `std/compiler_safety_test.skink` (`TestStringReadOOBPanics`, `TestStringWriteOOBPanics`, `TestStringSliceOOBPanics`, `TestStringIndexInBounds`, `TestStringIndexLoopPerf`).

## #150 — integer division/remainder by zero, INT_MIN/-1, and out-of-range shift counts emitted LLVM UB — FIXED 2026-10-26

- **Severity:** high — sdiv/srem/shl UB: optimizer miscompiles, x86 idiv traps.
- **Symptom:** `x/0`, `x%0`, `INT_MIN/-1`, `INT_MIN%-1`, and shifts with count < 0 or ≥ bit width produced raw LLVM `sdiv`/`srem`/`shl`/`ashr`/`lshr` instructions with no guard.
- **Fix:** new emitters `emitIntDivRemGuard` (zero divisor → panic "integer divide by zero"; signed INT_MIN/-1 → panic "integer overflow") and `emitShiftCountGuard` (count < 0 or ≥ width → panic "shift count out of range") applied in `emitInfixExpr` and `computeCompoundOp`.
- **Regression:** `std/compiler_safety_test.skink` (`TestDivZeroPanics`, `TestRemZeroPanics`, `TestIntMinDivNegOnePanics`, `TestIntMinRemNegOnePanics`, `TestShiftTooFarPanics`, `TestShiftNegativePanics`, `TestArithStillWorks`).

## #151 — embedded NUL bytes in strings — FIXED 2026-10-26

- **Severity:** medium — silent truncation everywhere (Len is strlen): path/command confusion, invisible trailing bytes, `s[i]=c` writes into the invisible region.
- **Symptom:** `"a\0b"` (the `\0` escape) or `str.Builder.WriteByte(0)` produced strings whose allocation was longer than their strlen; every stdlib operation (Concat/Substr/fs.WriteAll/exec args/paths) truncated at the NUL.
- **Fix (policy: NUL bytes are rejected):** the lexer returns T_ILLEGAL for the `\0` escape (positioned parse error); a raw NUL byte in source is reported as T_ILLEGAL instead of silently ending the file; `str.Builder.WriteByte(0)` panics.
- **Regression:** `std/compilefail/cf_nul_string.skink`, `std/str_test.skink` `TestWriteByteNulPanics`.

## #152 — str.Substr/Concat int32 overflow near 2 GiB — FIXED 2026-10-26

- **Severity:** low — OOB read / negative allocation for >2 GiB strings.
- **Fix:** 64-bit math in `Substr` (clamp) and `Concat` (panic "size overflow"), mirroring `Repeat`/`Builder.ensure`.
- **Regression:** `str_test.skink` `TestSubstrHugeIndices`.

## #153 — misc runtime/stdlib hardening batch — FIXED 2026-10-26

- fs.ReadAll returned raw (kind-1) buffers that RC release never frees → leak in every long-running caller (LSP, scales); now RC (`Skink_mem_alloc`) so ordinary release reclaims them. Regression: `fs_test.skink` `TestReadAllRCReclaimed`.
- `Skink_slice_len`'s legacy fallback read payload-8 of untracked/kind-1 pointers (wild under-read); now only registered kind-0 blocks use it. 
- `Skink_mem_realloc` on a kind-0 block with a destructor dropped the dtor (element leak); the replacement now preserves it.
- `Skink_chan_send` silently dropped values on malloc failure; now panics "out of memory". `Skink_chan_select` timeout arithmetic overflowed int32; now int64.
- `Skink_os_exec_with_output` captured unbounded child output (OOM) and the child inherited the parent's fds; output is capped at 64 MiB, inherited fds are marked close-on-exec (Linux /proc/self/fd), the pipe read end is CLOEXEC.
- `Skink_fs_mktemp_fopen` (driver's `.ll` temp file) removes the close-and-reopen TOCTOU window; `Skink_fs_mktemp_in` (LSP check files) creates O_EXCL 0600 files in the source directory.
- `os.Getwd` returned NULL on failure (crash in strlen callers); now returns "".
- `regex_rt.c`/`fs_rt.c` guard zero/negative buffer sizes.
- `cov_rt.c` writes the coverage file with O_NOFOLLOW.
- `Skink_format_float` documented; `compress` 2 GiB `Skink_compress_bound` overflow and `Inflater.Decompress` INT_MAX outCap rejected (also in C wrappers: negative lengths/capacities rejected).
- web: `URLDecode`/`stripCRLF` now RC (per-request leaks fixed); `%00` decode rejected; `ResponseWriter.WriteBytes` guards negative n; duplicate Content-Length rejected (comp_error.md #155).
- `fmt`: width capped (panic "width too large"), malloc failures panic; `str.Builder` NUL guard (#151).
- reflect erased-value scan bounded to the registered block size (no walk past the allocation).

## #154 — compress 2 GiB integer overflow — FIXED 2026-10-26

- **Severity:** medium — `Skink_compress_bound(2 GiB)` wrapped negative → undersized/NULL destination → zlib wrote into it; `Inflater.Decompress(outCap=INT_MAX)` overflowed the calloc size → zlib wrote to NULL.
- **Fix:** `Skink_compress_bound` rejects srcLen > INT32_MAX/2; C wrappers reject negative lengths/capacities; std/compress checks bound ≤ 0 and calloc NULL; `Inflater.Decompress` caps outCap at 1 GiB.
- **Regression:** `compress_test.skink` `TestInflaterHugeOutCap`, `TestCompressBoundRejectsHuge`.

## #155 — duplicate Content-Length headers accepted (request smuggling) — FIXED 2026-10-26

- **Severity:** medium — a front-end proxy and this server could disagree on the body boundary.
- **Fix:** `parseRequestHead` flags a second Content-Length; `readRequest` returns 400.
- **Regression:** `web/web_test.skink` (parser-level coverage); `server_live_test` raw-socket dup-CL check.

## #156 — import path traversal / unconfined imports — FIXED 2026-10-26

- **Severity:** medium — `import "../secret"`, absolute paths, and `mod/…` subpaths with ".." made the compiler read arbitrary files (info disclosure via diagnostics).
- **Fix:** `isUnsafeImportPath` rejects ".."/"."/empty/absolute/backslash segments (leading "./" still allowed — the diamond fixture uses it); mod subpaths and manifest `entry` fields validated; the ancestor walk-up stops at the project boundary (skink.toml/skink.mod/.git) so an ancestor-directory attacker cannot shadow std/vendor; `isUnsafeVersion` rejects leading '-' and path metacharacters.
- **Regression:** `std/resolver_test.skink` (`TestImportTraversalRejected`, `TestValidRelativeImport`), `std/compilefail/cf_import_traversal.skink`.

## #157 — fmt width overflow — FIXED 2026-10-26

- **Severity:** low — `%99999999999999999d` wrapped int32 → negative/undersized padding allocation.
- **Fix:** width capped at 1 MiB (panic "fmt: width too large"); malloc failures panic.
- **Regression:** `fmt_test.skink` `TestWidthTooLargePanics`.

## #158 — scales: tar-slip and git option injection — FIXED 2026-10-26

- **Severity:** high — a malicious package archive with ".." members overwrote arbitrary user files (tar-slip); an unvalidated `@version` string reached `git clone --branch <version>` as an option (`-c core.sshCommand=…` → command execution).
- **Fix:** `modres.IsSafeVersion` (charset, no leading '-', no path metacharacters) enforced in `ParseSpec` and `FetchPackage`; tar members are listed and validated (`TarMemberUnsafe`) before extraction with `--no-same-owner --no-same-permissions`; git uses `--branch=<version>` + `--`.
- **Regression:** `scales_test.skink` `TestUnsafeVersionRejected`, `TestTarMemberUnsafe`.

## #159 — LSP message framing and temp-file security — FIXED 2026-10-26

- **Severity:** medium — a crafted Content-Length drove a giant malloc (server crash on OOM); header lines grew unbounded; the predictable `.skink_lsp_check_<n>.lspcheck` name plus `fopen("w")` followed a planted symlink (arbitrary file overwrite in shared dirs).
- **Fix:** Content-Length capped at 64 MiB, malloc failures handled, header lines capped at 8 KiB; check files created via `Skink_fs_mktemp_in` (O_EXCL 0600, unpredictable names).

## #160 — deferred-closure writes to captured locals do not propagate on panic unwinds — RESOLVED (not a bug)

- Initially logged while writing #149 tests as a suspected propagation failure in `defer fn() { saved = recover() }()`. Re-verified with a direct repro: a deferred closure writing a captured local during panic unwind propagates correctly (`saved` reads `"boom"` in a subsequent deferred fn, and the closure capture mechanism boxes the var by reference). The earlier observation was a test-scoping artifact — the capture was read by the *caller* after `invoke` returned, but the captured local is only visible within the deferring frame. No compiler defect.

## #161 — stdlib gaps found porting a real project (skink-nexus) — FIXED 2026-12-25

**Resolution addendum (2026-12-11):**
- **RSA-PSS — FIXED.** `RSACipher.SignPSS`/`VerifyPSS` added to `std/encrypt` using exactly the recipe documented below: `RSA_padding_add_PKCS1_PSS_mgf1` + raw trapdoor with RSA_NO_PADDING, SHA-256 as content and MGF hash, sLen=-2 (max-salt sign / auto-recover verify, matching Go's nil PSSOptions). Regressions: `TestRSASignVerifyPSS`/`TestRSAPSSWrongKey`/`TestRSAPSSNoPrivateKey` in encrypt_test.
- **YAML gaps — FIXED.** All four: `- key: val` array-of-maps items keep the inline first key (merged as the leading entry of the nested object); trailing ` # comments` strip correctly (quote- and mid-word-aware); quoted scalars unquote and never keyword-interpret (`"true"` stays a string, single-quote `''` escape, minimal double-quote escapes); flow lists `[a, b]` parse as arrays with quote-aware comma splitting. Regressions: `TestArrayOfMapsInlineKey`/`TestYamlCommentStripping`/`TestYamlQuotedScalars`/`TestYamlFlowList` in yaml_test.
- **API naming — FIXED.** `str.HasPrefix` (alias of StartsWith) and `fs.WriteFile` (alias of WriteAll) added for port ergonomics. Regressions: `TestHasPrefixAlias`/`TestWriteFileAlias`.
- **web test surface — FIXED.** `types.NewRequestBytes` accepts an explicit body length so binary (NUL-containing) bodies can be constructed in unit tests; `NewRequest` keeps its strlen-derived behavior for text. Regression: `TestNewRequestBytesBinaryBody`.
- **Integer literals, time, JSON precision, testing aborts** — already fixed in the 2026-12-05 remediation (#162, time split, json precision, RunProtected).
- **Binary data — FIXED 2026-12-25:** #184 adds `std/binary` plus explicit-length file and stream APIs (`ReadAllBytes`/`WriteAllBytes`/`AppendAllBytes` and Reader/Writer variants). Strings remain NUL-terminated text carriers by language design; binary data now has a supported `[]uint8` path rather than relying on raw helper workarounds.

Original entry (for the porting context and the binary-data guidance, still accurate):


Not compiler bugs — missing stdlib surface and sharp edges hit while porting
the Go Nexus pub/sub server to Skink (`~/Projects/test/skink-nexus`). All
worked around in-project; candidates for future stdlib additions.

**std/encrypt — no RSA-PSS.** `RSACipher.Sign`/`Verify` is
PKCS1-v1_5/SHA-256 only; Go used `rsa.SignPSS`/`VerifyPSS`. Workaround: call
libcrypto directly via externs — `RSA_padding_add_PKCS1_PSS_mgf1` +
`RSA_private_encrypt(RSA_NO_PADDING)` to sign, `RSA_public_decrypt` +
`RSA_verify_PKCS1_PSS_mgf1` to verify (sLen=-2 = max-salt sign / auto verify,
matching Go's nil PSSOptions). Would fit naturally in std/encrypt as
`SignPSS`/`VerifyPSS` or a padding-mode parameter.

**std/yaml — gaps for real-world config files.** `Unmarshal` handles nested
maps and block sequences, but:
- `- key: val` array-of-maps items lose the inline first key
  (`parseArrayLines` strips `- ` then only parses the *following*
  deeper-indented lines — `itemStr` is discarded).
- `#` comments are not stripped (full-line `#` survives as content since it
  has no colon it is silently skipped, but trailing `  # note` corrupts the
  scalar).
- Quoted scalars keep their quotes: `cert: "/a.pem"` yields `"/a.pem"`.
- Flow lists `[a, b]` parse as a literal string, not an array.
- Workaround: a ~60-line `normalizeYAML` preprocessor in the project that
  rewrites `- key:` into a bare `-` + deeper-indented map, expands `[a,b]`
  into block items, unquotes scalars, strips comments — then `Unmarshal`.

**Binary data vs string ops.** `str.Len`/`str.Substr`/`s[i]` are NUL-based —
binary buffers (RSA ciphertext, AES-GCM, WS frames) silently truncate, and
`buf[i]` on `libc.malloc`'d memory bounds-checks against `strlen` and panics
on embedded NULs. Mitigation: `Skink_mem_byte`/`Skink_mem_write_byte` raw
helpers + explicit-length APIs everywhere. A real `[]byte`/`bytes` module or
length-carrying string ops would remove a whole class of port bugs.

**Integer literal width.** Literals >2^31 (e.g. `1000000000000000` for
nanosecond timestamps) silently overflow `int` at compile time — wrong
magnitude branches, no diagnostic. Also `int64 * int` demotes to i32
(`v * 10` in an int64 accumulator truncates; must write `v * int64(10)`).

**std/time wall clock.** `time.NowUnixNano()` is CLOCK_MONOTONIC (seconds
since boot), not epoch — auth/timestamp code needs
`clock_gettime(CLOCK_REALTIME)` or `time.Now().Unix()`.

**std/json precision.** `FromNumber`/`GetInt` round-trip through float64 —
int64 nanosecond timestamps serialize as `-.------`. Workaround: emit large
ints as raw digit strings and parse digits out of the raw JSON.

**std/web test surface.** `types.NewRequest` computes
`bodyLen = str.Len(body)` — binary bodies cannot be constructed in unit
tests; only the live server path populates `BodyBytes`/`BodyLen` correctly.

**std/testing.** `testing.Assert*` failures do not abort the test — a failed
assert that yields nil still dereferences it later and segfaults; tests must
guard manually.

**API naming.** `str.HasPrefix` does not exist (use `s[0] == 35` /
`str.IndexOf == 0`); `fs.WriteFile` does not exist (it's `io.WriteFile` /
`fs.WriteAll`).

## #161a — stdlib gaps: time/JSON/testing — FIXED 2026-12-05

The #161 items are resolved, closing the documented workarounds:

- **`time.NowUnixNano` monotonic vs epoch:** split into `time.NowUnixNano()` (now genuinely CLOCK_REALTIME epoch nanoseconds) and `time.MonotonicNano()` (CLOCK_MONOTONIC, correct for elapsed measurement). All in-repo elapsed-time callers (benchmark, context deadlines, select tests, tensor seeding, web session expiry) migrated to `MonotonicNano`. Regression: `std/time_test.skink` `TestNowUnixNano` (epoch-magnitude bound) / `TestMonotonicNano` (strictly increasing across sleep).
- **`std/json` precision:** numbers preserve exact source lexemes (`Value.numRaw`); integer lexemes marshal verbatim at any magnitude; `AsInt64`/`AsInt64Ok`/`FromInt64`/`IsInt`/`GetInt64`/`RawNumber` added (minInt64-exact negative-accumulation parse/format, saturation beyond int64); float formatting is shortest-round-trip verified by reparse (1-17 significant digits); NaN/±Inf emit `null`. Struct int fields marshal/unmarshal exactly beyond 2^53. Same treatment ported to yaml (`.nan`/`.inf` forms) and xml (xs:double forms, `xmlFloatToString`). Regressions: `TestInt64Precision`/`TestInt64Boundaries`/`TestFloatRoundTrip`/`TestStructInt64Field` in json/yaml/xml tests.
- **`strconv` minInt64:** `Itoa64` extracted digits from the negated value — `0 - minInt64` overflows back negative, producing empty output; `ParseInt64` accumulated positively, rejecting the valid minInt64 literal. Both rewritten with negative/unsigned accumulation (two's-complement-exact). Regression: `TestInt64MinMaxRoundTrip`.
- **`testing` assert-abort:** `testing.FailNow` previously `_exit(1)`ed the whole test binary (prod_fixes.md #17). It now panics, and generated harnesses (run_tests.sh + skink_test.sh) invoke every test through `testing.RunProtected`, which recovers the panic, records the failure, and CONTINUES THE SUITE — unexpected panics in any test likewise convert to per-test failures instead of killing the runner. Regression: harness probe suites; the protection was verified end-to-end (panic in one test, subsequent tests still execute).

## #162 — integer literal overflow + mixed-width truncation — FIXED 2026-12-05

- **Severity:** high — silent miscompilation class: literals silently wrapped, mixed-width arithmetic silently truncated.
- **Literal checking:** the checker's literal parsing was rewritten around uint64 accumulation with pre-multiplication overflow detection, covering decimal/hex/binary/octal/underscore-separated forms, parenthesized and unary-signed literals, and const aliases (depth-limited). Range checks now apply to ALL widths including 64-bit signed/unsigned (the width-64 exemption is gone), and are enforced in annotated declarations, inferred declarations (`x := lit` infers 32-bit int), module-level variables, constants, returns, call arguments, conversions, and infix operands against the other operand's width. Overflow produces `constant overflows <type>` compile errors. Compilefail regressions: `cf_intlit_{inferred_dec,inferred_var,i64,u64_neg,bin_oct,underscore,paren,infix_i32,global,const}.skink`.
- **Mixed-width arithmetic:** `checkArith`/`checkPower`/`checkBitwise` returned the LEFT operand type unconditionally — `int16(30000) + int32(10000)` truncated to int16 (-25536). They now return the wider integer type (equal-width mixed signedness chooses unsigned, matching the emitter's unsigned opcode selection, C-style). The emitter correspondingly prefers the checker's recorded type for integer infix results (structural inference cannot see widening when the narrower operand is leftmost) and unifies operand widths to the widest of operands/result rather than only promoting on an i64 result; `**` power coerces operands to the widest type before emission and `@llvm.pow.f64` is robustly declared. Positive regressions in `std/compiler_narrow_int_test.skink` (binary/octal boundaries, underscores, int64 max, mixed-width widening).

## #163 — `any`/`nil`/`error` type-safety holes — FIXED 2026-12-05

- **Severity:** high — type-system soundness holes permitting silent memory-unsafe behavior.
- **any-narrowing removed:** implicit `any` → integer/float conversion and `map[any]V` → `map[K]V` / `[]any` → `[]T` narrowing are gone — `any` is a top type: in yes, out never implicitly. Compilefail: `cf_any_to_int/float/slice_narrowing/map_narrowing`.
- **Empty-literal rule (sound replacement):** zero-element composite literals are typeless — `return [], err`, `var xs []int = []`, and `takes([])` remain legal because an empty literal carries no element that could witness the mismatch. Implemented as expression-aware `emptyLitCompatible`/`assignableExpr` wired into return statements, annotated declarations, assignments, and call arguments. Regression: `TestEmptyLiteralAssignability`.
- **Nil assignability:** nil now reaches every genuinely nilable type — pointers, slices, sets, tensors, channels, maps, functions, interfaces, `any`, and real error values — via centralized `isNilableType`. TK_TEMPLATE is deliberately excluded (documented). Compilefail: `cf_nil_int/struct/message_int/message_nonerror`.
- **Error interface tightened:** assigning to the builtin `error` type requires a genuinely error-like source — a struct with BOTH a `message: string` field AND an `Error()` method returning string (one pointer level unwrapped), closing the vacuous zero-method interface check that accepted arbitrary structs. Non-nil `error == error` comparisons are rejected (compare with nil) — they previously lowered to invalid struct comparison. Compilefail: `cf_error_struct_assign`, `cf_error_eq`. Canonical patterns (`errors.New`, `err == nil`, `?` propagation) verified unchanged. Emitter: storing nil into a by-value error aggregate emits `zeroinitializer`, not the invalid `store %struct.* null`. Regressions: `TestNilComparisonsExtended`/`TestNilAssignmentNilable`/`TestErrorInterfaceNilAndAssign`.

## #164 — escaped-variable reference leak + final match-arm guards — FIXED 2026-12-05

- **Escape leak:** `emitAddressOf` unconditionally marked `&x` locals borrowed, suppressing the variable's scope-exit release — but for struct-pointer variables `&n` returns the RC object itself and every consumer retains its own reference, so the object permanently leaked (rc≥1 forever, externally-rooted against the cycle collector, `delete` unable to reclaim). Borrowed marking is now skipped for struct-pointer variables. Regressions: `TestEscapedVarReferenceReleased[NoDelete]` (live-object delta 0), `TestEscapedVarWriteThrough`.
- **Match guards:** `emitMatchExpr` emitted the final arm unconditionally — a guarded final arm (wildcard or variant) executed even when its guard was false. Only UNGUARDED wildcard arms skip checks now; all other arms evaluate pattern test and guard, falling through the match when nothing matches. Regressions: `TestMatchLast{Wildcard,Variant}Guard{False,True}`.

## #165 — runtime concurrency remediation — FIXED 2026-12-05

- **Silent spawn failure:** `Skink_spawn` now panics on allocation/thread-creation failure instead of leaving futures permanently unresolved.
- **Select busy-poll:** the 100µs polling loop is replaced by a global condition variable + sequence counter; readiness changes publish wakeups after send/receive/close/receiver registration (outside channel locks — no lock-order inversion). Timeouts use absolute CLOCK_REALTIME deadlines with the documented -1/0/>0 semantics; nil-channel cases never fire, nil close panics, nil send/receive block forever. Regression: `std/select_block_test.skink` (blocking accuracy, close wakeups, rendezvous, nil cases).
- **ARC cycle collection + weak references:** `Skink_rc_collect_cycles` implements mark/sweep over the conserved object graph (Tarjan-based detection shared with the reporter; roots = vertices with external references plus legacy slice-view backings; weakrefs contribute no edges), with the quiescent-point thread-safety contract and conservative-scanning caveats documented in `std/runtime/rc_rt.c`. `std/mem` exposes `CollectCycles`/`WeakMake`/`WeakGet` — weak references zero atomically with target destruction inside the registry critical section. Regression: `std/rc_cycle_test.skink` (14 tests — simple/self cycles, partial rooting, channel-hidden objects, weak upgrade live/dead).

## #166 — parser strictness + driver/runtime hygiene — FIXED 2026-12-05

- Malformed ruleset/rule/service syntax is now diagnosed instead of silently skipped: missing names, missing `when`, non-integer priorities, invalid actions, non-rule/non-function body tokens all produce errors with recovery. Compilefail: `cf_ruleset_{junk,noname}`, `cf_rule_{missing_when,bad_priority,bad_action}`, `cf_service_{junk,noname}`; positive service syntax coverage in `std/rules_test.skink`.
- The driver normalizes `SKINK_HOME` path separators for Windows; runtime linking uses canonical `std/runtime` only; the dead pure-stub `mqtt_rt.c` shim is removed (MQTT is now pure Skink over `std/net`).

## #167 — array-literal newline fusion in the parser — FIXED 2026-12-05

- **Severity:** high — silent miscompilation: statements vanish from the program.
- **Symptom:** `xs := []` at end of line, followed by a statement beginning with an identifier (e.g. `testing.AssertTrue(...)`), compiled to invalid LLVM IR (`base element of getelementptr must be sized`); the following statement disappeared from the program entirely.
- **Root cause:** the `[]Type`/`[]Type{...}` type lookahead in `parsePrimary` skipped ALL trivia including newlines. Since newlines are otherwise insignificant in Skink, `xs := []` newline `foo.Bar()` produced the same token stream as the bare typed empty array `xs := []foo.Bar` — the next statement's leading expression was swallowed as the array's element type, carrying a bogus `arrayType` naming a non-type symbol, which the emitter lowered to a never-declared `%struct.foo_Bar`.
- **Fix:** `peekPastTriviaIsTypeStart` treats a newline or semicolon before the would-be type token as a hard boundary — the bracket pair is then a plain empty array literal and the type-looking token belongs to the next statement. Same-line typed forms (`[]int`, `[]string{...}`, multi-line element lists) are unaffected because no newline intervenes before the type token.
- **Regression:** `TestEmptyLiteralNewlineBoundary` / `TestTypedEmptyArraySyntax` in `std/compiler_semantics_test.skink`.

## #168 — shift/bitwise results not narrowed to checker width — FIXED 2026-12-05

- **Severity:** high — invalid LLVM IR (compile failure) on narrow-int shift/bitwise expressions.
- **Symptom:** `int(int16(100) >> 2)` failed in clang with `'%r13' defined with type 'i32' but expected 'i16'` (`sext i16 %r13 to i32` applied to an i32 register).
- **Root cause:** the mixed-width widening work unified infix operands to the widest of operand/result widths — for shifts the count operand is typically an i32 literal, so `int16 >> i32` unified to an i32 operation. Arithmetic ops (`+ - * / %`) truncate the wide result back to the checker's result width via `emitNarrowIntResult`, but the bitwise (`& | ^`) and shift (`<< >>`) paths returned the wide register raw. Downstream consumers, trusting the checker's narrower type, then emitted width-mismatched sext/trunc — invalid IR.
- **Fix:** bitwise and shift results are wrapped in `emitNarrowIntResult` exactly like arithmetic. Operating wide and truncating matches C integer-promotion semantics (the shift-count guard limit is the wide width's, as in C).
- **Regression:** `std/compiler_narrow_int_test.skink` (`int16(100) >> 2`, `uint8(128) >> 1`) — compile-failures before the fix, green after; full `compiler_semantics_test` suite (which embedded the same pattern) restored to green.

## #169 — passByRef struct receivers in spawn thunks leak retained fields — FIXED 2026-12-13

- **Severity:** low — bounded leak in a narrow pattern: `spawn` of a method value whose receiver is a pass-by-value struct with reference-counted fields.
- **Root cause:** spawn thunk synthesis retained every heap-typed field while packing a pass-by-value struct receiver, but the thunk epilogue skipped teardown for passByRef composite arguments. Scalar heap arguments were released correctly; struct fields needed the same type-driven recursive walk used by ordinary struct scope teardown.
- **Fix:** `std/emitter.skink` now emits a text-stream equivalent of `emitReleaseStructHeapFields` for spawn thunks. `spawnStructHeapFieldReleaseIR` walks heap-typed fields recursively (using nested destructor trampolines where present) and `spawnReleaseHeapValueIR` releases each field after bitcasting non-`i8*` values for `Skink_rc_release`. `emitSpawnStmt` invokes the walk for passByRef composite arguments before releasing the argument pack.
- **Regression:** `std/compiler_spawn_receiver_test.skink` (`TestSpawnValueReceiverReleasesFields`, `TestSpawnNestedValueReceiverReleasesFields`) compares spawned value receivers against no-spawn controls using `Skink_rc_live_objects`; both tests fail on the old emitter with one or more surplus live objects and pass after the fix.

## #170 — time.Duration float accessors truncate to integer units — FIXED 2026-12-05

- **Severity:** medium — silent precision loss in a core API.
- **Symptom:** `time.FromMinutes(90).Hours()` returned `1.0` instead of `1.5`; any sub-unit fraction was destroyed in `Seconds()`/`Minutes()`/`Hours()`.
- **Root cause:** the accessors computed integer division FIRST — `float(int(self.nanoseconds / Second))` — truncating to whole units before converting to float.
- **Fix:** convert to float first, then divide: `float(self.nanoseconds) / float(Second)`.
- **Regression:** `std/time_test.skink` `TestDurationConversions`/`TestDurationTruncation` — found by the 2026-12-05 coverage-expansion test campaign.

## #171 — math.NormalCDF approximation drops its own correction term — FIXED 2026-12-05

- **Severity:** medium — statistically wrong results (>1% error at one sigma: returned 0.8314 for the exact 0.8413).
- **Root cause:** the tanh-based erf approximation implemented only `tanh(2/sqrt(pi) * z)`, dropping the `(1 + 0.044715 z^2)` correction term its own comment described — and even the full approximation is crude.
- **Fix:** use libm's exact `erf` (C99), consistent with the module's existing extern pattern for the other transcendental functions.
- **Regression:** `std/math_test.skink` `TestNormalCDF` (exact one-sigma landmarks) — found by the same coverage-expansion campaign.

## #173 — beyond-i32 integer literals in match patterns never match — FIXED 2026-12-05

**Symptom**: `match x { 3000000000 => ... }` with `x int64 = 3000000000` fell
through to the wildcard — the arm never fired even for the exact value.
**Root cause**: `parseIntLiteralValue` accumulates into an i32 `int`, so
literals beyond the i32 range wrap in the parser. Most literal consumers
were already fixed to re-parse the preserved literal text (`strVal`) at
exact width in the emitter, but match *patterns* (`pat.intVal` /
`pat.rangeLow`/`pat.rangeHigh`) had no such path — the checker correctly
validated the literal against the int64 subject type, yet the emitter
compared against the i32-wrapped constant. A genuinely silent
miscompilation: correct-looking code with wrong runtime behavior and no
diagnostic anywhere.
**Fix**: the parser now preserves the literal text in the pattern
(`pat.strVal` for single ints, new `rangeLowText`/`rangeHighText` fields
for ranges), and the emitter re-parses through `intLitToI64String` when the
text is present — LLVM integer constant text is arbitrary precision, so the
icmp operand type supplies the width. Small-valued patterns are unaffected.
**Regression**: `compiler_fixes_test.skink` `TestMatchI64LiteralPatterns` —
exact and range int64 patterns, boundary-inclusive ends, off-by-one
fallthrough, negative check that the i32-wrapped value must NOT match, and
an i32-subject control. The audit was prompted by the 2026-12-05 review
addendum noting that no declaration path flowing through the parser's
intVal had been verified.

## #172 — testing.Errorf output not newline-terminated; harnesses emit no per-test results — FIXED 2026-12-05

- **Severity:** low-medium — illegible output and broken IDE test attribution.
- **Symptom:** assertion failure lines concatenated onto a single output line (`...should failFAIL: AssertFalse failed...`); editor integrations parsing test output could not attribute per-test results because the harness never printed any.
- **Root cause:** `testing.Errorf` used `print` (no newline) instead of a newline-terminated write, and the generated harness mains only tracked a boolean — emitting nothing per test.
- **Fix:** `Errorf` uses `println`; both harness generators (`run_tests.sh`, `skink_test.sh`) now print `PASS <TestName>` / `FAIL <TestName>` per test function — the documented per-test reporting contract (see docs/testing.md). Assertion-level `FAIL: <message>` output remains diagnostic-only so intentional-failure negative tests (testing_test) are not misattributed.
- **Verification:** IDE parser simulation against real harness output — 29/29 testing_test functions correctly pass, and a probe with a genuine failure attributes `FAIL` to exactly the failing test while subsequent tests still run.

## #174 — missing qualified export can fall back to a same-named export from another module and emit invalid IR — FIXED 2026-12-11

- **Severity:** high — invalid LLVM IR / clang failure instead of a compile-time diagnostic.
- **Status:** FIXED 2026-12-11. Root cause was exactly as suspected, in two layers: the module-qualified call/field-access paths in `std/checker.skink` used loose `resolve()` — which itself strips a dotted name to its last segment and retries the bare name on a miss — and then explicitly retried the bare field name a second time. Both paths now use exact `resolveWithKey()` resolution with no bare fallback: a qualified name either resolves within that module or is a missing-export diagnostic, never a cross-module hijack.
- **Verification:** plain fixture reproduction (no scales cache needed) — two sibling modules, `alpha` exporting `MajorVersion`, `beta` not — `beta.MajorVersion()` now fails at compile time with `module "beta" has no exported symbol "MajorVersion"` at the exact call position; positive control `alpha.MajorVersion()` and `beta.BetaMajor()` resolve and run correctly.
- **Regression:** compilefail fixture `std/compilefail/cf_qualified_export_fallback.skink` (multi-module, helpers in `std/compilefail/q174helper/` — subdirectories are skipped by the snippet harness) plus the controls above.
- **Enum-variant follow-up:** exact resolution exposed that enum variants were only registered under their bare names. `helper.Variant` is an intended explicit qualification, not a fallback case, so the checker now registers both the bare spelling (for compatibility) and the exact module-qualified spelling. This applies both to payload-free enum constants and to tagged-union constructors/payload-less values; the tagged-union emitter verifies the owning module before using the globally unique bare variant key. Regression: `std/compiler_fixes_test.skink` `TestCrossModuleSimpleEnumVariant` and `TestCrossModuleTaggedUnionVariant` with `std/enumfix_helper.skink`. Qualified match patterns such as `helper.Some(x) =>` remain a separate pre-existing parser/checker limitation and were not part of this regression.
- **Original reproduction context** (kept for reference): recorded 2026-12-11 while integration-testing `modules/skink-gnome` package imports.
- **Symptom:** when both a root package module and one of its submodules are imported, a qualified call to a missing export can be misresolved if the unqualified function name exists in the other module. Example:

  ```skink
  module main

  import "mod/markoxley/skink-gnome"
  import "mod/markoxley/skink-gnome/adwaita"

  fn main() -> int {
      println(adwaita.MajorVersion())
      return 0
  }
  ```

  `gnome.MajorVersion()` exists, but `adwaita.MajorVersion()` does not. The expected result is `module "adwaita" has no exported symbol "MajorVersion"`. Instead, compilation reached clang and failed with:

  ```text
  error: global variable reference must have pointer type
    call void @MajorVersion(i32 @adwaita)
  ```

- **Control case:** a genuinely unknown name produces the correct diagnostic. Replacing the call with `adwaita.NoSuchFunction()` yields `module "adwaita" has no exported symbol "NoSuchFunction"` before codegen. This strongly suggests a qualified-name resolution fallback specific to names present in another imported module, not a general missing-export hole.
- **Suspected root cause:** module-qualified lookup in the checker or emitter strips the qualifier and falls back to a bare global (`MajorVersion` from `gnome`) after the exact `adwaita.MajorVersion` lookup misses. The emitter then treats the module constant/global `@adwaita` as a callable/argument pair and emits invalid IR. This needs source analysis before trusting the details; the exact resolution path was not audited when the reproducer was recorded.
- **Reproduction context:** discovered with a temporary scales-cache package layout because the reproducer imported both `mod/markoxley/skink-gnome` and `mod/markoxley/skink-gnome/adwaita`. It is worth first checking whether plain neighboring imports reproduce the same behavior with two small fixture modules: one exporting `MajorVersion`, one not exporting it, both imported by `main`.
- **Required regression test when fixed:** a compile-fail fixture importing two modules where `a.MajorVersion()` exists and `b.MajorVersion()` does not; `b.MajorVersion()` must produce the missing-export diagnostic and must never reach emitter/clang. Include a positive control that `a.MajorVersion()` still resolves normally.

## #175 — global `[]struct` slice literal emits invalid IR (undefined element alloca) — FIXED 2026-12-18

- **Severity:** medium — compilation fails in clang; workaround exists.
- **Symptom:** a package-level slice literal whose elements are struct literals produces IR where the per-element store destination is never defined:

  ```skink
  module main

  struct rec {
      V: int
      Name: string
  }

  var table = []rec{
      rec{V: 1, Name: "one"},
      rec{V: 2, Name: "two"},
  }

  fn main() {
      println(len(table))
  }
  ```

  emits:

  ```text
  error: use of undefined value '%r17'
    store %struct.rec %r16, %struct.rec* %r17
  ```

  Global `[]string` literals (e.g. `var keys = []string{"a","b"}`) work; only struct elements fail.
- **Root cause (unaudited):** the global-initializer emission path for composite literals appears to allocate the element destination registers in a scope that is not emitted for struct literals — the value `%r16` is materialized but the alloca `%r17` is missing. Likely the same slice-literal path function-local code emits correctly, so this is specific to `var` initializers.
- **Workaround:** declare `var table []rec` and populate it lazily inside a function with `append` — function-scope struct literals emit correctly.
- **Found via:** `var retentionSettings = []retentionSetting{...}` in the Keyhole Skink port (`cmd/keyhole_web/routes/admin/admin.skink`); moved to lazy init as the workaround. Repro above confirmed 2026-12-18 on the installed toolchain.
- **Required regression test when fixed:** a `std/` fixture with a global `[]struct` literal (2+ elements, mixed field types) that compiles, runs, and reads back element fields.

- **Fix applied (2026-12-18):** `_skink_global_init` now buffers its body and hoists entry-block allocas ahead of it — the same discipline every other function emission follows. Previously `emitAlloca` wrote to `allocaBuffer`, which the hand-emitted init function never flushed, so struct-element copies stored to registers that were never defined. Regression: `std/compiler_fixes_test.skink` `TestGlobalStructSliceLiteral` (2-element mixed-field global struct slice read back at runtime).

## #176 — `map[string]map[string]T` with struct `T` emits invalid IR map type name — FIXED 2026-12-18

- **Severity:** medium — clang rejects the emitted IR; no diagnostic from the checker.
- **Symptom:** any operation that loads a nested map value whose element type is a struct produces a malformed LLVM type spelling:

  ```skink
  module main

  struct provider {
      Name: string
  }

  var cache = make(map[string]map[string]provider)

  fn main() {
      inner := make(map[string]provider)
      inner["a"] = provider{Name: "a"}
      cache["t"] = inner
      println(len(cache))
  }
  ```

  emits:

  ```text
  error: expected comma after load's type
    %r179 = load %map_i8*__struct_provider**, %map_i8*__struct_provider*** %r178
  ```

  The nested map's LLVM type name `map_i8*__struct_provider*` contains `*` characters, so embedding it as an element type yields the unparseable `%map_i8*__struct_provider**`.
- **Suspected root cause:** map type-name generation (`namedLLType`/map-struct naming in `std/emitter.skink`) reuses the inner map's mangled type name verbatim when composing the outer map's struct type; pointer stars in the inner name are not escaped/peeled before the outer `*` is appended, producing `map_...**` in `load`/`store` positions.
- **Workaround:** none clean — restructure to `map[string]*map` handle or a wrapper struct containing the inner map.
- **Found via:** `var providerCache = make(map[string]map[string]IdentityProvider)` in the Keyhole port (`internal/providers/providers.skink`) triggered this during integration builds; minimal repro above still fails on the installed toolchain as of 2026-12-18.
- **Required regression test when fixed:** a `std/` fixture that builds, inserts, and looks up entries in `map[string]map[string]S` for a struct `S`, plus a `map[int]map[string]int` control.

- **Fix applied (2026-12-18):** `desanitizeLLTypeName` now decodes only the TRAILING `Ptr` for `map_`-prefixed names (same rule struct/set names already used). Nested map type names are compositional — inner `Ptr` tokens belong to the inner encoding — and replace-all corrupted them into the unparseable `map_i8*__struct_provider*`. Regression: `std/compiler_fixes_test.skink` `TestNestedMapStructValues` + `TestNestedMapIntControl`.

## #177 — `std/web` response headers are single-valued; multiple `Set-Cookie` cannot be sent — FIXED 2026-12-18

- **Severity:** medium — real HTTP semantics gap; responses that must set several cookies (login flows commonly emit 3–4) cannot express it.
- **Symptom:** `types.ResponseWriter` stores headers in `map[string]string`, so a second `Header("Set-Cookie", ...)` overwrites the first; only the last cookie reaches the wire.
- **Workaround used in the Keyhole port:** `webutil.SetCookieMulti` writes successive cookies under capitalization variants (`Set-Cookie`, `SET-COOKIE`, `Set-cookie`, `set-cookie`) — HTTP field names are case-insensitive, so clients see distinct map keys as separate headers. Verified on the wire (all four headers emitted) but fragile: it breaks the moment a response needs more distinct header lines than capitalization permutations, and any header normalization in a future proxy would collapse them.
- **Proper fix direction:** store headers as `map[string][]string` (or an ordered pair list) in `ResponseWriter` and emit one header line per value in `server`'s response serialization.
- **Also affects:** `Vary`, `Warning`, `WWW-Authenticate`, `Link`, and any spec-defined multi-value response header.

- **Fix applied (2026-12-18):** `ResponseWriter` now carries an ordered `headerKeys`/`headerVals` pair list — one entry per header LINE. `Header()` keeps set semantics (replaces existing lines for the key); new `AddHeader()` appends additional lines. Serialization emits every line in registration order; `ctx.SetCookie`/`ClearCookie` use `AddHeader`, so login flows can set several cookies. The capitalization-permutation workaround is no longer needed. Regression: `std/web/server_test.skink` `TestMultiValueSetCookieSerialization` + `TestHeaderSetSemanticsReplaceMulti`.

## #178 — `time.Format` silently echoes unrecognized (Go-style) layouts — FIXED 2026-12-18

- **Severity:** low-medium — silent wrong output, no diagnostic.
- **Symptom:** `time.Format` implements the `yyyy-MM-dd HH:mm:ss` token family. Porting Go code that passes reference-time layouts — `.Format("2006-01-02T15:04:05Z")` — compiles and returns the layout text verbatim (`"2006-01-02T15:04:05Z"` as the formatted result) instead of a timestamp.
- **Found via:** `samlTime`/`samlIssueInstant` in the Keyhole port produced `validUntil="2006-01-02T15:04:05Z"` in SAML metadata.
- **Fix direction (optional):** detect the Go reference-time signature tokens (`2006`, `Jan`, `MST`, `15:04`) in `formatDateTime` and either translate them to the native tokens or panic with a clear message — silent pass-through is the worst of both.

- **Fix applied (2026-12-18):** `formatDateTime` panics with a clear message when the layout contains `2006` — the Go reference year never appears in native alphabetic layouts, so this is unambiguous. Loud failure beats silent timestamp garbage in security tokens. Regression: `std/time_test.skink` `TestFormatGoLayoutPanics` + `TestFormatNativeUnaffected`.

## #179 — `app.UseWeb` middleware does not run for unmatched requests — FIXED 2026-12-18

- **Severity:** low — observability gap only.
- **Symptom:** route middleware registered via `app.UseWeb` wraps matched route adapters after routing; a request that hits no route returns the router's own 404 without passing through the middleware chain — so a request-logging middleware installed this way never sees 404s.
- **Found via:** the Keyhole port logs every request (`request` log entries) like the Go service; unmatched requests currently produce no log entry.
- **Fix direction:** run `UseWeb` wrappers around the router's not-found fallback as well, or expose a not-found-handler hook that participates in the middleware chain.

- **Fix applied (2026-12-18):** the router gained a `SetNotFound` hook and unmatched requests now run through the standard middleware chain; the app layer auto-installs a ctx-aware not-found adapter on first route registration, composed through `webMws` at request time exactly like matched routes. Logging middleware observes 404s; auth middleware cannot be bypassed by guessing unregistered paths. Regression: `std/web/app_test.skink` `TestUseWebMiddlewareSees404`.

## #180 — `std/web/static.FileServer` cannot serve embedded `int:` assets — FIXED 2026-12-18

- **Severity:** low — forces re-implementing static file serving for embedded-asset binaries.
- **Symptom:** `static.FileServer` resolves paths on the real filesystem only; `fs`-embedded assets under `int:` cannot be served through it, so embedded deployments must hand-roll a handler (the Keyhole port does, including gzip and MIME tables).
- **Fix direction:** let `FileServer` accept `int:` roots (fs.Stat/ReadAll already understand the scheme) or expose a second constructor for embedded trees.

- **Fix applied (2026-12-18):** `FileServer` accepts `int:`-prefixed roots and serves them from the binary's embedded table (fs.Open/Stat already understand the scheme). Realpath containment is skipped for embedded roots — the table has no symlinks and the lexical `..` rejection is total — while `index.html` fallback, MIME detection and traversal refusal behave identically. Regression: `std/web/static_test.skink` `TestFileServerEmbeddedRoot`/`Missing`/`Traversal` with the `std/web/static_testdata` fixture.

## #181 — `${...}` placeholder literals collide with `{expr}` string interpolation — FIXED 2026-12-18

- **Severity:** low — confusing diagnostic, easy workaround.
- **Symptom:** `lit := "${user.name}"` fails with `undefined variable: user` — the `{expr}` interpolation scanner treats `{user.name}` as an embedded expression; there is no escape sequence for a literal `}`-terminated brace expression, and no `$$`/`{{` escape convention documented.
- **Workaround:** build such literals by concatenation (`"${" + "user.name}"`) — used in the Keyhole port for SAML `${...}` placeholder resolution.
- **Fix direction:** document the collision in the string-interpolation docs, or add a recognized escape (`\${` / `{{`) that emits a literal brace run.

- **Fix applied (2026-12-18):** `\{` and `\}` are now brace escapes: the interpolation splitter collapses them to bare braces and never treats them as expression openers, so `"$\{user.name}"` yields `${user.name}`. Strings containing the escapes always route through the splitter so collapsing is uniform.
- **Limitation resolved (2026-12-25):** the initial escape implementation could not express a genuine backslash followed by interpolation because it scanned the already-decoded literal. #185 preserves the raw source spelling and applies backslash-parity decoding, so `"\\{name}"` means backslash + interpolation while `"\\\{name}"` means backslash + a literal brace.

## #182 — `[link]` manifest discovery bound can hide the project root `skink.toml` — FIXED 2026-12-18

- **Severity:** medium — missing link flags surface as confusing `undefined reference` linker failures, not a diagnostic.
- **Symptom:** compiling an entry file nested two or more directories below the project root silently drops the root manifest's `[link]` section. In the Keyhole project (`skink.toml` declares `libs = ["crypt"]`), `skink -o bin/keyhole cmd/keyhole/main.skink` links `libcrypt.so.2` correctly, but `skink -o m internal/models/x.skink` (and the `__skink_test_main` files `skink -t` generates beside `internal/models/models_test.skink`) fails at link time with `undefined reference to 'crypt'`.
- **Root cause:** `ArgsForDecls` in `std/linkspec.skink` computes `entryBound := dirName(entryDir)` and `findManifest` returns "" the moment the upward walk *reaches* `boundDir`. For entry `internal/models/x.skink` the bound is `internal`, so a decl under `internal/models/` walks `internal/models` → `internal` → stop, never reaching `.`. For entry `cmd/keyhole/main.skink` the bound is `cmd`; decls under `internal/**` happen to walk `internal/...` → `.` without ever equalling `cmd`, which is why the main build finds the root manifest "by accident" while nested entries do not.
- **The bound intent** ("walk no further than the parent of the entry directory") assumes the entry file sits one level under the root. Any deeper entry layout — nested `internal/` entries, or test mains generated beside `internal/<pkg>/<pkg>_test.skink` — puts the bound inside the project tree and hides the root manifest.
- **Workaround used in Keyhole:** place `*_test.skink` files in a top-level `tests/` directory. The imported `internal/*` decls' own upward walks reach `./skink.toml` without crossing the `tests` bound, so `-lcrypt` applies regardless of test-file depth.
- **Fix direction:** bound the walk at the parent of the *deepest* decl directory (or the filesystem root) rather than `dirName(entryDir)`, or make `findManifest` check `IsFile(d + "/skink.toml")` before the bound comparison — the check already runs first, so a manifest *at* the bound is honoured; the gap is only that the bound may be a strict descendant of the real project root.
- **Required regression test when fixed:** a fixture `proj/skink.toml` with `[link] libs=["m"]` (or any lib), entry at `proj/a/b/c_test.skink`-style depth importing a module under `proj/internal/`, asserting `-l` reaches the clang argv — e.g. link an extern declared in the module against the lib and run it.
- **Fix applied (2026-12-18):** `ArgsForDecls` now discovers the project root first — the nearest `skink.toml` walking up from the entry directory, matching standard build-tool discovery — and uses it as the inclusive walk bound for in-project decls. Nested entries (`internal/models/x_test` depth) find the root manifest exactly like the top-level build. Regression: `std/linkspec_test.skink` `TestArgsForDeclsNestedEntry` + `TestArgsForDeclsShallowEntryUnchanged`.

## #183 — reflect hash/equality inferred string-ness by probing memory — FIXED 2026-12-25

- **Severity:** high — latent crash and silently wrong generic-container behavior. This was the residual hazard left by #143/#145/#148 after their narrower fixes.
- **Symptom:** `reflect.Hash`/`reflect.Equals` with an unknown or erased type name guessed whether the erased `i8*` word was a string by testing whether its numeric value named mapped/readable memory and scanning for a NUL. An integer key whose bit pattern equaled a live address could be misclassified as a string, compare equal to a different integer aliasing bytes with the same text, or read memory it never owned. The behavior also remained binary-layout-dependent in principle.
- **Root cause:** the runtime had no trustworthy dynamic type tag for the erased word, so `skink_looks_like_string` used memory shape as a proxy for type. No memory probe can make that proxy semantically correct: type is not a property of whether an address happens to be mapped.
- **Fix:** removed the memory-shape heuristic and the POSIX/Windows probing machinery from `std/runtime/reflect_rt.c` entirely. `reflect_hash`/`reflect_equals` now dereference only when the explicit type name is `string`; every other type uses raw erased-word hashing/equality and is never probed. New monomorphization-aware helpers `reflect.HashOf<T>` and `reflect.EqualsOf<T>` recover the concrete type inside generic code, and `std/hashmap`/`std/sets` use them. The emitter passes an explicit `"string"` hint for native map keys, set elements, and `==`/`!=` operands only when the checker proves the concrete semantic type is builtin string; otherwise raw-word comparison is intentional. Native string set literals again deduplicate distinct allocations by content without reintroducing guesses for scalar values.
- **Semantics note:** an untagged `any` with an unknown type name is raw-word identity, not dynamic string content equality. That is deliberate: guessing was the hazard. Monomorphized containers and checker-proven string operations still retain content equality because they supply the concrete type.
- **Regression:** `std/reflect_test.skink` `TestErasedWordsAreNeverStringProbed`, `TestHashOfEqualsOfConcreteStrings`, `TestConcreteScalarKeyIsNotStringProbed`; `std/hashmap_test.skink` string/scalar key suites; `std/sets_test.skink` `TestNativeStringSetContentEquality`; `std/compiler_types_test.skink` `TestGenericMapScalarKeys`, `TestGenericMapStringKeys`, `TestGenericErasedEquality`.

## #184 — binary buffers had no supported explicit-length stdlib path — FIXED 2026-12-25

- **Severity:** medium — real protocol/crypto/file code silently truncated or corrupted binary data unless every caller hand-rolled raw-memory helpers. This was the remaining actionable part of #161.
- **Symptom:** strings are NUL-terminated text carriers and `\0` is rejected in source strings (#151). `str.Len`, substring/index operations, text file reads, and writer helpers therefore cannot represent or preserve embedded NUL bytes. Porting binary formats (RSA ciphertext, AEAD output, WebSocket frames) required direct `Skink_mem_byte`/`Skink_mem_write_byte` use and manual length plumbing.
- **Fix:** added `std/binary`, a `[]uint8` byte-slice module with explicit-length operations: `FromString`, `FromRaw`, `RawString`, `WriteRaw`, `Clone`, `Concat`, `Copy`, `Equal`, `Compare`, `IndexByte`, `LastIndexByte`, `ContainsByte`, `Index`, `Fill`, and `Zero`. `RawString` is documented as a raw carrier for explicit-length C/file APIs, not as a semantic text string. `std/fs` now reads files in binary mode with an authoritative byte count and exposes `ReadAllBytes`/`ReadFileBytes`, `WriteAllBytes`/`WriteFileBytes`, and `AppendAllBytes`; `std/io`, `std/reader`, and `std/writer` expose matching `ReadAllBytes`/`WriteAllBytes` and file conveniences. Embedded `int:` assets use the same explicit count path.
- **Boundary:** Skink strings remain text-only by design. The fix is not length-carrying strings; it is a supported binary type and I/O surface. Callers must keep binary data in `[]uint8` and must not infer binary lengths with `len(rawCarrier)` or other string operations.
- **Regression:** `std/binary_test.skink` (raw round-trip across embedded NUL/high bytes, foreign memory, copy/compare/search/fill); `std/fs_test.skink` `TestReadWriteAllBytes`/`TestAppendAllBytes`; `std/io_test.skink` `TestStreamReadWriteAllBytes`/`TestFileBytesConvenience`.

## #185 — interpolation backslash parity was erased before brace scanning — FIXED 2026-12-25

- **Severity:** medium — the #181 escape feature made two logically distinct source sequences collapse to the same decoded bytes.
- **Symptom:** after the initial #181 fix, `"\\{name}"` could not mean “one backslash followed by interpolation”: lexer escape decoding reduced `\\` to `\` before the interpolation splitter ran, making it indistinguishable from the literal-brace escape `\{`. The documented workaround was concatenation.
- **Root cause:** interpolation scanning used only the lexer's decoded string literal. Backslash parity — whether the brace was preceded by an odd escape run or an even number of completed backslash escapes — is present in the source spelling but absent after decoding.
- **Fix:** string tokens now retain `rawLiteral` (the exact unescaped interior spelling) and whether they were backtick raw strings. Interpolation scanning and splitting use that spelling, decoding escapes in a single pass. An even backslash run before `{` produces output backslashes and leaves the brace available as an interpolation opener; an odd run makes the final `\{` a literal-brace escape. Thus `"\\{name}"` evaluates as backslash + `{name}` interpolation, while `"\\\{name}"` evaluates as a backslash followed by literal `{name}`. Invalid interpolation-looking text falls back through the same decoder so output matches normal string escape semantics. Raw backtick strings never decode backslashes.
- **Regression:** `std/interp_test.skink` `TestEscapedBackslashBeforeInterpolation`, `TestEscapedBackslashBeforeLiteralBrace`, and `TestRawStringBackslashDoesNotEscapeBrace`, alongside the existing `TestEscapedBraceLiteral`/`TestEscapedCloseBrace` coverage.

## #186 — concrete non-pointer values crossing the `any` ABI emitted invalid LLVM IR — FIXED 2026-12-25

- **Severity:** medium — compile failure for supported concrete scalar or composite types in generic reflective containers.
- **Symptom:** `reflect.HashOf<float>(1.5)`, `reflect.EqualsOf<float>(...)`, or `hashmap.New[float, V]` produced LLVM IR where a `double` register was passed directly as the extern/reflect `i8*` parameter, and clang rejected the module with `defined with type 'double' but expected 'ptr'`. A struct instantiation likewise passed a `%struct.*` value where `i8*` was required.
- **Root cause:** `coerceArgToParamType` packed integer and boolean scalars into the pointer-sized `any` word with `inttoptr` but had no floating-point or by-value-composite case. Monomorphization makes the `reflect.HashOf<T>` instantiation concrete, so the mismatch became visible as soon as `T=float` or a struct type was used.
- **Fix:** concrete-to-`i8*` coercion now delegates to the same erased-word boxing used for set elements. Integers/bools use `inttoptr`; `double`/`float` bitcast to their equally-sized integer representation first, preserving exact scalar bits; by-value composites are copied into RC-managed memory with their heap fields retained and a type-specific destructor, so the boxed representation remains valid after the frame. Such box allocations are registered as expression temporaries so direct calls do not leak one box per invocation. No scalar bit pattern is treated as a memory pointer.
- **Regression:** `std/reflect_test.skink` `TestHashOfEqualsOfConcreteStrings` float assertions, `TestHashOfEqualsOfCompositeABICompiles`, and `TestCompositeAnyBoxIsReleased`; `std/hashmap_test.skink` `TestFloatKeys`.

## #187 — `len()` of a module-global nested slice element miscompiles in length-argument position — FIXED 2026-12-26

- **Severity:** high — silent wrong behavior; compiles cleanly and runs without any diagnostic while producing incorrect values.
- **Symptom:** `len(suiteFuncs[0])` where `suiteFuncs` is a module-global `[][]string` evaluates to the OUTER slice's length (1) instead of the element's length (4) when used as a `make([]string, ...)` length argument. The same expression through a local intermediate (`x := suiteFuncs[0]; len(x)`) is correct.
- **Minimal repro** (prints `1`, correct is `4`):

```skink
module main

var suiteFuncs [][]string

fn main() -> int {
    suiteFuncs = make([][]string, 1)
    suiteFuncs[0] = []string{"T1", "T2", "T3", "T4"}
    inner := make([]string, len(suiteFuncs[0]))
    println(len(inner))
    return 0
}
```

- **Notes:** the IDE's AGENTS.md records the miscompile appearing in several positions (make length arguments, loop bounds) while direct reads and via-local reads are correct, suggesting the index expression's element load is dropped or mistyped specifically in nested-expression emission. The make-length case reproduced on the 2026-12-26 pre-fix toolchain; repro preserved at `/tmp/comprepro/repro_nestedlen.skink` and in the Skink Studio task notes.
- **Workaround (no longer needed):** bind the element to a local first (`x := g[0]; len(x)`), as the IDE's testpanel does.
- **Found via:** Skink Studio testpanel — test rows past index `len(tests)-1` were unreachable until the workaround landed; re-verified from the IDE session while auditing compiler workarounds.
- **Root cause:** `checkMakeExpr` returned the constructed type without checking `makeSize` at all. Consequently nested expressions in a make length/capacity were absent from the checker's `exprTypes` table. When the emitter lowered `suiteFuncs[0]` in that position it could not recover the module global's `[][]string` semantic type, did not treat the outer value as a fat-slice header, skipped the bounds check, and indexed the header pointer as if it were the element backing store. The value passed to `len()` was therefore derived from the outer slice header rather than the element slice. Other positions already had their expressions checked, which is why direct reads and loop bounds did not reproduce in the 2026-12-26 verification.
- **Fix:** `checkMakeExpr` now fully checks every size/capacity expression and requires an integer type. Checking the expression both diagnoses invalid sizes and records the nested index target types needed by the emitter; the emitted indexing path then unwraps the outer slice header with `Skink_slice_data` before loading the element.
- **Regression:** `std/compiler_collections_test.skink` `TestNestedGlobalSliceLenInMake` (failed with `expected 4, got 1` before the fix); `std/compilefail/cf_make_size_type.skink` covers rejection of a floating-point make size.


## #188 — string byte indexing emits per-access `strlen`-class work: O(n²) loops, ~450x slower than C -O0 — FIXED 2026-12-26

- **Severity:** high performance defect — any byte-wise text processing (parsers, scanners, formatters) is two to three orders of magnitude slower than native expectations. Skink is meant to be Rust-comparable; for these loop shapes it currently is not.
- **Symptom:** a loop of the shape `for i := 0; i < len(s); i = i + 1 { if s[i] == 84 { ... } }` over a 40362-byte string, iterated 100 times, takes **2614-2679 ms** in the compiled binary. The identical algorithm in C is 6 ms at `-O0` and 1 ms at `-O2` — a 435x/2600x gap, far beyond optimization-level differences and consistent with per-access O(n) work (e.g. `strlen` inside the index path), making the loop O(n²). The same loop over an `[]int` slice takes 231 ms — 10x faster than string indexing but still ~38x slower than C -O0, indicating a second, smaller codegen-quality gap (bounds checks and/or absent LLVM optimization pipeline in the driver). The compiled binary contains 128 `strlen` call sites.
- **Minimal repro** (`/tmp/bench.skink`, `/tmp/bench.c` preserved; compile with the plain driver invocation `skink -c bench.skink -o bench`):

```skink
module main

import "std/io"
import "std/strconv"
import "std/time"
import "std/fs"

pub fn main() -> int {
    content, _ := fs.ReadAll("input.txt")   // ~40 KB
    hits := 0
    start := time.NowUnixNano()
    for iter := 0; iter < 100; iter = iter + 1 {
        for i := 0; i < len(content); i = i + 1 {
            if content[i] == 84 {
                hits = hits + 1
            }
        }
    }
    io.PrintLine(strconv.Itoa64((time.NowUnixNano() - start) / 1000000))
    return 0
}
```

- **Measured (2026-12-26, x86-64 Fedora, quiet machine):** string-index loop 2614-2679 ms; int-slice loop 231 ms; C -O0 6 ms; C -O2 1 ms.
- **Notes:** `len()` re-evaluation per iteration cannot explain the string/slice gap (both forms re-evaluate `len`). The string index path plausibly recomputes the logical length (strlen) or otherwise re-validates per access; if strings are strlen-based, caching the length once per index expression or tracking logical length in the string header would restore O(1) indexing. The residual slice gap suggests the emitted bounds-check/load arithmetic is not being optimized at all — worth checking whether the driver pipes the generated IR through any LLVM pass pipeline before clang assembly.
- **Found via:** Skink Studio TODO-panel freeze — a project-wide byte-oriented scan measured 14.7 s for ~5 MB of text, freezing the GTK main thread into GNOME's force-quit dialog. Reproduced standalone outside GTK.
- **Workaround (while affected):** none practical in pure Skink for byte-heavy scans; run such work on spawned worker threads (as the IDE now does) so the UI stays responsive, or restructure algorithms to avoid per-byte indexing (e.g. `str.IndexOf`-driven scanning where the stdlib implementation is cheaper).

- **Root cause:** two independent defects compounded. First, both the loop-condition `len(s)` and the bounds check for `s[i]` emitted `strlen`-class calls on every iteration; because `strlen` is O(n), a byte loop over a length-n string became O(n²). `str.Len` also delegated to `libc.strlen`, so stdlib/compiler loops using it had the same complexity. Second, slice indexing delegated the whole success/failure decision to an opaque runtime call, `Skink_bounds_check`, and slice header accessors had no memory/termination attributes, so LLVM could not hoist slice bounds even in read-only scans or vectorize those scans.
- **Fix — logical string length:** `RCEntry` now carries `str_len` for kind-0 string allocations. `Skink_str_len` looks up the logical length in O(1), `Skink_str_set_len` records exact lengths for over-allocated file/interoperability buffers, and hash-table rehash/remove operations preserve the value. Reallocating a capacity-backed buffer preserves logical length across growth and clamps/reterminates it when the allocation shrinks; abstractions that append after growth republish their new exact length. Emitted string literals are registered at startup through an `llvm.global_ctors` initializer (`Skink_strlit_register`) because literals have no RC header; raw byte stores may alter their bytes but not their logical length. `std/str.Len` uses the runtime length shim rather than `libc.strlen`.
- **Fix — over-allocated buffers:** file readers, resolver/compiler path buffers, filtered web URL/header decoding, connection-buffer capacity growth, and chunked web bodies now publish exact logical/indexable lengths or copy fixed-size C output buffers down to exact strings. `str.Builder` explicitly maintains its logical length across writes/reset/growth, including lazily allocated zero-value builders. `BuilderValue` keeps zero-copy aliasing semantics — spare capacity cannot become visible text, and non-reallocating writes are visible through the alias; reallocating growth necessarily replaces the backing allocation, so the alias is ephemeral. The new `BuilderTake`/`Builder.Take` transfers the builder's current buffer and leaves the builder reset for callers who want move semantics.
- **Fix — loop codegen:** string and slice length/data runtime functions are declared with precise memory, `nounwind`, and `willreturn` attributes. Index bounds checks are emitted inline as comparisons branching to a cold `Skink_bounds_fail` (`noreturn` via `Skink_panic`) instead of calling the opaque per-element `Skink_bounds_check` wrapper. The older runtime entry points remain for slice-routine and internal uses. The truthful annotation is `readonly`, not `readnone`: foreign NUL-terminated text can still depend on memory, so raw byte stores and `Skink_str_set_len` remain optimization barriers, while read-only scans hoist/vectorize normally.
- **Measured after fix (same machine/input):** the original string benchmark prints **0 ms** (integer-millisecond timing; previously 2614-2679 ms) with the correct hit count 8900. The canonical int-slice scan also prints **0 ms** with the correct hit count 8900 (previously about 154-231 ms). Both use the ordinary compiler driver path (`-march=native -O2`). `len` remains re-evaluated across append mutation, covered by regression tests.
- **Regression:** `std/compiler_regress_test.skink` `TestStringByteLoopLenCodegen` inspects emitted IR for the absence of loop-local `strlen`, use of `Skink_str_len`, correct length attributes, inline bounds failure, and `Skink_string_length` in `str.Len`; `TestSliceLoopCodegen` verifies slice accessor attributes and inline failure branches; `TestSliceAppendLenReevaluated` guards mutation correctness. `std/str_test.skink` covers builder logical lengths, aliasing/take, zero-value builders and mutable-literal length stability; `std/web/web_test.skink` covers percent-decoded logical length, existing live web tests cover chunked capacity buffers, and `std/libc_test.skink` verifies foreign NUL-terminated text is re-read after mutation (the correctness boundary that rules out `readnone`). `tests/runtime_alloc_test.c` verifies realloc growth/shrink logical-length preservation and termination.

## Verification notes — two older IDE-documented bugs now FIXED (2026-12-26)

- "Function values returning strings miscompile (invalid inttoptr from an already-pointer result)" — NO LONGER REPRODUCES: both direct `var f fn() -> string = give; f()` and pass-as-argument `runit(give)` compile and print correct results. The IDE's `fn()`-plus-setter workarounds in dbquery/dbpanel can be reverted whenever convenient.
- "fn values returning bool miscompile (i1 result stored as i32)" — NO LONGER REPRODUCES in the same two shapes. Repros preserved at `/tmp/comprepro/repro_string*.skink`, `repro_bool*.skink`.

## #189 — triage: NaN sort ordering, embedded-NUL string keys, JSON control-byte escaping — DOCUMENTED 2026-12-28

Three pre-existing edge semantics surfaced by the December hardening audit, documented here as known behavior rather than fixed in the hardening pass:

- **NaN in float sorts.** The sort comparators treat NaN as equal to everything (`!(a < b) && !(a > b)`), so NaN elements do not order deterministically against other values. This matches neither IEEE totalOrder nor a documented "NaNs first/last" policy. Changing the ordering is a visible semantic change to existing sorted output; a future pass should pick and document a policy, then implement it in `std/runtime/sort_rt.c` and the generic sort paths.
- **Embedded NUL bytes in string keys and equality.** String comparison for map keys and sorting uses `strcmp`-class logic in places, which stops at the first NUL byte, so strings differing only after an embedded NUL can compare equal (the same applies to reflect hash/equality for map keys). Skink strings otherwise carry logical lengths and preserve embedded NULs (concat/split/join/replace handle them correctly), so this is an inconsistency in the comparison layer rather than the storage layer. A full fix requires length-aware comparison in the map/sort paths with careful attention to the short-key fast paths; it is a deliberate semantics decision because it affects key identity for existing programs.
- **JSON escaping of control bytes.** The JSON marshaler escapes the named control characters but emits other raw control bytes (U+0000–U+001F) unescaped, which strict JSON parsers reject. This behavior is pre-existing and was deliberately mirrored by the optimized encoder for byte-for-byte compatibility. Fixing it means emitting `\u00XX` escapes, which changes output bytes for affected payloads; flagged for a future standards-compliance decision.

Related unaudited edges noted during the same pass: the reflect `EqualsOf<string>` fast path is selected purely lexically (a local variable named `reflect` can hijack it) and keys only on the type name `"string"`, so named string types fall through to pointer-identity equality — both semantic edge cases to resolve with the reflect fast path's design rather than piecemeal.

## #190 — nil string keys crashed strcmp in map key comparison and split key identity — FIXED 2026-12-28

- **Symptom:** a zero-initialized string struct field used as a native string-keyed map key crashed inside `strcmp` — the key-compare path called libc's `strcmp` on raw key pointers with no null guard.
- **Root cause:** two cooperating defects. (1) `emitMapKeyCompare` in `std/emitter.skink` emitted a bare `strcmp` call for content comparison after pointer inequality was established — a nil key is a null pointer, and `strcmp` dereferences it. (2) `Skink_str_hash` in `std/runtime/reflect_rt.c` returned 0 for null while empty strings hashed through the FNV finalizer, so even with a crash guard nil and empty keys could never share a bucket — key identity would split depending on representation, contradicting the language's `nil == ""` equality semantics.
- **Fix:** the hash treats null exactly as the empty string (zero extra cost — the branch already existed), and the compare emits a rare side path for null operands: exactly one side can be null there (both-null is pointer-equal upstream), so the keys are equal iff the non-null side's first byte is the NUL terminator. The hot non-null path keeps a single `strcmp`.
- **Regression:** `std/compiler_collections_test.skink` `TestMapNilKeyEmptyEquivalence` — nil lookup finds empty-key entries, nil insertion updates them, non-empty keys stay independent.
