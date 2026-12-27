// Copyright 2026 Mark Oxley. All rights reserved.
//
// Project: Skink — A self-hosted, statically-typed programming language
//          targeting LLVM IR, designed for systems programming with
//          modern ergonomics and a Go-inspired syntax.
//
// File:    std/runtime/panic_rt.c
// Purpose: Runtime support for the Skink panic() builtin.
// Author:  Mark Oxley
// Created: 2026
//
// SPDX-License-Identifier: MIT
//
// See the LICENSE file in the repository root for the full license text.

// Runtime support for the Skink panic() builtin.
// Uses setjmp/longjmp for recoverable panic handling. A panic handler
// can be installed via Skink_panic_push_handler; if a panic occurs while
// a handler is active, control transfers to the handler instead of
// terminating the process. If no handler is installed, the process exits.

#include "skink_compat.h"
#include <setjmp.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef __linux__
#include <unistd.h>
#endif

// PANIC_POOL_INITIAL is the initial capacity (in slots) of the growable
// panic-handler pool. The pool is a thread-local heap array of real
// jmp_buf objects, so the emitter no longer stack-allocates a fixed-size
// buffer for setjmp — the old [264 x i8] alloca overflowed the stack on
// platforms where sizeof(jmp_buf) > 264 (Linux arm64: 312) — VULN-06.
// Because the pool grows on demand there is no depth cap: the old fixed
// MAX_PANIC_DEPTH=64 let push fail while return-path pop still ran,
// desynchronizing panic_depth and longjmp'ing into a dead frame — VULN-07.
#define PANIC_POOL_INITIAL 64

// panic_jmps stores the setjmp/longjmp recovery points for nested panic handlers.
// All panic state is thread-local (__thread): a panic in a spawned thread
// (e.g. a web connection handler) must unwind within that thread — a
// longjmp into a jmp_buf installed by another thread would be undefined
// behavior, and a shared depth/pending counter would corrupt under
// concurrent push/pop (comp_error.md #46).
// realloc may move the array, but slots are always referenced by index
// (panic_jmps[depth-1]) so relocation is safe.
static __thread jmp_buf *panic_jmps = NULL;
// panic_jmps_cap is the allocated capacity of panic_jmps in slots.
static __thread int panic_jmps_cap = 0;
// panic_depth tracks the current number of active panic recovery handlers.
static __thread int panic_depth = 0;
// panic_msg_storage holds the message from the most recent panic.
static __thread char *panic_msg_storage = NULL;
// panic_pending is non-zero while a panic is being unwound.
static __thread int panic_pending = 0;

// Skink_panic_acquire reserves a panic-handler slot and returns a pointer
// to its real jmp_buf storage. The caller passes this pointer to setjmp
// and then calls Skink_panic_commit on the normal-entry path. Returns
// NULL only on allocation failure; the pool grows without bound so depth
// overflow is impossible.
void *Skink_panic_acquire(void) {
  if (panic_depth >= panic_jmps_cap) {
    int new_cap = panic_jmps_cap ? panic_jmps_cap * 2 : PANIC_POOL_INITIAL;
    jmp_buf *p = (jmp_buf *)realloc(panic_jmps, (size_t)new_cap * sizeof(jmp_buf));
    if (!p) {
      return NULL;
    }
    panic_jmps = p;
    panic_jmps_cap = new_cap;
  }
  return (void *)(panic_jmps + panic_depth);
}

// Skink_panic_commit activates the slot reserved by Skink_panic_acquire
// after setjmp has returned 0. On the longjmp path panic_depth was
// already decremented by Skink_panic, so commit must only run on the
// normal-entry edge.
void Skink_panic_commit(void) { panic_depth++; }

// Skink_panic_push_handler installs a recovery point. Returns 1 if a
// handler is now active, 0 on allocation failure.
// Compatibility shim: stage-0 binaries emit a 264-byte stack alloca +
// setjmp + push_handler sequence for defer frames. sizeof(jmp_buf) is 200
// on x86_64 glibc, so the memcpy stays within that alloca; new-emitter
// output uses acquire/commit and never calls this.
int Skink_panic_push_handler(void *jmp_buf_ptr) {
  void *slot = Skink_panic_acquire();
  if (!slot) {
    return 0;
  }
  memcpy(slot, jmp_buf_ptr, sizeof(jmp_buf));
  panic_depth++;
  return 1;
}

// Skink_panic_thread_cleanup frees this thread's panic-handler pool and
// stored message. Thread trampolines call it just before returning so
// detached workers (web connection handlers, spawn/async threads,
// ruleset loops) do not leak the ~64-slot jmp_buf pool — LeakSanitizer
// flagged 12800 bytes lost per thread exit.
void Skink_panic_thread_cleanup(void) {
  free(panic_jmps);
  panic_jmps = NULL;
  panic_jmps_cap = 0;
  panic_depth = 0;
  panic_msg_storage = NULL;
  panic_pending = 0;
}

// Skink_panic_pop_handler removes the topmost recovery point.
void Skink_panic_pop_handler() {
  if (panic_depth > 0) {
    panic_depth--;
  }
}

// Skink_panic_get_msg returns the message from the most recent panic.
char *Skink_panic_get_msg() { return panic_msg_storage; }

// Skink_panic_pending returns nonzero while a panic is unwinding.
int Skink_panic_pending(void) { return panic_pending; }

// Skink_panic_recover implements recover(): called inside a deferred
// function while a panic is unwinding, it consumes the pending panic and
// returns its message. Outside a panic it returns an empty string.
char *Skink_panic_recover(void) {
  if (!panic_pending) {
    return (char *)"";
  }
  panic_pending = 0;
  char *m = panic_msg_storage;
  panic_msg_storage = NULL;
  return m ? m : (char *)"";
}

// Skink_panic_reraise continues an unrecovered panic to the next handler
// without re-printing the message. If no handler remains, the process exits.
void Skink_panic_reraise(void) {
  if (panic_depth > 0) {
    panic_depth--;
    longjmp(panic_jmps[panic_depth], 1);
  }
  if (panic_msg_storage) {
    fprintf(stderr, "panic: %s\n", panic_msg_storage);
  } else {
    fprintf(stderr, "panic\n");
  }
  _exit(1);
}

// Skink_panic triggers a panic with the given message, transferring control to the nearest handler or exiting.
void Skink_panic(char *msg);

// Skink_bounds_check verifies 0 <= lo <= hi <= len and panics otherwise.
// Used by slice expressions so out-of-bounds slicing fails cleanly
// instead of producing negative allocations or reading past the end.
void Skink_bounds_check(int lo, int hi, int len) {
  if (lo < 0 || hi < lo || hi > len) {
    Skink_panic((char *)"slice bounds out of range");
  }
}

// Skink_bounds_fail is the cold out-of-line failure half of an inlined
// bounds check. Keeping only the comparisons and the not-taken branch in
// generated code lets LLVM reason about loop induction bounds (and avoids a
// full runtime call on every in-bounds element access), while preserving the
// exact panic behavior for invalid indexes (comp_error.md #188).
void Skink_bounds_fail(void) {
  Skink_panic((char *)"slice bounds out of range");
}

// Skink_panic triggers a panic with the given message, transferring control to the nearest handler or exiting.
void Skink_panic(char *msg) {
  panic_pending = 1;
  // If a recovery handler is installed, longjmp to it. The message is
  // stored for recover() and printed only if the panic goes unhandled.
  if (panic_depth > 0) {
    panic_depth--;
    panic_msg_storage = msg;
    longjmp(panic_jmps[panic_depth], 1);
  }
  if (msg) {
    fprintf(stderr, "panic: %s\n", msg);
  } else {
    fprintf(stderr, "panic\n");
  }
  // No handler: exit with error code instead of abort() to avoid
  // generating core dumps and to allow cleanup via atexit handlers.
  _exit(1);
}

// Returned Skink strings must be RC-managed so the caller's release frees
// them — a plain malloc leaks under RC ownership (comp_error.md #104).
extern void *Skink_rc_alloc(int64_t payload_size);
// Skink_format_float formats a double as a string with the given precision.
// The buffer is sized by an snprintf probe instead of a fixed 64 bytes —
// a large precision or magnitude silently truncated output before
// (VULNERABILITIES.md "Skink_format_float" edge). prec is clamped to a
// sane range so a hostile/garbage value cannot force a giant allocation.
char *Skink_format_float(double f, int prec) {
  if (prec < 0)
    prec = 0;
  if (prec > 400)
    prec = 400;
  int n = snprintf(NULL, 0, "%.*f", prec, f);
  if (n < 0)
    return NULL;
  char *buf = (char *)Skink_rc_alloc((int64_t)n + 1);
  if (!buf)
    return NULL;
  snprintf(buf, (size_t)n + 1, "%.*f", prec, f);
  return buf;
}

// skink_snprintf_rc formats into an RC-managed buffer sized exactly by a
// snprintf length probe. Replaces the old emitCastToString/emitIntToString
// codegen that sprintf'd into a fixed 32-byte stack alloca — a buffer
// overflow for large doubles and a use-after-return whenever the produced
// string outlived the frame (VULN-02).
static char *skink_snprintf_rc(const char *fmt, double d, long long i, int is_double) {
  int n;
  if (is_double) {
    n = snprintf(NULL, 0, fmt, d);
  } else {
    n = snprintf(NULL, 0, fmt, i);
  }
  if (n < 0)
    return NULL;
  char *buf = (char *)Skink_rc_alloc((int64_t)n + 1);
  if (!buf)
    return NULL;
  if (is_double) {
    snprintf(buf, (size_t)n + 1, fmt, d);
  } else {
    snprintf(buf, (size_t)n + 1, fmt, i);
  }
  return buf;
}

// Exact-size integer formatters live in rc_rt.c and avoid snprintf entirely.
extern void *Skink_itoa32(int32_t n);
extern void *Skink_itoa64(int64_t n);

// Skink_format_i32 returns an RC-managed "%d" string for a 32-bit int.
char *Skink_format_i32(int v) {
  return (char *)Skink_itoa32((int32_t)v);
}

// Skink_format_i64 returns an RC-managed "%lld" string for a 64-bit int.
char *Skink_format_i64(long long v) {
  return (char *)Skink_itoa64((int64_t)v);
}

// Skink_format_double_f returns an RC-managed "%f" string — the
// representation the string(float) cast has always produced.
char *Skink_format_double_f(double v) {
  return skink_snprintf_rc("%f", v, 0, 1);
}

// Skink_format_double_prec returns an RC-managed "%.*f" string for an
// arbitrary precision. Used by strconv.FormatFloat and fmt's %.*f —
// the previous manual scale-by-10^precision implementation overflowed
// int64 for precision > ~18 (and overflowed a fixed 64-byte buffer
// before that — VULN-12). snprintf probes the exact size, so any
// precision up to the caller's clamp is safe.
char *Skink_format_double_prec(double v, int prec) {
  if (prec < 0)
    prec = 0;
  char fmt[16];
  snprintf(fmt, sizeof fmt, "%%.%df", prec);
  return skink_snprintf_rc(fmt, v, 0, 1);
}

// Skink_format_double_g returns an RC-managed "%g" string — the
// representation used by float-to-string conversions (ToString, print).
char *Skink_format_double_g(double v) {
  return skink_snprintf_rc("%g", v, 0, 1);
}

// Skink_test_failnow prints a FailNow message and exits the process.
// This implements testing.FailNow() early-exit semantics: the test is
// marked as failed and execution stops immediately. Uses _exit instead
// of abort to avoid core dumps.
void Skink_test_failnow(char *msg) {
  if (msg) {
    fprintf(stderr, "FAIL_NOW: %s\n", msg);
  } else {
    fprintf(stderr, "FAIL_NOW\n");
  }
  _exit(1);
}
