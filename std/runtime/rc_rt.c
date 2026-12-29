// Copyright 2026 Mark Oxley. All rights reserved.
//
// Project: Skink — A self-hosted, statically-typed programming language
//          targeting LLVM IR, designed for systems programming with
//          modern ergonomics and a Go-inspired syntax.
//
// File:    std/runtime/rc_rt.c
// Purpose: C runtime support for rc rt.
// Author:  Mark Oxley
// Created: 2026
//
// SPDX-License-Identifier: MIT
//
// See the LICENSE file in the repository root for the full license text.

#include "skink_compat.h"
#include <pthread.h>
#include <sched.h>
#include <stdint.h>
#if defined(_WIN32) || defined(__MINGW32__)
typedef int64_t atomic_int_fast64_t;
#define atomic_load(p) __atomic_load_n(p, __ATOMIC_SEQ_CST)
#define atomic_store(p, v) __atomic_store_n(p, v, __ATOMIC_SEQ_CST)
#define atomic_fetch_add(p, v) __atomic_fetch_add(p, v, __ATOMIC_SEQ_CST)
#define atomic_fetch_sub(p, v) __atomic_fetch_sub(p, v, __ATOMIC_SEQ_CST)
#define atomic_compare_exchange_weak(p, e, d)                                  \
  __atomic_compare_exchange_n(p, e, d, 1, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)
#else
#include <stdatomic.h>
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// === Skink Automatic Reference Counting (ARC) Runtime ===
//
// Every heap-allocated object has a 24-byte prefix:
//   [0..7]  atomic refcount (int64)
//   [8..15] magic number   (i64)  — sanity check, not used for safety
//   [16..23] user data size in bytes (i64)  ← also used as slice length
//   [24..]  payload
//
// The size field is at offset 16 so that `ptr - 8` (used by slices
// to store/retrieve their length) lands on it.
//
// All public functions work with the *payload* pointer (not the raw block).
// retain/release are safe to call on non-RC pointers (string literals,
// C-library strings, null, etc.) — they simply return early.
//
// === Cycle Collection and Weak References ===
//
// Reference cycles are no longer permanent leaks: Skink_rc_collect_cycles
// reclaims objects unreachable except through dead cycles, using a
// mark-and-sweep pass over the exact object graph (see the algorithm proof
// and the loud THREAD-SAFETY CONTRACT on the collector below — it must be
// called at a quiescent point).  Weak references (Skink_weak_make /
// Skink_weak_get) provide non-owning references that zero automatically
// when their target dies, the classic way to break cycles by construction.
//
// Conservative scanning has no type/layout information; see the soundness
// documentation on the collector before relying on it.
//
// To determine whether a pointer is RC-managed, we maintain a global
// hash table of all RC-allocated payload pointers.  This avoids reading
// memory before arbitrary pointers (which is undefined behavior for
// non-RC pointers like malloc blocks or string literals).
//
// The hash table is protected by a pthread rwlock for thread safety:
//   - retain/count: read lock (table lookup only)
//   - alloc: write lock (table insert)
//   - release: read lock (lookup) + atomic decrement, then write lock
//     (remove) only if refcount drops to zero
//
// When the refcount drops to zero, if a destructor is registered, it is
// called on the payload pointer before the block is freed.  The destructor
// is responsible for releasing any heap-allocated fields/sub-objects.

#define RC_PREFIX_SIZE 24
#define RC_MAGIC 0xDEADBEEFCAFEBABEULL

// SkinkDtor is a function pointer type for RC object destructors.
typedef void (*SkinkDtor)(void *);

// RCHeader is the 24-byte prefix prepended to every RC-allocated block.
typedef struct {
  atomic_int_fast64_t count;
  int64_t magic;
  int64_t size;
} RCHeader;

// === RC pointer registry ===
//
// A single open-addressing hash table tracks every RC-allocated payload
// pointer.  Each entry stores the pointer (key) and an optional destructor.
// A key of NULL means the slot is empty.
//
// `is_rc_ptr` is a table lookup — no memory before the pointer is read,
// making it safe to call on any pointer (malloc, string literals, stack,
// NULL, etc.).

#define RC_TABLE_INITIAL_CAP 1024
#define RC_TABLE_MAX_LOAD 0.7
// Table capacities are always powers of two (the initial capacity doubled
// by growth), so slot probing uses masks rather than integer division.

// RCEntry represents one slot in the RC pointer registry hash table.
//
// kind: 0 = RC-managed block (refcount in the block's RCHeader),
//       1 = raw tracked allocation (Skink_raw_alloc/calloc),
//       2 = tracked external resource (exit sweep),
//       3 = slice view — the key is a pointer interior to view_base's
//           payload; size carries the view's element LENGTH and refs is
//           the view's own refcount (each reference to the view value).
typedef struct {
  void *key;      // payload pointer (NULL = empty slot)
  SkinkDtor dtor; // destructor (NULL = no destructor)
  int64_t size;
  // kind-0 logical string length. Most strings allocate exactly len+1
  // bytes, so insertion initializes this to size-1. Reallocating a
  // capacity-backed kind-0 buffer preserves this logical length across
  // growth and clamps it on shrink; growable string abstractions
  // (str.Builder, chunked/body buffers) explicitly republish their exact
  // logical length with Skink_str_set_len after appending. Non-string
  // payloads never use the field;
  // kind 1/2/3 entries keep it at -1.
  int64_t str_len;
  int kind;
  void *view_base;             // kind 3: owning RC payload pointer
  atomic_int_fast64_t refs;    // kind 3: view refcount
} RCEntry;

// rc_table is the global hash table tracking all RC-allocated payload pointers.
static RCEntry *rc_table = NULL;
// rc_table_cap is the current capacity of the RC pointer registry hash table.
static size_t rc_table_cap = 0;
// rc_table_count is the number of entries currently in the RC pointer registry.
static size_t rc_table_count = 0;
// rc_lock_state protects the RC pointer registry hash table for thread-safe
// access. The registry is on virtually every len/retain/release path, so the
// pthread rwlock used previously dominated otherwise nanosecond-scale
// operations even when uncontended. This compact reader-writer lock uses one
// atomic word: bit 0 is the writer-owned/waiting bit and the remaining bits
// count active readers. The uncontended fast path is two atomics for a reader
// (enter/leave) rather than pthread's significantly heavier internal state
// machine. Writers exclude new readers immediately, then wait for existing
// readers to drain; readers retry while a writer holds the bit. As with the
// pthread lock it replaces, the lock is not recursive and writers never run
// destructors while holding it.
static atomic_int_fast64_t rc_lock_state = 0;

// rc_spin_pause backs off inside a contended lock acquisition: a few pure
// spins first (the uncontended-ish case, where yielding would cost more
// than the wait), then sched_yield so that on oversubscribed machines the
// thread holding the lock — or the writer waiting for readers — is
// actually scheduled. Without the yield a spinning reader or writer can
// starve the very thread it waits on when threads outnumber cores.
static inline void rc_spin_pause(int *spins) {
  (*spins)++;
  if (*spins > 32) {
    sched_yield();
  }
}

// rc_rwlock_rdlock acquires a shared registry lock.
static inline void rc_rwlock_rdlock(atomic_int_fast64_t *state) {
  int spins = 0;
  for (;;) {
    int64_t cur = atomic_load(state);
    if ((cur & 1) == 0 &&
        atomic_compare_exchange_weak(state, &cur, cur + 2)) {
      return;
    }
    rc_spin_pause(&spins);
  }
}

// rc_rwlock_rdunlock releases a shared registry lock.
static inline void rc_rwlock_rdunlock(atomic_int_fast64_t *state) {
  atomic_fetch_sub(state, 2);
}

// rc_rwlock_wrlock acquires the exclusive registry lock.
static inline void rc_rwlock_wrlock(atomic_int_fast64_t *state) {
  int spins = 0;
  for (;;) {
    int64_t cur = atomic_load(state);
    if ((cur & 1) == 0 &&
        atomic_compare_exchange_weak(state, &cur, cur | 1)) {
      break;
    }
    rc_spin_pause(&spins);
  }
  spins = 0;
  while ((atomic_load(state) & ~(int64_t)1) != 0) {
    rc_spin_pause(&spins);
  }
}

// rc_rwlock_wrunlock releases the exclusive registry lock.
static inline void rc_rwlock_wrunlock(atomic_int_fast64_t *state) {
  atomic_store(state, 0);
}
// rc_live_bytes tracks the total bytes currently allocated by the RC runtime.
static atomic_int_fast64_t rc_live_bytes = 0;
// rc_peak_bytes tracks the maximum bytes ever allocated by the RC runtime.
static atomic_int_fast64_t rc_peak_bytes = 0;
// rc_live_objects tracks the number of RC-managed objects currently alive.
static atomic_int_fast64_t rc_live_objects = 0;

// rc_weak_live_count is the number of linked weakref nodes. When zero,
// final-release fast paths can reuse small objects without taking the
// write-side weak-zeroing critical section. Defined with the other global
// counters because the release fast path appears before the weak table.
static atomic_int_fast64_t rc_weak_live_count = 0;

// rc_pending tracks blocks whose registry entry has been removed but whose
// memory has not yet been freed.  free() can only run after the registry
// lock is released (destructors recursively call Skink_rc_release, and the
// rwlock is not recursive), so there is a window between registry removal
// and free() where the block is allocated but has no tracked reference.
// A heap scan that pauses a thread inside that window — e.g. LeakSanitizer's
// stop-the-world pass racing a detached worker's teardown at process exit —
// would report every in-flight free as a leak.  A node holding the raw block
// base is pushed inside the same critical section that removes the registry
// entry and popped only after free() returns, so the block is never
// simultaneously allocated and unreferenced.
typedef struct RCPending {
  void *raw;
  struct RCPending *next;
} RCPending;
static RCPending *rc_pending = NULL;

// rc_pending_push links raw onto the pending-free list.
// Must be called with the write lock held.
static void rc_pending_push(void *raw) {
  RCPending *n = (RCPending *)malloc(sizeof(RCPending));
  if (!n)
    return; // failure only narrows leak-checker accuracy; the free still proceeds
  n->raw = raw;
  n->next = rc_pending;
  rc_pending = n;
}

// rc_pending_pop unlinks the node for raw after free() has completed.
// The node list stores raw bases purely for reachability; values are never
// dereferenced, so a stale pointer to a recycled chunk is harmless.
static void rc_pending_pop(void *raw) {
  rc_rwlock_wrlock(&rc_lock_state);
  RCPending **pp = &rc_pending;
  while (*pp) {
    if ((*pp)->raw == raw) {
      RCPending *dead = *pp;
      *pp = dead->next;
      free(dead);
      break;
    }
    pp = &(*pp)->next;
  }
  rc_rwlock_wrunlock(&rc_lock_state);
}

// rc_record_alloc updates the global allocation counters when a new RC block is allocated.
static void rc_record_alloc(int64_t size) {
  int64_t live = atomic_fetch_add(&rc_live_bytes, size) + size;
  atomic_fetch_add(&rc_live_objects, 1);
  int64_t peak = atomic_load(&rc_peak_bytes);
  while (live > peak &&
         !atomic_compare_exchange_weak(&rc_peak_bytes, &peak, live)) {
  }
}

// rc_record_free updates the global allocation counters when an RC block is freed.
static void rc_record_free(int64_t size) {
  atomic_fetch_sub(&rc_live_bytes, size);
  atomic_fetch_sub(&rc_live_objects, 1);
}

// rc_record_bytes_delta adjusts only the byte counter for an in-place
// realloc capacity change. The allocation identity (and therefore the live
// object count) does not change across realloc.
static void rc_record_bytes_delta(int64_t delta) {
  int64_t live = atomic_fetch_add(&rc_live_bytes, delta) + delta;
  if (delta > 0) {
    int64_t peak = atomic_load(&rc_peak_bytes);
    while (live > peak &&
           !atomic_compare_exchange_weak(&rc_peak_bytes, &peak, live)) {
    }
  }
}

// rc_table_hash mixes pointer bits for hashing.
static inline size_t rc_table_hash(void *key, size_t cap) {
  uintptr_t v = (uintptr_t)key;
  v ^= v >> 16;
  v *= 0x45d9f3bULL;
  v ^= v >> 16;
  return (size_t)(v & (cap - 1));
}

// rc_table_init initializes the table if needed.
// Must be called with the write lock held. Returns 0 when the initial
// allocation fails; callers must propagate that failure rather than probe
// a null table.
static int rc_table_init(void) {
  if (rc_table == NULL) {
    rc_table_cap = RC_TABLE_INITIAL_CAP;
    rc_table = (RCEntry *)calloc(rc_table_cap, sizeof(RCEntry));
    if (rc_table == NULL)
      return 0;
    rc_table_count = 0;
  }
  return 1;
}

// rc_table_grow doubles the table capacity.
// Must be called with the write lock held. Returns 0 when allocation fails,
// leaving the existing table intact; insertion can still use its remaining
// capacity, so growth failure is degrading rather than fatal.
static int rc_table_grow(void) {
  size_t old_cap = rc_table_cap;
  RCEntry *old = rc_table;
  size_t new_cap = old_cap * 2;
  RCEntry *grown = (RCEntry *)calloc(new_cap, sizeof(RCEntry));
  if (grown == NULL)
    return 0;
  rc_table = grown;
  rc_table_cap = new_cap;
  rc_table_count = 0;
  for (size_t i = 0; i < old_cap; i++) {
    if (old[i].key != NULL) {
      size_t idx = rc_table_hash(old[i].key, rc_table_cap);
      while (rc_table[idx].key != NULL) {
        idx = (idx + 1) & (rc_table_cap - 1);
      }
      rc_table[idx].key = old[i].key;
      rc_table[idx].dtor = old[i].dtor;
      rc_table[idx].size = old[i].size;
      rc_table[idx].str_len = old[i].str_len;
      rc_table[idx].kind = old[i].kind;
      rc_table[idx].view_base = old[i].view_base;
      atomic_store(&rc_table[idx].refs, atomic_load(&old[i].refs));
      rc_table_count++;
    }
  }
  free(old);
  return 1;
}

// rc_table_find returns a pointer to the entry for key, or NULL if not found.
// Must be called with at least a read lock held.
static RCEntry *rc_table_find(void *key) {
  if (rc_table == NULL)
    return NULL;
  size_t idx = rc_table_hash(key, rc_table_cap);
  while (rc_table[idx].key != NULL) {
    if (rc_table[idx].key == key)
      return &rc_table[idx];
    idx = (idx + 1) & (rc_table_cap - 1);
  }
  return NULL;
}

// rc_table_insert adds or updates an entry.
//
// Failure contract (review 2026-12-14 audit of the ignored returns):
// insertion fails ONLY when the registry's own backing realloc fails —
// catastrophic process-wide OOM. Callers that ignore the result accept a
// bounded consequence: the allocation stays live and correct (the memory
// itself is fine), but its destructor never runs at sweep time — a leak,
// never corruption, never a double-free. Crashing instead would convert
// recoverable OOM-adjacent operation (e.g. the caller freeing the block
// itself and continuing) into an unconditional process death, and the
// error cannot be usefully propagated through the emitter-generated call
// sites, which have no error channel. This is therefore deliberate: the
// registry is best-effort bookkeeping, and the RC prefix header — not
// the table — is the authoritative lifetime record.
// Must be called with the write lock held. Returns 0 when the registry
// itself cannot be allocated or is completely full after a failed growth.
static int rc_table_insert(void *key, SkinkDtor dtor, int64_t size, int kind) {
  if (!rc_table_init())
    return 0;
  if ((double)rc_table_count / (double)rc_table_cap > RC_TABLE_MAX_LOAD) {
    // If growth fails under memory pressure the current table is still
    // usable: the load threshold leaves spare slots, so continue rather
    // than failing an allocation that can be represented safely.
    (void)rc_table_grow();
  }
  if (rc_table_count >= rc_table_cap)
    return 0;
  size_t idx = rc_table_hash(key, rc_table_cap);
  while (rc_table[idx].key != NULL) {
    if (rc_table[idx].key == key) {
      rc_table[idx].dtor = dtor;
      rc_table[idx].size = size;
      rc_table[idx].kind = kind;
      // Preserve the logical string length for an existing allocation;
      // capacity-only updates do not inherently change the text length.
      return 1;
    }
    idx = (idx + 1) & (rc_table_cap - 1);
  }
  rc_table[idx].key = key;
  rc_table[idx].dtor = dtor;
  rc_table[idx].size = size;
  rc_table[idx].str_len =
      (kind == 0) ? (size > 0 ? size - 1 : 0) : -1;
  rc_table[idx].kind = kind;
  rc_table_count++;
  return 1;
}

// rc_table_remove deletes an entry.  Safe to call if key is not present.
// Must be called with the write lock held.
static void rc_table_remove(void *key) {
  if (rc_table == NULL)
    return;
  size_t idx = rc_table_hash(key, rc_table_cap);
  while (rc_table[idx].key != NULL) {
    if (rc_table[idx].key == key) {
      rc_table[idx].key = NULL;
      rc_table[idx].dtor = NULL;
      rc_table[idx].size = 0;
      rc_table[idx].str_len = -1;
      rc_table[idx].kind = 0;
      rc_table_count--;
      // Re-insert subsequent entries to maintain probe chain.
      size_t next = (idx + 1) & (rc_table_cap - 1);
      while (rc_table[next].key != NULL) {
        void *rekey = rc_table[next].key;
        SkinkDtor redtor = rc_table[next].dtor;
        int64_t resize = rc_table[next].size;
        int64_t restrlen = rc_table[next].str_len;
        int rekind = rc_table[next].kind;
        void *rebase = rc_table[next].view_base;
        int64_t rerefs = atomic_load(&rc_table[next].refs);
        rc_table[next].key = NULL;
        rc_table[next].dtor = NULL;
        rc_table[next].size = 0;
        rc_table[next].str_len = -1;
        rc_table[next].kind = 0;
        rc_table[next].view_base = NULL;
        atomic_store(&rc_table[next].refs, 0);
        rc_table_count--;
        size_t reidx = rc_table_hash(rekey, rc_table_cap);
        while (rc_table[reidx].key != NULL) {
          reidx = (reidx + 1) & (rc_table_cap - 1);
        }
        rc_table[reidx].key = rekey;
        rc_table[reidx].dtor = redtor;
        rc_table[reidx].size = resize;
        rc_table[reidx].str_len = restrlen;
        rc_table[reidx].kind = rekind;
        rc_table[reidx].view_base = rebase;
        atomic_store(&rc_table[reidx].refs, rerefs);
        rc_table_count++;
        next = (next + 1) & (rc_table_cap - 1);
      }
      return;
    }
    idx = (idx + 1) & (rc_table_cap - 1);
  }
}

// === Deferred reclamation (retire quarantine) ===
//
// Freed blocks are not handed to free() immediately.  Each dead block is
// appended to a bounded FIFO retire queue and is only actually freed when
// the queue exceeds its entry or byte bound (oldest evicted) or at exit.
// A thread that loaded a pointer just before another thread released it —
// e.g. copy() reading a map's backing array while a worker thread resizes
// the map — then reads stale-but-valid memory instead of touching a freed
// or re-purposed chunk (a reused chunk's RC size field reads as a bogus
// element count and turns the race into a heap overflow on the memcpy).
// The bound keeps memory overhead fixed; it does NOT make unsynchronized
// access data-correct — the reader can still observe torn contents.

#define RC_RETIRE_MAX_ENTRIES 4096
#define RC_RETIRE_MAX_BYTES (64 * 1024 * 1024)

typedef struct {
  void *raw;
  int64_t bytes;
} RCRetireEntry;

static RCRetireEntry rc_retire_q[RC_RETIRE_MAX_ENTRIES];
static int rc_retire_head = 0; // next eviction index
static int rc_retire_len = 0;
static int64_t rc_retire_bytes = 0;
static pthread_mutex_t rc_retire_lock = PTHREAD_MUTEX_INITIALIZER;

// rc_retire_free_one frees the oldest queued block.  Caller holds
// rc_retire_lock.
static void rc_retire_free_one(void) {
  RCRetireEntry e = rc_retire_q[rc_retire_head];
  rc_retire_head = (rc_retire_head + 1) % RC_RETIRE_MAX_ENTRIES;
  rc_retire_len--;
  rc_retire_bytes -= e.bytes;
  free(e.raw);
}

// rc_retire queues a dead block for deferred free().  bytes is the full
// allocation size including any RC header.
static void rc_retire(void *raw, int64_t bytes) {
  if (!raw)
    return;
  pthread_mutex_lock(&rc_retire_lock);
  if (rc_retire_len == RC_RETIRE_MAX_ENTRIES)
    rc_retire_free_one();
  int idx = (rc_retire_head + rc_retire_len) % RC_RETIRE_MAX_ENTRIES;
  rc_retire_q[idx].raw = raw;
  rc_retire_q[idx].bytes = bytes;
  rc_retire_len++;
  rc_retire_bytes += bytes;
  while (rc_retire_len > 0 && rc_retire_bytes > RC_RETIRE_MAX_BYTES)
    rc_retire_free_one();
  pthread_mutex_unlock(&rc_retire_lock);
  // Note: the queue is deliberately never drained at exit.  rc_retire_q is
  // a global, so queued blocks stay reachable to LeakSanitizer and are not
  // reported — while freeing them during exit could UAF a detached worker
  // thread that is itself mid-teardown when the handlers run.
}

// === External resource tracking (kind 2) ===
//
// Registry entries with kind==2 track raw heap blocks that own external
// resources — pthread mutexes/rwlocks/conds, POSIX regex_t, sqlite3
// handles, and similar opaque objects surfaced to Skink code as int64
// "handle" fields.  Handles are plain integers, invisible to reference
// counting, and the structs holding them are routinely copied by value, so
// there is no single owner that could destroy the resource deterministically
// (a Drop method would fire on return-by-value temporaries — see
// comp_error.md #103).  Registering the block keeps it reachable to heap
// scanners — silencing false leak reports for objects that are simply alive
// until process exit — and lets the atexit sweep destroy and free them.
// Explicit free paths (Skink_mutex_free, Skink_regex_free, Skink_db_close,
// ...) must call Skink_res_untrack before freeing.

// rc_sweep_installed guards one-time registration of the exit sweep.
// Accessed under rc_lock.
static int rc_sweep_installed = 0;

// rc_sweep_resources destroys and frees every tracked-resource (kind 2)
// block still registered when the process exits.  Removing the entry before
// destroying mirrors the release path: the pending-free list keeps the raw
// block reachable across the remove-to-free window so a stop-the-world heap
// scan can never observe an allocated-but-untracked block.
static void rc_sweep_resources(void) {
  for (;;) {
    void *key = NULL;
    SkinkDtor dtor = NULL;
    rc_rwlock_wrlock(&rc_lock_state);
    if (rc_table != NULL) {
      for (size_t i = 0; i < rc_table_cap; i++) {
        if (rc_table[i].key != NULL && rc_table[i].kind == 2) {
          key = rc_table[i].key;
          dtor = rc_table[i].dtor;
          rc_pending_push(key);
          rc_table_remove(key);
          break;
        }
      }
    }
    rc_rwlock_wrunlock(&rc_lock_state);
    if (key == NULL)
      break;
    // The dtor owns teardown entirely: some C APIs (sqlite3_close_v2,
    // sqlite3_finalize) free the tracked block themselves, while others
    // (regfree, pthread_*_destroy) leave the allocation to the caller.
    if (dtor)
      dtor(key);
    rc_pending_pop(key);
  }
}

// Skink_res_track registers ptr as a tracked external resource.  dtor runs
// on the block during the exit sweep (destroy-only; the sweep frees the
// block itself).
void Skink_res_track(void *ptr, SkinkDtor dtor) {
  if (!ptr)
    return;
  rc_rwlock_wrlock(&rc_lock_state);
  (void)rc_table_insert(ptr, dtor, 0, 2);
  if (!rc_sweep_installed) {
    rc_sweep_installed = 1;
    // atexit() performs no rc_lock access; safe inside the critical section.
    atexit(rc_sweep_resources);
  }
  rc_rwlock_wrunlock(&rc_lock_state);
}

// Skink_res_untrack removes a tracked external resource so an explicit free
// path can destroy and free it without a stale registry key outliving the
// block.
void Skink_res_untrack(void *ptr) {
  if (!ptr)
    return;
  rc_rwlock_wrlock(&rc_lock_state);
  rc_table_remove(ptr);
  rc_rwlock_wrunlock(&rc_lock_state);
}

// is_rc_ptr returns 1 if ptr is an RC-managed payload pointer, 0 otherwise.
// Safe to call on any pointer (NULL, malloc, string literals, stack, etc.)
// — no memory before the pointer is read.
static int is_rc_ptr(void *ptr) {
  if (!ptr)
    return 0;
  rc_rwlock_rdlock(&rc_lock_state);
  RCEntry *entry = rc_table_find(ptr);
  int found = entry != NULL && entry->kind == 0;
  rc_rwlock_rdunlock(&rc_lock_state);
  return found;
}

static void *rc_pool_lookup(int64_t payload_size, void *dtor_ptr);
static int rc_pool_slot_empty(int64_t payload_size, void *dtor_ptr);
static int rc_pool_try_store(void *payload, int64_t payload_size, void *dtor_ptr, int ready);
static int rc_pool_mark_ready(void *payload, int64_t payload_size, void *dtor_ptr);

// Memory-reuse serial for thread-local string-length caching. It is advanced
// whenever an RC payload dies, is reallocated, is freshly allocated, or has
// its logical length changed. Fresh-allocation invalidation is required
// because the reused address may previously have been FOREIGN memory whose
// free the RC runtime never observes; pooled reuse is exempt because pooled
// memory never leaves RC control.
static atomic_int_fast64_t rc_mem_serial;
static inline int64_t rc_serial_next(void) {
  return atomic_fetch_add(&rc_mem_serial, 1) + 1;
}

// Logical string lengths have a separate serial. Length mutation does not
// change allocation identity, so it must not invalidate the retain/release
// classification cache; doing so on every Builder append turned one local
// metadata update into a global hot-path flush. The length cache alone uses
// this serial.
static atomic_int_fast64_t rc_strlen_serial;
static inline int64_t rc_strlen_serial_next(void) {
  return atomic_fetch_add(&rc_strlen_serial, 1) + 1;
}

// Thread-local classification cache for retain/release hot paths. Entries
// are validated against the global memory-reuse serial: fresh allocation,
// death, and reallocation all advance that serial, so a cached address can
// never be confused with a later object at the same address. The cache only records
// that a pointer is (or is not) a kind-0 RC block; the refcount itself remains
// atomic and authoritative. Correct ARC callers always hold a live reference
// while retaining or releasing, so skipping the registry read lock for this
// already-classified block cannot make a live object disappear underneath
// the operation. Foreign/untracked pointers still take the registry path.
#define RC_LOCAL_CACHE_SIZE 128
#define RC_LOCAL_MISS 0
#define RC_LOCAL_KIND0 1
#define RC_LOCAL_FOREIGN 2
typedef struct {
  void *key;
  int64_t serial;
  int state;
} RCLocalEntry;
static __thread RCLocalEntry rc_local_cache[RC_LOCAL_CACHE_SIZE];

// rc_local_index chooses a direct-mapped thread-local cache slot.
static inline size_t rc_local_index(void *ptr) {
  uintptr_t v = (uintptr_t)ptr;
  v ^= v >> 12;
  return (size_t)(v & (RC_LOCAL_CACHE_SIZE - 1));
}

// rc_local_lookup returns RC_LOCAL_KIND0 or RC_LOCAL_FOREIGN for a currently
// valid cache entry, otherwise RC_LOCAL_MISS.
static inline int rc_local_lookup(void *ptr) {
  RCLocalEntry *e = &rc_local_cache[rc_local_index(ptr)];
  if (e->key == ptr && e->serial == atomic_load(&rc_mem_serial))
    return e->state;
  return RC_LOCAL_MISS;
}

// rc_local_store remembers a registry classification for this thread.
static inline void rc_local_store(void *ptr, int state) {
  RCLocalEntry *e = &rc_local_cache[rc_local_index(ptr)];
  e->key = ptr;
  e->serial = atomic_load(&rc_mem_serial);
  e->state = state;
}

// checked_rc_allocation_size validates payload size and computes the total allocation size.
static int checked_rc_allocation_size(int64_t payload_size, size_t *total_out) {
  if (payload_size < 0 || payload_size > INT64_MAX - RC_PREFIX_SIZE)
    return 0;
  // Allocate at least one payload byte even for a zero-size request: the
  // payload pointer for an empty block would otherwise equal the chunk's
  // end address, and one-past-the-end pointers are not recognized as
  // reachability roots by heap scanners.  LeakSanitizer reported live
  // empty-slice allocations (e.g. `make([]T, 0)`) as leaks because every
  // payload pointer — in the registry and on threads' stacks — pointed at
  // the chunk boundary rather than inside it.
  int64_t alloc_bytes = payload_size == 0 ? 1 : payload_size;
  if ((uint64_t)alloc_bytes > (uint64_t)SIZE_MAX - RC_PREFIX_SIZE)
    return 0;
  *total_out = (size_t)alloc_bytes + RC_PREFIX_SIZE;
  return 1;
}

// checked_byte_count validates count and element size, computing the total byte count safely.
static int checked_byte_count(int64_t count, int64_t size, size_t *total_out) {
  if (count < 0 || size < 0)
    return 0;
  if (size != 0 && (uint64_t)count > (uint64_t)SIZE_MAX / (uint64_t)size)
    return 0;
  uint64_t total = (uint64_t)count * (uint64_t)size;
  if (total > (uint64_t)INT64_MAX)
    return 0;
  *total_out = (size_t)total;
  return 1;
}

// rc_alloc_impl is the shared allocation path. Uninit allocations skip
// payload clearing entirely for callers that provably overwrite every byte
// before exposure. Zeroed allocations deliberately keep malloc+memset rather
// than calloc so fault-injection tests can distinguish registry allocations
// (calloc) from payload allocations (malloc) by allocation class.
static void *rc_alloc_impl(int64_t payload_size, void *dtor_ptr, int zeroed) {
  size_t total;
  if (!checked_rc_allocation_size(payload_size, &total))
    return NULL;
  // Reuse a dead block of the exact size and destructor class when this
  // thread has one cached. Its registry entry stayed in place while dead,
  // so reuse does not need the registry write lock at all.
  void *reused = rc_pool_lookup(payload_size, dtor_ptr);
  if (reused != NULL) {
    RCHeader *h = (RCHeader *)((char *)reused - RC_PREFIX_SIZE);
    atomic_store(&h->count, 1);
    h->magic = RC_MAGIC;
    h->size = payload_size;
    if (zeroed) {
      int64_t payload_bytes = payload_size == 0 ? 1 : payload_size;
      memset(reused, 0, (size_t)payload_bytes);
    }
    rc_record_alloc(payload_size);
    return reused;
  }
  void *raw = malloc(total);
  if (!raw)
    return NULL;
  if (zeroed)
    memset(raw, 0, total);
  RCHeader *h = (RCHeader *)raw;
  atomic_store(&h->count, 1);
  h->magic = RC_MAGIC;
  h->size = payload_size;
  void *payload = (char *)raw + RC_PREFIX_SIZE;
  rc_rwlock_wrlock(&rc_lock_state);
  if (!rc_table_insert(payload, (SkinkDtor)dtor_ptr, payload_size, 0)) {
    rc_rwlock_wrunlock(&rc_lock_state);
    free(raw);
    return NULL;
  }
  rc_rwlock_wrunlock(&rc_lock_state);
  // A fresh malloc can return the address of memory the RC runtime never
  // owned — including a foreign allocation freed outside the runtime, whose
  // death no RC serial could observe. Birth-side invalidation is the only
  // sound coverage for that collision: any thread-local classification or
  // string-length entry predating this allocation must never describe the
  // new object. Pooled reuse deliberately does NOT advance the serials:
  // pooled memory never leaves RC control, so no foreign object can occupy
  // it in between, and keeping reuse invalidation-free preserves the scan
  // caches across allocation-heavy hot loops.
  (void)rc_serial_next();
  (void)rc_strlen_serial_next();
  rc_record_alloc(payload_size);
  return payload;
}

// Skink_rc_alloc allocates a zeroed block with no destructor.
void *Skink_rc_alloc(int64_t payload_size) {
  return rc_alloc_impl(payload_size, NULL, 1);
}

// Skink_rc_alloc_uninit allocates a block with no destructor without
// clearing its payload. This is strictly for runtimes that overwrite the
// entire allocation before any read; using it for partially-written or
// pointer-containing data would expose indeterminate memory.
void *Skink_rc_alloc_uninit(int64_t payload_size) {
  return rc_alloc_impl(payload_size, NULL, 0);
}

// Skink_rc_alloc_typed allocates a zeroed block with an associated destructor.
// The destructor is called on the payload pointer when the refcount
// drops to zero, before the block is freed.  Pass NULL for no destructor.
void *Skink_rc_alloc_typed(int64_t payload_size, void *dtor_ptr) {
  return rc_alloc_impl(payload_size, dtor_ptr, 1);
}

// === Thread-local small-object reuse cache ===
//
// Very small destructor-free objects dominate string/serialization hot
// loops: a temporary is allocated, copied into, and released one iteration
// later. Re-entering the global registry on every allocation and removal
// costs two write-side critical sections per temporary even when the same
// size is reused forever. This cache keeps at most one dead block per exact
// payload size (<=2048 bytes) per thread. Crucially, a cached block's registry
// entry is left intact and its memory is never freed while cached, so reuse
// needs no table mutation at all: the count is reset from 0 to 1 and the
// payload is cleared. This is safe only for entries with no destructor and
// an unmodified initial logical length. Logical live-byte/object counters
// still drop while a block is cached and rise when it is reused.
//
// The cache uses exact-size indexing through 2048 bytes, at the cost of
// roughly 64 KiB of thread-local slot metadata per thread. It is not a general
// allocator, does not change ownership semantics, and cannot resurrect a
// legally reachable object: storing happens only after the refcount reaches
// zero, when no valid strong reference may remain. A racy stale reader may
// continue to inspect valid memory, exactly as with the retire quarantine;
// it must never retain through that stale pointer.
#define RC_POOL_SMALL_MAX 2048
#define RC_POOL_POWER_MAX 16384
#define RC_POOL_INDEX_COUNT (RC_POOL_SMALL_MAX + 7)
#define RC_POOL_WAYS 2
static __thread void *rc_pool[RC_POOL_WAYS][RC_POOL_INDEX_COUNT];
static __thread void *rc_pool_dtor[RC_POOL_WAYS][RC_POOL_INDEX_COUNT];
// A typed block reserves its slot while its destructor runs but must not be
// reused until destruction completes. This closes a reentrancy hole for user
// Drop implementations that allocate objects of the same size/class.
static __thread unsigned char rc_pool_ready[RC_POOL_WAYS][RC_POOL_INDEX_COUNT];

// rc_pool_index maps exact small sizes and power-of-two large sizes to a
// compact cache index. Sizes already covered exactly take their exact slot;
// larger powers of two use the reserved slots after the exact range. The power
// extension covers common tensor and buffer backing sizes without retaining
// one dead block for every possible large byte count.
static int rc_pool_index(int64_t payload_size) {
  if (payload_size >= 0 && payload_size <= RC_POOL_SMALL_MAX)
    return (int)payload_size;
  if (payload_size < 512 || payload_size > RC_POOL_POWER_MAX ||
      (payload_size & (payload_size - 1)) != 0)
    return -1;
  int log2 = 0;
  int64_t v = payload_size;
  while (v > 1) {
    log2++;
    v >>= 1;
  }
  return RC_POOL_SMALL_MAX + log2 - 8;
}

// rc_pool_lookup returns a cached payload for an exact logical size and the
// same destructor class, or NULL when none is available. Destructor identity
// matters because the registry entry remains intact while the dead block is
// cached; reusing it for another type would install the wrong finalizer.
static void *rc_pool_lookup(int64_t payload_size, void *dtor_ptr) {
  int idx = rc_pool_index(payload_size);
  if (idx < 0)
    return NULL;
  for (int way = 0; way < RC_POOL_WAYS; way++) {
    void *p = rc_pool[way][idx];
    if (p && rc_pool_dtor[way][idx] == dtor_ptr && rc_pool_ready[way][idx]) {
      rc_pool[way][idx] = NULL;
      rc_pool_dtor[way][idx] = NULL;
      rc_pool_ready[way][idx] = 0;
      return p;
    }
  }
  return NULL;
}

// rc_pool_slot_empty reports whether this thread can cache this size/class.
static int rc_pool_slot_empty(int64_t payload_size, void *dtor_ptr) {
  int idx = rc_pool_index(payload_size);
  if (idx < 0)
    return 0;
  int empty = 0;
  for (int way = 0; way < RC_POOL_WAYS; way++) {
    if (rc_pool[way][idx] == NULL) {
      empty = 1;
    } else if (rc_pool_dtor[way][idx] == dtor_ptr) {
      // A second dead object of the same exact size/class cannot be cached:
      // rc_pool_try_store deliberately keeps only one object per class in a
      // size bucket. Reporting availability here would make the read-side
      // final-release fast path believe an unconditional store succeeded.
      return 0;
    }
  }
  return empty;
}

// === Pool thread-exit drain ===
//
// Cached blocks keep their registry entries and memory reserved for the
// owning thread. Without a thread-exit hook, every exited thread would
// strand its entire cache — up to roughly 4 MiB of payload plus registry
// entries per thread — so a long-lived process spawning many short threads
// would grow without bound. A pthread key destructor runs while TLS is
// still valid and returns each cached block to the retirement path exactly
// as if its death had not been cacheable. Logical counters are not touched
// again: they already dropped when the block was first cached.
static void rc_pool_thread_exit(void *unused);
static void rc_pool_exit_key_create(void);
static pthread_key_t rc_pool_exit_key;
static pthread_once_t rc_pool_exit_once = PTHREAD_ONCE_INIT;
static __thread int rc_pool_exit_armed = 0;

// rc_pool_arm_exit_hook registers this thread's pool for exit draining on
// first use. setspecific only needs to happen once per thread; the flag
// avoids repeating it for every store.
static void rc_pool_arm_exit_hook(void) {
  if (rc_pool_exit_armed)
    return;
  pthread_once(&rc_pool_exit_once, rc_pool_exit_key_create);
  if (pthread_setspecific(rc_pool_exit_key, (void *)1) == 0)
    rc_pool_exit_armed = 1;
}

static void rc_pool_exit_key_create(void) {
  pthread_key_create(&rc_pool_exit_key, rc_pool_thread_exit);
}

// rc_pool_thread_exit drains every cached block back to the retirement
// path. A cached block is dead (refcount zero) and exclusively owned by
// this thread's pool, so no valid strong reference can appear concurrently;
// the registry removal still runs in the write-side critical section to
// keep registry invariants uniform.
static void rc_pool_thread_exit(void *unused) {
  (void)unused;
  for (int way = 0; way < RC_POOL_WAYS; way++) {
    for (int idx = 0; idx < RC_POOL_INDEX_COUNT; idx++) {
      void *ptr = rc_pool[way][idx];
      if (!ptr)
        continue;
      rc_pool[way][idx] = NULL;
      RCHeader *h = (RCHeader *)((char *)ptr - RC_PREFIX_SIZE);
      int64_t size = -1;
      rc_rwlock_wrlock(&rc_lock_state);
      RCEntry *e = rc_table_find(ptr);
      if (e && e->kind == 0 && atomic_load(&h->count) == 0) {
        size = e->size;
        rc_pending_push(h);
        rc_table_remove(ptr);
      }
      rc_rwlock_wrunlock(&rc_lock_state);
      if (size >= 0) {
        rc_retire(h, size + RC_PREFIX_SIZE);
        rc_pending_pop(h);
      }
    }
  }
}

// rc_pool_try_store attempts to cache a dead payload of the exact size and
// destructor class. Returns 1 when stored; the caller must leave its registry
// entry intact. Two ways per size reduce collisions between same-sized strings
// and typed headers while bounding retained memory per thread.
static int rc_pool_try_store(void *payload, int64_t payload_size, void *dtor_ptr, int ready) {
  int idx = rc_pool_index(payload_size);
  if (!payload || idx < 0)
    return 0;
  int empty = -1;
  for (int way = 0; way < RC_POOL_WAYS; way++) {
    if (rc_pool[way][idx] == payload)
      return 0;
    if (rc_pool[way][idx] != NULL && rc_pool_dtor[way][idx] == dtor_ptr)
      return 0;
    if (empty < 0 && rc_pool[way][idx] == NULL)
      empty = way;
  }
  if (empty < 0)
    return 0;
  rc_pool[empty][idx] = payload;
  rc_pool_dtor[empty][idx] = dtor_ptr;
  rc_pool_ready[empty][idx] = ready ? 1 : 0;
  rc_pool_arm_exit_hook();
  return 1;
}

// rc_pool_mark_ready publishes a reserved typed payload after its destructor
// has completed. Pool state is thread-local, so no lock is needed here.
static int rc_pool_mark_ready(void *payload, int64_t payload_size, void *dtor_ptr) {
  int idx = rc_pool_index(payload_size);
  if (!payload || idx < 0)
    return 0;
  for (int way = 0; way < RC_POOL_WAYS; way++) {
    if (rc_pool[way][idx] == payload && rc_pool_dtor[way][idx] == dtor_ptr) {
      rc_pool_ready[way][idx] = 1;
      return 1;
    }
  }
  return 0;
}

// rc_weak_zero_target_locked zeroes every weakref naming a dying target.
// Defined in the weak-reference section below; must run inside the same
// rc_lock write-side critical section that finalizes the target's death.
static void rc_weak_zero_target_locked(void *target);

// rc_release_locked decrements the refcount under the write lock and prepares the block for freeing.
// Returns 0 = not releasable, 1 = still referenced, 2 = block dead (free it),
// 3 = slice-view entry dead (release *viewBaseOut after unlocking — the
// recursive Skink_rc_release must not run under rc_lock), 4 = destructor-free
// dead block stored in the reuse cache, or 5 = typed dead block stored in the
// reuse cache whose destructor must still run after unlocking.
static int rc_release_locked(void *ptr, SkinkDtor *dtorOut,
                             RCHeader **headerOut, int64_t *sizeOut,
                             void **viewBaseOut) {
  RCEntry *e = rc_table_find(ptr);
  if (e == NULL)
    return 0;
  if (e->kind == 3) {
    // Slice view: the entry itself is the refcounted object; the backing
    // array's reference is returned for release by the caller.
    int64_t r = atomic_fetch_sub(&e->refs, 1) - 1;
    if (r > 0)
      return 1;
    *viewBaseOut = e->view_base;
    rc_table_remove(ptr);
    return 3;
  }
  if (e->kind != 0)
    return 0;
  RCHeader *h = (RCHeader *)((char *)ptr - RC_PREFIX_SIZE);
  int64_t count = atomic_load(&h->count);
  if (count <= 0)
    return 1;
  if (count > 1) {
    atomic_fetch_sub(&h->count, 1);
    return 1;
  }
  atomic_store(&h->count, 0);
  // Zero all weak references to ptr BEFORE the object becomes reusable or
  // registry removal completes the death critical section — upgrades must
  // never hand out a strong reference to a dying object.
  rc_weak_zero_target_locked(ptr);
  *dtorOut = e->dtor;
  *headerOut = h;
  *sizeOut = e->size;
  // Reuse only exact-size, destructor-free blocks whose logical string
  // length was never republished. The registry entry intentionally remains
  // in place while cached; reuse is then just a refcount/payload reset and
  // does not mutate shared registry state. Blocks with a republished short
  // logical length are excluded because the entry is not reset on reuse.
  if (e->size >= 0 && rc_pool_index(e->size) >= 0 &&
      e->str_len == (e->size > 0 ? e->size - 1 : 0) &&
      rc_pool_try_store(ptr, e->size, (void *)e->dtor, e->dtor == NULL)) {
    return e->dtor == NULL ? 4 : 5;
  }
  // Keep the raw block rooted on the pending-free list until the caller's
  // free() completes (see rc_pending above).
  rc_pending_push(h);
  rc_table_remove(ptr);
  return 2;
}

// rc_finish_release completes a death prepared by rc_release_locked, outside
// the registry lock. Shared by Skink_rc_release and Skink_mem_free so the two
// paths can never diverge again: before this factorization mem_free silently
// dropped pooled statuses 4 and 5, skipping the destructor, the pool-ready
// publication, and the live-byte accounting for every manually freed small
// RC block.
//   status 2: non-pooled death — run destructor, account, retire memory.
//   status 3: slice-view death — release the backing reference without the lock.
//   status 4: pooled destructor-free death — accounting only; the block stays
//             allocated and registered in this thread's reuse cache.
//   status 5: pooled typed death — run the destructor once, then publish the
//             reserved slot as reusable; accounting as for status 4.
// Pooled blocks deliberately retain allocation identity for exact-size reuse.
// No serial invalidation is needed on statuses 4/5: a valid caller cannot
// retain or observe the dead reference, and the reused registry entry has the
// same size, destructor class, and initial logical length.
void Skink_rc_release(void *ptr);

static void rc_finish_release(int status, void *ptr, SkinkDtor dtor,
                              RCHeader *header, int64_t allocSize, void *viewBase) {
  if (status == 2) {
    if (dtor)
      dtor(ptr);
    rc_record_free(allocSize);
    (void)rc_serial_next();
    (void)rc_strlen_serial_next();
    rc_retire(header, allocSize + RC_PREFIX_SIZE);
    rc_pending_pop(header);
  } else if (status == 5) {
    if (dtor) {
      dtor(ptr);
      (void)rc_pool_mark_ready(ptr, allocSize, dtor);
    }
    rc_record_free(allocSize);
  } else if (status == 4) {
    rc_record_free(allocSize);
  } else if (status == 3) {
    Skink_rc_release(viewBase);
  }
}

// Skink_rc_retain increments the reference count of an RC-managed pointer.
// Slice-view entries (kind 3) bump the view's own refcount — the view holds
// a single reference on its backing array for the entry's whole lifetime.
void *Skink_rc_retain(void *ptr) {
  if (!ptr)
    return ptr;
  // Thread-local fast path: a known kind-0 block needs only its atomic
  // refcount increment. The registry lock is not needed for correctness
  // because the caller necessarily holds a live reference while retaining.
  if (rc_local_lookup(ptr) == RC_LOCAL_KIND0) {
    RCHeader *h = (RCHeader *)((char *)ptr - RC_PREFIX_SIZE);
    // A positive thread-local classification is generation-checked: death
    // advances the global serial, so a hit cannot name a dead object. The
    // increment itself is the only atomic needed on the hot path.
    atomic_fetch_add(&h->count, 1);
    return ptr;
  } else if (rc_local_lookup(ptr) == RC_LOCAL_FOREIGN) {
    return ptr;
  }
  // Retain is a read-only table lookup + atomic increment. Use a read
  // lock so concurrent retains do not serialize unnecessarily.
  rc_rwlock_rdlock(&rc_lock_state);
  RCEntry *e = rc_table_find(ptr);
  int localState = RC_LOCAL_FOREIGN;
  if (e != NULL && e->kind == 0) {
    RCHeader *h = (RCHeader *)((char *)ptr - RC_PREFIX_SIZE);
    if (atomic_load(&h->count) > 0) {
      atomic_fetch_add(&h->count, 1);
    }
    localState = RC_LOCAL_KIND0;
  } else if (e != NULL && e->kind == 3) {
    atomic_fetch_add(&e->refs, 1);
    localState = RC_LOCAL_MISS;
  }
  rc_rwlock_rdunlock(&rc_lock_state);
  if (localState != RC_LOCAL_MISS)
    rc_local_store(ptr, localState);
  return ptr;
}

// Skink_rc_release decrements the reference count and frees the block if it reaches zero.
void Skink_rc_release(void *ptr) {
  if (!ptr)
    return;
  // Thread-local fast path for the overwhelmingly common non-final release
  // of a known kind-0 RC block. Compare-exchange preserves the single-owner
  // finalization protocol; count 1 falls through to the registry path.
  int localState = rc_local_lookup(ptr);
  if (localState == RC_LOCAL_FOREIGN)
    return;
  if (localState == RC_LOCAL_KIND0) {
    RCHeader *h = (RCHeader *)((char *)ptr - RC_PREFIX_SIZE);
    // One fetch-sub handles the ordinary non-final release. When it observes
    // count 1 the object is final, so restore the count and let the registry
    // path perform the lifetime-critical finalization. A generation-checked
    // positive cache entry cannot refer to a dead object.
    int64_t oldCount = atomic_fetch_sub(&h->count, 1);
    if (oldCount > 1)
      return;
    atomic_fetch_add(&h->count, 1);
  }
  // Fast path: most releases only drop a reference from count N>1 to N-1.
  // That operation does not mutate the registry, so it can run under the
  // read lock. A compare-exchange loop is essential: two threads may both
  // observe count 2, but only one may perform that transition; the loser
  // re-reads count 1 and takes the locked final-release path.
  rc_rwlock_rdlock(&rc_lock_state);
  RCEntry *fast = rc_table_find(ptr);
  if (fast == NULL) {
    rc_rwlock_rdunlock(&rc_lock_state);
    rc_local_store(ptr, RC_LOCAL_FOREIGN);
    return;
  }
  int fastKind = fast->kind;
  if (fastKind == 3) {
    for (;;) {
      int64_t refs = atomic_load(&fast->refs);
      if (refs <= 1)
        break;
      if (atomic_compare_exchange_weak(&fast->refs, &refs, refs - 1)) {
        rc_rwlock_rdunlock(&rc_lock_state);
        return;
      }
    }
  } else if (fastKind == 0) {
    RCHeader *h = (RCHeader *)((char *)ptr - RC_PREFIX_SIZE);
    for (;;) {
      int64_t count = atomic_load(&h->count);
      if (count < 1)
        break;
      if (count == 1) {
        // Final release of a small destructor-free object can complete
        // entirely under the read lock because thread-local caching does
        // not mutate the registry. This is unavailable whenever any weak
        // references exist: death must zero them in the write-side
        // critical section before the address may be reused.
        if (atomic_load(&rc_weak_live_count) == 0 &&
            fast->size >= 0 && rc_pool_index(fast->size) >= 0 &&
            fast->str_len == (fast->size > 0 ? fast->size - 1 : 0) &&
            rc_pool_slot_empty(fast->size, fast->dtor) &&
            atomic_compare_exchange_weak(&h->count, &count, 0)) {
          // The compare-exchange publishes death before the thread-local
          // cache reserves the block. The store cannot fail here because
          // the slot was empty and thread-local state cannot race itself.
          // A typed destructor runs only after the registry read lock is
          // released, then publishes the reserved slot as reusable.
          SkinkDtor fastDtor = fast->dtor;
          int64_t fastSize = fast->size;
          (void)rc_pool_try_store(ptr, fastSize, fastDtor, fastDtor == NULL);
          rc_rwlock_rdunlock(&rc_lock_state);
          if (fastDtor) {
            fastDtor(ptr);
            (void)rc_pool_mark_ready(ptr, fastSize, fastDtor);
          }
          rc_record_free(fastSize);
          return;
        }
        // A weak/CAS failure leaves all shared state unchanged; the slow
        // write-lock path re-reads the count and either decrements or
        // finalizes through the ordinary removal path.
        break;
      }
      if (atomic_compare_exchange_weak(&h->count, &count, count - 1)) {
        rc_rwlock_rdunlock(&rc_lock_state);
        return;
      }
    }
  }
  rc_rwlock_rdunlock(&rc_lock_state);
  if (fastKind == 0)
    rc_local_store(ptr, RC_LOCAL_KIND0);

  SkinkDtor dtor = NULL;
  RCHeader *header = NULL;
  int64_t allocSize = 0;
  void *viewBase = NULL;
  rc_rwlock_wrlock(&rc_lock_state);
  int status = rc_release_locked(ptr, &dtor, &header, &allocSize, &viewBase);
  rc_rwlock_wrunlock(&rc_lock_state);
  rc_finish_release(status, ptr, dtor, header, allocSize, viewBase);
}

// Generic array element destructor helpers.
//
// Slices whose backing arrays hold heap-reachable values (strings, slices,
// structs, maps, etc.) are allocated with an array destructor.  The destructor
// receives the slice payload pointer and calls elemDtor on each element's
// address.  For pointer elements the helper releases the stored pointer; for
// struct elements the struct's destructor trampoline is invoked.

void Skink_rc_release_ptr(void *p) {
  void **pp = (void **)p;
  if (pp)
    Skink_rc_release(*pp);
}

// Skink_template_box_dtor releases the data pointer held in a template
// fat-pointer box ({i8* data, i8* methodFns...}). Boxes are allocated by
// the emitter with Skink_rc_alloc_typed so template values can escape
// their creation frame (comp_error.md #95); releasing a box releases the
// boxed object reference it holds. Method slots are code addresses, not
// RC pointers — only field 0 is released.
void Skink_template_box_dtor(void *box) {
  void **bp = (void **)box;
  if (bp)
    Skink_rc_release(*bp);
}

// Skink_map_dtor releases the three backing allocations owned by a native
// map object. Every emitted map layout begins with keys, values, and occupied
// pointers regardless of the key/value element types; element ownership is
// handled by those backing arrays' own destructors.
void Skink_map_dtor(void *map) {
  void **mp = (void **)map;
  if (!mp)
    return;
  Skink_rc_release(mp[0]);
  Skink_rc_release(mp[1]);
  Skink_rc_release(mp[2]);
}

// Skink_set_dtor releases the backing array owned by a native set object.
// All emitted set layouts place the backing-array pointer in field zero;
// element ownership inside that array is handled by the array destructor
// selected when the backing allocation was created.
void Skink_set_dtor(void *set) {
  void **sp = (void **)set;
  if (sp)
    Skink_rc_release(*sp);
}

// Skink_array_dtor_sized iterates over array elements and calls the element destructor on each.
void Skink_array_dtor_sized(void *arr, int64_t elemSize,
                            void (*elemDtor)(void *)) {
  if (!arr || elemSize <= 0 || !elemDtor)
    return;
  RCHeader *h = (RCHeader *)((char *)arr - RC_PREFIX_SIZE);
  // For slice backing arrays, the emitter stores the element COUNT at
  // payload-8 (overwriting the header size field), not the byte size.
  // Iterate that count directly — dividing by elemSize here would run the
  // element destructor on only count/elemSize elements, leaking the rest.
  int64_t count = h->size;
  if (count <= 0)
    return;
  char *p = (char *)arr;
  for (int64_t i = 0; i < count; i++) {
    elemDtor(p);
    p += elemSize;
  }
}

// Skink_slice_ensure guarantees that a uniquely-owned RC block has at least
// needBytes of payload capacity, growing geometrically (2x) when more room
// is required. The caller MUST have verified the block's refcount is 1
// (Skink_rc_count) — the storage may be resized in place via realloc, which
// would leave other owners dangling.
//
// Returns the payload pointer, which may differ from the input if realloc
// moved the block. Returns NULL if ptr is not a tracked RC block or if the
// allocation fails.
//
// This replaces the alloc-exactly-(len+1)-and-copy pattern previously used
// by every append(), which was O(N^2) in both copies and allocator churn:
// each new block was slightly larger than the freed hole so the allocator
// could not reuse it, driving RSS to tens of GB during self-compilation
// (comp_error.md #30). With geometric growth, append is amortized O(1) and
// RSS stays bounded near 2x live data.
void *Skink_slice_ensure(void *ptr, int64_t needBytes) {
  if (!ptr || needBytes < 0)
    return NULL;
  rc_rwlock_wrlock(&rc_lock_state);
  RCEntry *e = rc_table_find(ptr);
  if (e == NULL || e->kind != 0) {
    rc_rwlock_wrunlock(&rc_lock_state);
    return NULL;
  }
  if (e->size >= needBytes) {
    rc_rwlock_wrunlock(&rc_lock_state);
    return ptr; /* existing capacity suffices — no grow needed */
  }
  int64_t oldBytes = e->size;
  int64_t newBytes = oldBytes * 2;
  if (newBytes < needBytes)
    newBytes = needBytes;
  SkinkDtor dtor = e->dtor;
  // Remove the payload key BEFORE realloc frees the old address: the table
  // must never retain a dangling key.  The pending-free node keeps the old
  // block reachable to heap scanners until realloc() frees it.
  void *oldraw = (char *)ptr - RC_PREFIX_SIZE;
  rc_pending_push(oldraw);
  rc_table_remove(ptr);
  rc_rwlock_wrunlock(&rc_lock_state);

  void *newraw = realloc(oldraw, RC_PREFIX_SIZE + (size_t)newBytes);
  if (!newraw) {
    // Growth failed; the old block is untouched. Re-register it so it stays
    // tracked and freeable, then report failure to the caller.
    rc_rwlock_wrlock(&rc_lock_state);
    (void)rc_table_insert(ptr, dtor, oldBytes, 0);
    rc_rwlock_wrunlock(&rc_lock_state);
    rc_pending_pop(oldraw);
    return NULL;
  }
  void *newpayload = (char *)newraw + RC_PREFIX_SIZE;
  if (newBytes > oldBytes) {
    memset((char *)newpayload + oldBytes, 0, (size_t)(newBytes - oldBytes));
  }
  RCHeader *h = (RCHeader *)newraw;
  // The header (count, magic, and the size field which carries the slice's
  // element count) was copied by realloc — reassert magic defensively but
  // leave h->size alone; the emitter writes the new element count itself.
  h->magic = RC_MAGIC;

  rc_rwlock_wrlock(&rc_lock_state);
  (void)rc_table_insert(newpayload, dtor, newBytes, 0);
  rc_rwlock_wrunlock(&rc_lock_state);

  // realloc() freed the old block; drop its pending node.
  rc_pending_pop(oldraw);

  // Keep the byte accounting honest without fabricating a second live
  // object: realloc changes capacity, not allocation identity.
  rc_record_bytes_delta(newBytes - oldBytes);
  (void)rc_serial_next();
  (void)rc_strlen_serial_next();
  return newpayload;
}

// Skink_mem_alloc allocates an RC-managed block of the given size.
void *Skink_mem_alloc(int64_t size) { return Skink_rc_alloc(size); }

// Skink_raw_alloc allocates a plain (non-RC) heap block tracked by the registry.
void *Skink_raw_alloc(int64_t size) {
  if (size < 0 || (uint64_t)size > (uint64_t)SIZE_MAX)
    return NULL;
  void *ptr = malloc((size_t)size);
  if (!ptr)
    return NULL;
  rc_rwlock_wrlock(&rc_lock_state);
  if (!rc_table_insert(ptr, NULL, size, 1)) {
    rc_rwlock_wrunlock(&rc_lock_state);
    free(ptr);
    return NULL;
  }
  rc_rwlock_wrunlock(&rc_lock_state);
  return ptr;
}

// Skink_raw_calloc allocates a zeroed plain (non-RC) heap block tracked by the registry.
void *Skink_raw_calloc(int64_t count, int64_t size) {
  size_t total;
  if (!checked_byte_count(count, size, &total))
    return NULL;
  void *ptr = calloc((size_t)count, (size_t)size);
  if (!ptr)
    return NULL;
  rc_rwlock_wrlock(&rc_lock_state);
  if (!rc_table_insert(ptr, NULL, (int64_t)total, 1)) {
    rc_rwlock_wrunlock(&rc_lock_state);
    free(ptr);
    return NULL;
  }
  rc_rwlock_wrunlock(&rc_lock_state);
  return ptr;
}

// Skink_mem_calloc allocates a zeroed RC-managed block for count elements of the given size.
void *Skink_mem_calloc(int64_t count, int64_t size) {
  size_t total;
  if (!checked_byte_count(count, size, &total))
    return NULL;
  return Skink_rc_alloc((int64_t)total);
}

// Skink_panic is provided by panic_rt.c.
extern void Skink_panic(char *msg);

// Skink_rc_alloc_array allocates an RC-managed array of count elements of
// the given size, panicking on negative counts, multiplication overflow,
// or OOM rather than returning NULL. Used by emitters that would
// otherwise dereference an unchecked allocation (VULN-03).
void *Skink_rc_alloc_array(int64_t count, int64_t size) {
  size_t total;
  if (!checked_byte_count(count, size, &total)) {
    Skink_panic((char *)"allocation size overflow");
    return NULL;
  }
  void *p = Skink_rc_alloc((int64_t)total);
  if (!p) {
    Skink_panic((char *)"out of memory");
  }
  return p;
}

// Skink_rc_is_registered reports whether ptr is a live RC/registry block.
// This is a runtime introspection helper; reflect hashing and equality are
// type-directed and do not infer string-ness from registry membership.
int Skink_rc_is_registered(const void *ptr) {
  if (!ptr)
    return 0;
  rc_rwlock_rdlock(&rc_lock_state);
  RCEntry *e = rc_table_find((void *)ptr);
  rc_rwlock_rdunlock(&rc_lock_state);
  return e != NULL ? 1 : 0;
}

// Skink_rc_registered_size returns the tracked allocation size in bytes
// for a registered kind-0/kind-1 block, or -1 for untracked pointers.
int64_t Skink_rc_registered_size(const void *ptr) {
  if (!ptr)
    return -1;
  rc_rwlock_rdlock(&rc_lock_state);
  RCEntry *e = rc_table_find((void *)ptr);
  int64_t sz = (e != NULL && (e->kind == 0 || e->kind == 1)) ? e->size : -1;
  rc_rwlock_rdunlock(&rc_lock_state);
  return sz;
}

// Defined below; realloc publishes preserved/clamped logical lengths through it.
int Skink_str_set_len(void *p, int64_t len);

// Skink_mem_realloc resizes a block, copying existing data and releasing the old block.
void *Skink_mem_realloc(void *ptr, int64_t size) {
  if (size < 0 || (uint64_t)size > (uint64_t)SIZE_MAX)
    return NULL;
  if (!ptr)
    return Skink_raw_alloc(size);
  rc_rwlock_rdlock(&rc_lock_state);
  RCEntry *entry = rc_table_find(ptr);
  int kind = entry != NULL ? entry->kind : -1;
  int64_t oldSize = entry != NULL ? entry->size : 0;
  rc_rwlock_rdunlock(&rc_lock_state);
  if (kind < 0)
    return NULL;
  if (kind == 2)
    // Tracked external resources are managed by their explicit free paths
    // and the exit sweep — never realloc'd as data.
    return NULL;

  if (kind == 0) {
    // Preserve the destructor on the replacement: Skink_rc_alloc alone
    // would drop it, leaking the new block's elements (comp_error.md
    // #153). The old block's destructor runs via the release below.
    // Logical string length is content metadata as much as the bytes are:
    // growing a capacity-backed string must not make spare capacity
    // visible as text, while shrinking truncates the logical length to
    // the largest representable prefix (comp_error.md #188).
    SkinkDtor dtor = NULL;
    int64_t oldStrLen = -1;
    rc_rwlock_rdlock(&rc_lock_state);
    RCEntry *src = rc_table_find(ptr);
    if (src != NULL) {
      dtor = src->dtor;
      oldStrLen = src->str_len;
    }
    rc_rwlock_rdunlock(&rc_lock_state);
    void *replacement =
        dtor ? Skink_rc_alloc_typed(size, dtor) : Skink_rc_alloc(size);
    if (!replacement)
      return NULL;
    int64_t copySize = oldSize < size ? oldSize : size;
    if (copySize > 0)
      memcpy(replacement, ptr, (size_t)copySize);
    if (oldStrLen >= 0 && size > 0) {
      int64_t logicalLen = oldStrLen;
      if (logicalLen >= size) {
        logicalLen = size - 1;
        // Truncation must leave a valid NUL-terminated text value; the
        // copied prefix otherwise ends at the allocation boundary.
        ((char *)replacement)[logicalLen] = '\0';
      }
      (void)Skink_str_set_len(replacement, logicalLen);
    }
    Skink_rc_release(ptr);
    return replacement;
  }

  void *replacement = malloc((size_t)size);
  if (!replacement)
    return NULL;
  int64_t copySize = oldSize < size ? oldSize : size;
  if (copySize > 0)
    memcpy(replacement, ptr, (size_t)copySize);
  rc_rwlock_wrlock(&rc_lock_state);
  rc_pending_push(ptr);
  rc_table_remove(ptr);
  (void)rc_table_insert(replacement, NULL, size, 1);
  rc_rwlock_wrunlock(&rc_lock_state);
  rc_retire(ptr, oldSize);
  rc_pending_pop(ptr);
  return replacement;
}

// Skink_mem_free releases or frees a block, dispatching based on whether it is RC-managed or raw.
void Skink_mem_free(void *ptr) {
  if (!ptr)
    return;
  SkinkDtor dtor = NULL;
  RCHeader *header = NULL;
  int64_t allocSize = 0;
  int raw = 0;
  int status = 0;
  void *viewBase = NULL;
  rc_rwlock_wrlock(&rc_lock_state);
  RCEntry *entry = rc_table_find(ptr);
  if (entry != NULL && entry->kind == 1) {
    allocSize = entry->size;
    rc_pending_push(ptr);
    rc_table_remove(ptr);
    raw = 1;
  } else if (entry != NULL && (entry->kind == 0 || entry->kind == 3)) {
    status = rc_release_locked(ptr, &dtor, &header, &allocSize, &viewBase);
  }
  rc_rwlock_wrunlock(&rc_lock_state);
  if (raw) {
    // Raw blocks leave RC control here exactly like kind-0 deaths do through
    // rc_finish_release; a foreign allocator may hand the address to memory
    // that must not inherit stale thread-local classifications.
    (void)rc_serial_next();
    (void)rc_strlen_serial_next();
    rc_retire(ptr, allocSize);
    rc_pending_pop(ptr);
  } else {
    rc_finish_release(status, ptr, dtor, header, allocSize, viewBase);
  }
}

// Skink_rc_count returns the current reference count of an RC-managed pointer.
int64_t Skink_rc_count(void *ptr) {
  if (!ptr)
    return 0;
  int64_t count = 0;
  rc_rwlock_rdlock(&rc_lock_state);
  RCEntry *e = rc_table_find(ptr);
  if (e != NULL && e->kind == 0) {
    RCHeader *h = (RCHeader *)((char *)ptr - RC_PREFIX_SIZE);
    count = atomic_load(&h->count);
  } else if (e != NULL && e->kind == 3) {
    count = atomic_load(&e->refs);
  }
  rc_rwlock_rdunlock(&rc_lock_state);
  return count;
}

// Skink_rc_count_known is the slice-append fast form of Skink_rc_count.
// Once the thread-local classifier has proven the pointer is a kind-0 RC
// block, the refcount can be read directly without a registry lookup or
// lock. Misses deliberately fall back to the registry rather than reading
// memory before the pointer, because a slice may still wrap foreign data.
int64_t Skink_rc_count_known(void *ptr) {
  if (!ptr)
    return 0;
  int localState = rc_local_lookup(ptr);
  if (localState == RC_LOCAL_FOREIGN)
    return 0;
  if (localState == RC_LOCAL_KIND0) {
    RCHeader *h = (RCHeader *)((char *)ptr - RC_PREFIX_SIZE);
    return atomic_load(&h->count);
  }
  int64_t count = 0;
  int state = RC_LOCAL_FOREIGN;
  rc_rwlock_rdlock(&rc_lock_state);
  RCEntry *e = rc_table_find(ptr);
  if (e != NULL && e->kind == 0) {
    RCHeader *h = (RCHeader *)((char *)ptr - RC_PREFIX_SIZE);
    count = atomic_load(&h->count);
    state = RC_LOCAL_KIND0;
  } else if (e != NULL && e->kind == 3) {
    count = atomic_load(&e->refs);
    state = RC_LOCAL_MISS;
  }
  rc_rwlock_rdunlock(&rc_lock_state);
  if (state != RC_LOCAL_MISS)
    rc_local_store(ptr, state);
  return count;
}

// === Slice views ===
//
// Views are ordinary slice headers sharing a backing allocation — see
// "Slice headers" below. Kind-3 registry entries are legacy: nothing
// creates them any more, but the release/count paths still honour them so
// stale entries remain harmless.
//
// === Slice headers (fat-slice ABI, comp_error.md #114) ===
//
// A Skink slice value is a pointer to an SkinkSliceHdr — a small RC-managed
// record carrying the element base pointer, element length, element
// capacity, and a reference to the backing allocation. Every slice value
// flows through a header, so views are independent objects: s[0:k] and two
// same-offset views s[i:j]/s[i:k] each carry their own length, and a view
// keeps the backing alive via `base` regardless of the parent's fate.
// (The thin-pointer representation could not express same-base views —
// its length slot lived at payload-8 of the backing block, shared by all
// aliases with that pointer value.)
//
// The backing allocation is an ordinary RC payload (kind 0). Its payload-8
// slot stores the element CAPACITY for destructor scans (all allocated
// slots; unwritten slots are zeroed by rc_alloc and release to no-ops).
// Backing arrays are only reachable through headers — they are never slice
// values themselves.

// === Legacy thin-pointer slice views (kind 3 registry) ===
//
// The pre-fat-slice ABI represented a slice as a bare element pointer, so a
// non-zero-offset view s[i:j] needed a registry entry to carry its own
// length (the pointer could not). Bootstrap stage-0 binaries still emit
// calls to Skink_slice_view, so it must remain for bootstrap-home/runtime
// to keep building stage-1. New-ABI code never calls it — views are
// headers via Skink_slice_sub — but the kind-3 machinery also stays live in
// retain/release/count so stage-0-emitted code keeps working.
//
// s[0:k] is the exception that motivated the ABI change (comp_error.md
// #114): a view starting at offset 0 shares the base pointer and cannot
// carry a distinct length. Only headers can express that.

// Skink_slice_view registers view_ptr as a view of src (or its ultimate
// base when src is itself a view) with the given element length, and
// returns the pointer the caller should use as the slice value. NULL means
// "fall back to a copy" — the registry can only carry one length per
// interior pointer.
void *Skink_slice_view(void *src, void *view_ptr, int64_t len) {
  if (!src || !view_ptr)
    return NULL;
  void *base = src;
  rc_rwlock_wrlock(&rc_lock_state);
  RCEntry *ve = rc_table_find(view_ptr);
  if (ve != NULL) {
    if (ve->kind == 3 && ve->size == len) {
      // Same interior pointer, same length — another owner.
      atomic_fetch_add(&ve->refs, 1);
      rc_rwlock_wrunlock(&rc_lock_state);
      return view_ptr;
    }
    rc_rwlock_wrunlock(&rc_lock_state);
    return NULL;
  }
  RCEntry *se = rc_table_find(src);
  if (se != NULL && se->kind == 3)
    base = se->view_base;
  if (!rc_table_insert(view_ptr, NULL, len, 3)) {
    rc_rwlock_wrunlock(&rc_lock_state);
    return NULL;
  }
  RCEntry *ne = rc_table_find(view_ptr);
  if (ne != NULL) {
    ne->view_base = base;
    atomic_store(&ne->refs, 1);
  }
  rc_rwlock_wrunlock(&rc_lock_state);
  // Retain outside the table lock: Skink_rc_retain acquires rc_lock.
  Skink_rc_retain(base);
  return view_ptr;
}

// === Fat-slice headers (comp_error.md #114) ===
//
// Under the current ABI a slice value points to an RC-managed header
// instead of the elements themselves. The header carries the slice's own
// data/len/cap plus the backing allocation it holds a reference on, so any
// number of views — including same-offset views with different lengths —
// coexist with independent lengths and shared aliasing.

typedef struct {
  void   *data;  // first visible element (== base for full slices)
  int64_t len;   // element count visible through this slice
  int64_t cap;   // elements writable from data before a grow is needed
  void   *base;  // RC payload owning the backing store; NULL = foreign data
} SkinkSliceHdr;

// Skink_slicehdr_dtor releases the backing allocation when the last header
// referencing it dies.
void Skink_slicehdr_dtor(void *p) {
  SkinkSliceHdr *h = (SkinkSliceHdr *)p;
  if (h && h->base)
    Skink_rc_release(h->base);
}

// Skink_slice_hdr allocates a slice header describing (data, len, cap)
// over a freshly-allocated backing allocation `base`. Ownership of the
// caller's reference on `base` (refcount == 1 from Skink_rc_alloc*)
// transfers to the header and is released by Skink_slicehdr_dtor when the
// header dies. Pass NULL for foreign/borrowed storage such as argv — such
// a header releases nothing when it dies.
void *Skink_slice_hdr(void *data, int64_t len, int64_t cap, void *base) {
  SkinkSliceHdr *h = (SkinkSliceHdr *)Skink_rc_alloc_typed(
      (int64_t)sizeof(SkinkSliceHdr), Skink_slicehdr_dtor);
  if (!h) {
    if (base)
      Skink_rc_release(base);
    return NULL;
  }
  h->data = data;
  h->len = len;
  h->cap = cap;
  h->base = base;
  return h;
}

// Skink_slice_sub produces a view of an existing slice: a fresh header
// sharing the source's backing store. offBytes is the byte offset of the
// view's first element from src->data; len is the view's element count.
// Views carry cap = -1 so append() always copies a view into its own
// backing store rather than overwriting elements of the parent slice.
// Retains s->base so the new view header owns its own reference to the
// shared backing allocation. NULL src yields NULL.
void *Skink_slice_sub(void *src, int64_t offBytes, int64_t len, int64_t cap) {
  (void)cap;
  if (!src)
    return NULL;
  SkinkSliceHdr *s = (SkinkSliceHdr *)src;
  if (s->base)
    Skink_rc_retain(s->base);
  return Skink_slice_hdr((char *)s->data + offBytes, len, -1, s->base);
}

// Field readers — all NULL-safe so emitted code needs no nil check.
//
// These are dual-mode during the ABI transition: a slice value is a header
// iff its registry entry is a kind-0 block whose destructor is
// Skink_slicehdr_dtor (the only allocation made with it). Everything else
// follows the legacy thin-pointer rules, so programs emitted by stage-0
// binaries — raw backing pointers and kind-3 view pointers — keep working:
// len reads payload-8 (or the view registry), data/base are the pointer
// itself (or the view's owning base), cap is unknown (0 → callers copy).
static int rc_is_slice_hdr(void *p) {
  RCEntry *e = rc_table_find(p);
  return e != NULL && e->kind == 0 && e->dtor == Skink_slicehdr_dtor;
}

// Skink_slice_len returns the length of a fat-slice header, legacy view, or raw backing array; untracked pointers yield 0.
int64_t Skink_slice_len(void *ptr) {
  if (!ptr)
    return 0;
  int kind = -1;
  int64_t n = -1;
  rc_rwlock_rdlock(&rc_lock_state);
  RCEntry *e = rc_table_find(ptr);
  if (e != NULL) {
    kind = e->kind;
    if (kind == 3)
      n = e->size;                       // legacy view: registry carries len
    else if (kind == 0 && e->dtor == Skink_slicehdr_dtor)
      n = ((SkinkSliceHdr *)ptr)->len;   // fat-slice header
  }
  rc_rwlock_rdunlock(&rc_lock_state);
  if (n >= 0)
    return n;
  // Legacy raw backing array: count lives at payload-8. Only reachable
  // for registered kind-0 blocks — reading payload-8 of an untracked or
  // kind-1 pointer would under-read 8 bytes before an allocation the
  // caller may not own (comp_error.md #153). Untracked pointers yield 0.
  if (kind != 0)
    return 0;
  return *((int64_t *)((char *)ptr - 8));
}

// Skink_slice_cap returns the capacity of a fat-slice header allocation.
int64_t Skink_slice_cap(void *h) {
  if (!h)
    return 0;
  rc_rwlock_rdlock(&rc_lock_state);
  int isHdr = rc_is_slice_hdr(h);
  rc_rwlock_rdunlock(&rc_lock_state);
  return isHdr ? ((SkinkSliceHdr *)h)->cap : 0;
}

// Skink_slice_data unwraps a header to its element base. Legacy callers
// (raw backing or kind-3 view pointers) get their pointer back unchanged —
// under the old ABI the value WAS the data pointer — which keeps
// runtime-shared C consumers like tensor_rt.c correct under both ABIs.
void *Skink_slice_data(void *h) {
  if (!h)
    return NULL;
  rc_rwlock_rdlock(&rc_lock_state);
  int isHdr = rc_is_slice_hdr(h);
  rc_rwlock_rdunlock(&rc_lock_state);
  return isHdr ? ((SkinkSliceHdr *)h)->data : h;
}

// Skink_slice_base returns the RC payload owning the backing store: the
// header's base, a kind-3 view's owning base, or the pointer itself for a
// legacy raw array. Untracked/foreign pointers return NULL.
void *Skink_slice_base(void *h) {
  if (!h)
    return NULL;
  void *base = NULL;
  rc_rwlock_rdlock(&rc_lock_state);
  RCEntry *e = rc_table_find(h);
  if (e != NULL) {
    if (e->kind == 3)
      base = e->view_base;
    else if (e->kind == 0)
      base = (e->dtor == Skink_slicehdr_dtor) ? ((SkinkSliceHdr *)h)->base : h;
  }
  rc_rwlock_rdunlock(&rc_lock_state);
  return base;
}

// Skink_arr_count reads the element-count slot at payload-8 of a raw
// backing array — the convention used by map/set internal arrays, which
// are plain allocations without a slice header.
int64_t Skink_arr_count(void *p) {
  return p ? *((int64_t *)((char *)p - 8)) : 0;
}

// === Static string literal length registry ===
//
// String literals are writable global byte buffers (each literal site gets
// its own storage), but they have no RC allocation header. The emitter
// registers every literal's compile-time logical length before user code
// runs. That makes len() a stable logical-length query rather than a scan
// whose result changes if low-level byte stores write a NUL into the buffer.
// Foreign C strings that were never registered still use the strlen fallback.

typedef struct {
  void *key;
  int64_t len;
} SkinkStrlitEntry;

static SkinkStrlitEntry *strlit_table = NULL;
static size_t strlit_cap = 0;
static size_t strlit_count = 0;
static pthread_rwlock_t strlit_lock = PTHREAD_RWLOCK_INITIALIZER;

// strlit_init allocates the literal registry backing store.
// Must be called with strlit_lock held for writing.
static int strlit_init(void) {
  if (strlit_table != NULL)
    return 1;
  strlit_cap = 1024;
  strlit_table = (SkinkStrlitEntry *)calloc(strlit_cap, sizeof(SkinkStrlitEntry));
  if (!strlit_table) {
    strlit_cap = 0;
    return 0;
  }
  return 1;
}

// strlit_slot finds the slot for key, or the first empty insertion slot when
// key is absent. Must be called with the lock held and a non-empty table.
// The probe is bounded so even a catastrophically full table (growth failure
// under OOM) cannot spin forever.
static size_t strlit_slot(void *key) {
  size_t idx = rc_table_hash(key, strlit_cap);
  for (size_t probes = 0; probes < strlit_cap; probes++) {
    if (strlit_table[idx].key == NULL || strlit_table[idx].key == key)
      return idx;
    idx = (idx + 1) % strlit_cap;
  }
  return strlit_cap;
}

// strlit_grow doubles the literal registry. Must be called with the write
// lock held. Failure leaves the existing table intact.
static int strlit_grow(void) {
  size_t oldcap = strlit_cap;
  SkinkStrlitEntry *oldtab = strlit_table;
  size_t newcap = oldcap * 2;
  SkinkStrlitEntry *newtab =
      (SkinkStrlitEntry *)calloc(newcap, sizeof(SkinkStrlitEntry));
  if (!newtab)
    return 0;
  for (size_t i = 0; i < oldcap; i++) {
    if (!oldtab[i].key)
      continue;
    size_t idx = rc_table_hash(oldtab[i].key, newcap);
    while (newtab[idx].key != NULL)
      idx = (idx + 1) % newcap;
    newtab[idx] = oldtab[i];
  }
  free(oldtab);
  strlit_table = newtab;
  strlit_cap = newcap;
  return 1;
}

// Skink_strlit_register records the compile-time logical length of one
// emitted string-literal storage object. Registration is idempotent and is
// performed by generated program initialization before user code runs.
void Skink_strlit_register(void *ptr, int64_t len) {
  if (!ptr || len < 0)
    return;
  pthread_rwlock_wrlock(&strlit_lock);
  if (!strlit_init()) {
    pthread_rwlock_unlock(&strlit_lock);
    return;
  }
  if ((double)(strlit_count + 1) / (double)strlit_cap > 0.7)
    (void)strlit_grow();
  if (strlit_count >= strlit_cap) {
    pthread_rwlock_unlock(&strlit_lock);
    return;
  }
  size_t idx = strlit_slot(ptr);
  if (idx == strlit_cap) {
    pthread_rwlock_unlock(&strlit_lock);
    return;
  }
  if (!strlit_table[idx].key)
    strlit_count++;
  strlit_table[idx].key = ptr;
  strlit_table[idx].len = len;
  pthread_rwlock_unlock(&strlit_lock);
}

// strlit_lookup returns a registered literal length in out and 1 when found.
static int strlit_lookup(void *ptr, int64_t *out) {
  int found = 0;
  pthread_rwlock_rdlock(&strlit_lock);
  if (strlit_table != NULL) {
    size_t idx = strlit_slot(ptr);
    if (idx < strlit_cap && strlit_table[idx].key == ptr) {
      *out = strlit_table[idx].len;
      found = 1;
    }
  }
  pthread_rwlock_unlock(&strlit_lock);
  return found;
}

// Skink_str_len returns the logical byte length of a string.
//
// Registered RC kind-0 blocks carry a logical string length in their
// registry entry. Ordinary strings allocate exactly len+1 bytes, so the
// length is initialized from the allocation size; growable string buffers
// with spare capacity (notably str.Builder) explicitly maintain the logical
// length with Skink_str_set_len. Either way the lookup is O(1), keeping
// per-character string indexing in hot loops (lexer, parser) linear instead
// of re-running strlen per access. Untracked pointers (foreign C strings
// and raw malloc'd text) fall back to strlen; NULL yields 0.
//
// Used by builtin len(), str.Len, and the emitter's string index bounds
// checks (comp_error.md #149/#188): a Skink string index that previously
// skipped the bounds check (reads past the allocation — info leak; writes —
// heap corruption) now checks against this length, while len() in a loop
// condition no longer rescans the whole string on every iteration. Slice
// values never reach this function: they are headers and use
// Skink_slice_len instead.
int64_t Skink_str_len(void *p) {
  if (!p)
    return 0;

  // Hot scanners call len() for the same few strings on every byte. The
  // authoritative registry lookup is correct but costs an rwlock critical
  // section even when nothing has changed. Keep a tiny thread-local cache
  // tagged by the memory-reuse serial: any RC allocation/death/reallocation
  // invalidates it, while the common no-allocation scan hits in a few
  // instructions. Foreign strlen-backed strings are deliberately not cached
  // because their terminating NUL can be mutated outside the RC runtime.
  enum { RC_STRLEN_CACHE_N = 4 };
  static __thread void *cache_ptr[RC_STRLEN_CACHE_N];
  static __thread int64_t cache_len[RC_STRLEN_CACHE_N];
  static __thread int64_t cache_serial[RC_STRLEN_CACHE_N];
  static __thread unsigned cache_next;
  int64_t serial = atomic_load(&rc_strlen_serial);
  for (unsigned i = 0; i < RC_STRLEN_CACHE_N; i++) {
    if (cache_ptr[i] == p && cache_serial[i] == serial)
      return cache_len[i];
  }

  rc_rwlock_rdlock(&rc_lock_state);
  RCEntry *e = rc_table_find(p);
  int64_t len = (e != NULL && e->kind == 0) ? e->str_len : -1;
  rc_rwlock_rdunlock(&rc_lock_state);
  int cacheable = len >= 0;
  if (len < 0) {
    if (strlit_lookup(p, &len)) {
      cacheable = 1;
    } else {
      return (int64_t)strlen((const char *)p);
    }
  }
  if (cacheable) {
    unsigned slot = cache_next++ % RC_STRLEN_CACHE_N;
    cache_ptr[slot] = p;
    cache_len[slot] = len;
    cache_serial[slot] = serial;
  }
  return len;
}

// Skink_str_set_len records the logical string length for an RC-managed
// kind-0 allocation whose capacity may be larger than its current text.
// len must leave room for the NUL terminator (len < allocation size).
// Returns 1 on success and 0 for untracked/non-RC/invalid inputs.
int Skink_str_set_len(void *p, int64_t len) {
  if (!p || len < 0)
    return 0;
  rc_rwlock_wrlock(&rc_lock_state);
  RCEntry *e = rc_table_find(p);
  int ok = 0;
  if (e != NULL && e->kind == 0 && len < e->size) {
    e->str_len = len;
    ok = 1;
  }
  rc_rwlock_wrunlock(&rc_lock_state);
  if (ok)
    (void)rc_strlen_serial_next();
  return ok;
}

// Skink_string_length is the stdlib-facing spelling of Skink_str_len. A
// separate symbol lets std/str declare it without colliding with the
// emitter's predeclared Skink_str_len in bootstrap compilers that do not
// yet reserve that runtime name against duplicate extern declarations.
int64_t Skink_string_length(void *p) { return Skink_str_len(p); }

// str_concat_part_len resolves one concatenation input length. The emitter
// supplies nonnegative lengths for compile-time string literals, avoiding
// two locked registry lookups per literal; -1 means the provenance is
// dynamic and the normal logical-length path must be used.
static inline int64_t str_concat_part_len(void *part, int64_t known) {
  return known >= 0 ? known : Skink_str_len(part);
}

// Skink_str_concat_many_lens concatenates count strings into one freshly
// allocated RC string. lens is either NULL or a parallel array whose entries
// are nonnegative compile-time logical byte lengths or -1 for dynamic inputs.
// Dynamic entries are resolved once and cached back into this caller-owned
// scratch array for the copy pass.
// It performs one allocation and one copy per input, avoiding the quadratic
// intermediate copies and temporary objects produced by pairwise
// concatenation. NULL inputs are empty; embedded NUL bytes in logical string
// data are copied.
void *Skink_str_concat_many_lens(int64_t count, void **parts, int64_t *lens) {
  if (count <= 0 || !parts) {
    void *empty = Skink_rc_alloc(1);
    if (empty)
      ((char *)empty)[0] = '\0';
    return empty;
  }
  int64_t total = 0;
  for (int64_t i = 0; i < count; i++) {
    int64_t known = lens ? lens[i] : -1;
    int64_t n = str_concat_part_len(parts[i], known);
    // Cache dynamically resolved lengths in the emitter-owned metadata
    // array so the copy pass does not repeat the same locked registry
    // lookup. No user code can observe or mutate the strings between the
    // two passes of this synchronous runtime call.
    if (lens && known < 0)
      lens[i] = n;
    if (n > INT64_MAX - total - 1)
      return NULL;
    total += n;
  }
  char *out = (char *)Skink_rc_alloc_uninit(total + 1);
  if (!out)
    return NULL;
  char *dst = out;
  for (int64_t i = 0; i < count; i++) {
    const char *src = (const char *)parts[i];
    if (!src)
      continue;
    int64_t known = lens ? lens[i] : -1;
    int64_t n = str_concat_part_len(parts[i], known);
    if (n > 0) {
      memcpy(dst, src, (size_t)n);
      dst += n;
    }
  }
  *dst = '\0';
  return out;
}

// Skink_str_concat_many is the dynamic-length compatibility entry point.
void *Skink_str_concat_many(int64_t count, void **parts) {
  return Skink_str_concat_many_lens(count, parts, NULL);
}

// Skink_str_concat2 is the two-input fast path used by binary string plus.
void *Skink_str_concat2(void *left, void *right) {
  void *parts[2];
  parts[0] = left;
  parts[1] = right;
  return Skink_str_concat_many(2, parts);
}

// rc_string_copy_len allocates a fresh logical string containing exactly
// len bytes from src plus a NUL terminator. The allocation size makes the
// registry's default logical length exactly len.
static char *rc_string_copy_len(const char *src, int64_t len) {
  if (len < 0 || len == INT64_MAX)
    return NULL;
  char *out = (char *)Skink_rc_alloc_uninit(len + 1);
  if (!out)
    return NULL;
  if (len > 0 && src)
    memcpy(out, src, (size_t)len);
  out[len] = '\0';
  return out;
}

// Skink_str_replace implements str.Replace in one bounded C pass. Besides
// avoiding a foreign call for every output byte, it copies unchanged spans
// with memcpy rather than writing them byte-by-byte through the FFI ABI.
// Logical lengths are explicit, so embedded NUL bytes are preserved.
void *Skink_str_replace(void *s, void *oldv, void *newv) {
  const char *src = (const char *)s;
  const char *old = (const char *)oldv;
  const char *repl = (const char *)newv;
  int64_t n = Skink_str_len(s);
  int64_t m = old ? Skink_str_len(oldv) : 0;
  int64_t r = repl ? Skink_str_len(newv) : 0;
  if (!src)
    n = 0;
  if (m <= 0)
    return rc_string_copy_len(src, n);

  int64_t matches = 0;
  for (int64_t scan = 0; scan < n;) {
    if (scan + m <= n && memcmp(src + scan, old, (size_t)m) == 0) {
      matches++;
      scan += m;
    } else {
      scan++;
    }
  }
  // Range-check before multiplying: matches * (r - m) can overflow int64
  // for adversarial multi-GB inputs before the total test ever runs.
  // Negative growth cannot overflow: matches * m <= n because matches do
  // not overlap, so the sum stays within [0, n].
  if (r > m) {
    int64_t growth = r - m;
    if (matches > 0 && growth > (INT64_MAX - 1 - n) / matches)
      return NULL;
  }
  int64_t total = n + matches * (r - m);
  if (total < 0 || total > INT64_MAX - 1)
    return NULL;
  char *out = (char *)Skink_rc_alloc_uninit(total + 1);
  if (!out)
    return NULL;
  char *dst = out;
  int64_t i = 0;
  int64_t span = 0;
  while (i < n) {
    if (i + m <= n && memcmp(src + i, old, (size_t)m) == 0) {
      if (i > span) {
        memcpy(dst, src + span, (size_t)(i - span));
        dst += i - span;
      }
      if (r > 0) {
        memcpy(dst, repl, (size_t)r);
        dst += r;
      }
      i += m;
      span = i;
    } else {
      i++;
    }
  }
  if (n > span) {
    memcpy(dst, src + span, (size_t)(n - span));
    dst += n - span;
  }
  *dst = '\0';
  return out;
}

// Skink_str_join implements str.Join with one allocation and vectorized
// copies. parts is the fat-slice header for []string.
void *Skink_str_join(void *partSlice, void *sepv) {
  int64_t count = Skink_slice_len(partSlice);
  if (count <= 0)
    return rc_string_copy_len("", 0);
  char **parts = (char **)Skink_slice_data(partSlice);
  const char *sep = (const char *)sepv;
  int64_t sepLen = sep ? Skink_str_len(sepv) : 0;
  // Snapshot every part length once. A part may be a BuilderValue alias,
  // and another thread can append to the builder between the sizing pass
  // and the copy pass; re-resolving the length at copy time would then
  // overrun the output allocation. Concat already caches into the
  // emitter-owned lens array for the same reason.
  int64_t lensStack[64];
  int64_t *lens = lensStack;
  if (count > (int64_t)(sizeof(lensStack) / sizeof(lensStack[0]))) {
    lens = (int64_t *)malloc((size_t)count * sizeof(int64_t));
    if (!lens)
      return NULL;
  }
  int64_t total = 0;
  int64_t overflow = 0;
  for (int64_t i = 0; i < count; i++) {
    int64_t n = parts[i] ? Skink_str_len(parts[i]) : 0;
    lens[i] = n;
    if (n > INT64_MAX - 1 - total) {
      overflow = 1;
      break;
    }
    total += n;
    // Add separator cost incrementally with the same checked addition,
    // rather than multiplying sepLen * (count - 1) before any range
    // check — that product can overflow int64 for adversarial inputs.
    if (i > 0 && sepLen > 0) {
      if (sepLen > INT64_MAX - 1 - total) {
        overflow = 1;
        break;
      }
      total += sepLen;
    }
  }
  if (overflow) {
    if (lens != lensStack)
      free(lens);
    return NULL;
  }
  char *out = (char *)Skink_rc_alloc_uninit(total + 1);
  if (!out) {
    if (lens != lensStack)
      free(lens);
    return NULL;
  }
  char *dst = out;
  for (int64_t i = 0; i < count; i++) {
    if (i > 0 && sepLen > 0) {
      memcpy(dst, sep, (size_t)sepLen);
      dst += sepLen;
    }
    int64_t n = lens[i];
    if (n > 0) {
      memcpy(dst, parts[i], (size_t)n);
      dst += n;
    }
  }
  *dst = '\0';
  if (lens != lensStack)
    free(lens);
  return out;
}

// Skink_string_array_dtor releases each string element in a []string backing
// array. The element count is stored in the payload-8 slot by the emitter's
// backing-array convention.
static void Skink_string_array_dtor(void *arr) {
  if (!arr)
    return;
  int64_t count = *(int64_t *)((char *)arr - 8);
  char **items = (char **)arr;
  for (int64_t i = 0; i < count; i++)
    Skink_rc_release(items[i]);
}

// Skink_str_split implements str.Split with exact output sizing, one backing
// array, one allocation per field, and memcmp-based separator scanning. The
// returned fat-slice header owns the backing array; the backing array's
// destructor owns/releases each field string.
void *Skink_str_split(void *s, void *sepv) {
  const char *src = (const char *)s;
  const char *sep = (const char *)sepv;
  int64_t n = src ? Skink_str_len(s) : 0;
  int64_t m = sep ? Skink_str_len(sepv) : 0;
  int64_t count = 1;
  if (m > 0) {
    for (int64_t scan = 0; scan <= n - m;) {
      if (memcmp(src + scan, sep, (size_t)m) == 0) {
        count++;
        scan += m;
      } else {
        scan++;
      }
    }
  }
  if ((uint64_t)count > (uint64_t)INT64_MAX / (uint64_t)sizeof(char *))
    return NULL;
  int64_t bytes = count * (int64_t)sizeof(char *);
  char **backing = (char **)Skink_rc_alloc_typed(bytes, Skink_string_array_dtor);
  if (!backing)
    return NULL;
  *(int64_t *)((char *)backing - 8) = count;

  int64_t out = 0;
  if (m == 0) {
    backing[out++] = rc_string_copy_len(src, n);
  } else {
    int64_t start = 0;
    for (int64_t i = 0; i <= n - m;) {
      if (memcmp(src + i, sep, (size_t)m) == 0) {
        backing[out++] = rc_string_copy_len(src + start, i - start);
        i += m;
        start = i;
      } else {
        i++;
      }
    }
    backing[out++] = rc_string_copy_len(src + start, n - start);
  }
  if (out != count) {
    Skink_rc_release(backing);
    return NULL;
  }
  return Skink_slice_hdr(backing, count, count, backing);
}

// skink_format_i64_negative formats a negative-or-zero working value as
// decimal into a freshly allocated exact-size RC string. Negative accumulation
// avoids undefined overflow for INT64_MIN; pass negativeSign when the original
// value was negative (including when the working value is zero only for the
// input zero fast path, which is handled by the caller).
static char *skink_format_i64_negative(int64_t negativeValue, int negativeSign) {
  int64_t tmp = negativeValue;
  int64_t len = negativeSign ? 1 : 0;
  do {
    len++;
    tmp /= 10;
  } while (tmp < 0);
  char *out = (char *)Skink_rc_alloc_uninit(len + 1);
  if (!out)
    return NULL;
  out[len] = '\0';
  int64_t pos = len - 1;
  int64_t val = negativeValue;
  do {
    int digit = (int)(0 - (val % 10));
    out[pos--] = (char)('0' + digit);
    val /= 10;
  } while (val < 0);
  if (negativeSign)
    out[0] = '-';
  return out;
}

// Skink_itoa32 formats a Skink int as one exact-size owned RC string.
void *Skink_itoa32(int32_t n) {
  if (n == 0) {
    char *out = (char *)Skink_rc_alloc_uninit(2);
    if (out) {
      out[0] = '0';
      out[1] = '\0';
    }
    return out;
  }
  int negative = n < 0;
  int64_t v = n;
  if (!negative)
    v = -v;
  return skink_format_i64_negative(v, negative);
}

// Skink_itoa64 formats a Skink int64 as one exact-size owned RC string.
void *Skink_itoa64(int64_t n) {
  if (n == 0) {
    char *out = (char *)Skink_rc_alloc_uninit(2);
    if (out) {
      out[0] = '0';
      out[1] = '\0';
    }
    return out;
  }
  int negative = n < 0;
  int64_t v = negative ? n : -n;
  return skink_format_i64_negative(v, negative);
}


static const char skink_b64_alphabet[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
static uint16_t skink_b64_pairs[4096];
static pthread_once_t skink_b64_pairs_once = PTHREAD_ONCE_INIT;

static void skink_b64_init_pairs(void) {
  for (int i = 0; i < 4096; i++) {
    uint16_t v = 0;
    unsigned char *bytes = (unsigned char *)&v;
    bytes[0] = (unsigned char)skink_b64_alphabet[i >> 6];
    bytes[1] = (unsigned char)skink_b64_alphabet[i & 63];
    skink_b64_pairs[i] = v;
  }
}

// Skink_base64_encode encodes length bytes using the RFC 4648 standard
// alphabet into one freshly allocated, NUL-terminated RC string. The input
// is binary-safe because its length is explicit; embedded NUL bytes are
// encoded like any other byte. Keeping this bounded serializer in the C
// runtime avoids per-byte FFI boundary crossings in the standard library.
void *Skink_base64_encode(const void *data, int64_t length) {
  const char *alphabet = skink_b64_alphabet;
  pthread_once(&skink_b64_pairs_once, skink_b64_init_pairs);
  if (!data || length <= 0)
    return NULL;
  if (length > (INT64_MAX / 4) * 3 - 2)
    return NULL;
  int64_t outlen = ((length + 2) / 3) * 4;
  char *out = (char *)Skink_rc_alloc_uninit(outlen + 1);
  if (!out)
    return NULL;
  const unsigned char *in = (const unsigned char *)data;
  char *dst = out;
  int64_t full = length - (length % 3);
  for (int64_t i = 0; i < full; i += 3) {
    unsigned a = in[i];
    unsigned b = in[i + 1];
    unsigned c = in[i + 2];
    memcpy(dst, &skink_b64_pairs[(a << 4) | (b >> 4)], 2);
    memcpy(dst + 2, &skink_b64_pairs[((b & 15) << 8) | c], 2);
    dst += 4;
  }
  if (full < length) {
    unsigned a = in[full];
    unsigned b = (full + 1 < length) ? in[full + 1] : 0;
    *dst++ = alphabet[a >> 2];
    *dst++ = alphabet[((a & 3) << 4) | (b >> 4)];
    *dst++ = (full + 1 < length) ? alphabet[(b & 15) << 2] : '=';
    *dst++ = '=';
  }
  *dst = '\0';
  return out;
}


// Skink_json_escape_len returns the exact byte length of the quoted JSON
// string literal that Skink_json_escape_write would produce for src.
int64_t Skink_json_escape_len(const void *src, int64_t len) {
  if (!src || len < 0)
    return 0;
  const unsigned char *in = (const unsigned char *)src;
  int64_t n = 2;
  for (int64_t i = 0; i < len; i++) {
    unsigned char c = in[i];
    if (c == '"' || c == '\\' || c == '\b' || c == '\f' || c == '\n' ||
        c == '\r' || c == '\t')
      n += 2;
    else
      n++;
  }
  return n;
}

// Skink_json_escape_write writes one quoted JSON string literal for the
// explicit-length input at dst and returns the number of bytes written.
// This mirrors std/json's historical escape set exactly: quotes, backslashes,
// and the named ASCII control escapes are expanded; other bytes are copied.
int64_t Skink_json_escape_write(void *dst, const void *src, int64_t len) {
  if (!dst || !src || len < 0)
    return 0;
  const unsigned char *in = (const unsigned char *)src;
  unsigned char *out = (unsigned char *)dst;
  unsigned char *start = out;
  *out++ = '"';
  for (int64_t i = 0; i < len; i++) {
    unsigned char c = in[i];
    const char *esc = NULL;
    switch (c) {
    case '"': esc = "\\\""; break;
    case '\\': esc = "\\\\"; break;
    case '\b': esc = "\\b"; break;
    case '\f': esc = "\\f"; break;
    case '\n': esc = "\\n"; break;
    case '\r': esc = "\\r"; break;
    case '\t': esc = "\\t"; break;
    default: break;
    }
    if (esc) {
      out[0] = (unsigned char)esc[0];
      out[1] = (unsigned char)esc[1];
      out += 2;
    } else {
      *out++ = c;
    }
  }
  *out++ = '"';
  return (int64_t)(out - start);
}

// Skink_html_escape_len returns the exact byte length of the HTML-escaped
// text that Skink_html_escape_write would produce for src.
int64_t Skink_html_escape_len(const void *src, int64_t len) {
  if (!src || len < 0)
    return 0;
  const unsigned char *in = (const unsigned char *)src;
  int64_t n = 0;
  for (int64_t i = 0; i < len; i++) {
    switch (in[i]) {
    case '<':
    case '>': n += 4; break;
    case '&': n += 5; break;
    case '"': n += 6; break;
    default: n++; break;
    }
  }
  return n;
}

// Skink_html_escape_write writes HTML-escaped text (without surrounding
// quotes) for the explicit-length input at dst and returns bytes written.
// It mirrors std/web/tmpl's entity set: <, >, &, and double quote.
int64_t Skink_html_escape_write(void *dst, const void *src, int64_t len) {
  if (!dst || !src || len < 0)
    return 0;
  const unsigned char *in = (const unsigned char *)src;
  unsigned char *out = (unsigned char *)dst;
  unsigned char *start = out;
  for (int64_t i = 0; i < len; i++) {
    unsigned char c = in[i];
    const char *ent = NULL;
    int n = 0;
    switch (c) {
    case '<': ent = "&lt;"; n = 4; break;
    case '>': ent = "&gt;"; n = 4; break;
    case '&': ent = "&amp;"; n = 5; break;
    case '"': ent = "&quot;"; n = 6; break;
    default: break;
    }
    if (ent) {
      memcpy(out, ent, (size_t)n);
      out += n;
    } else {
      *out++ = c;
    }
  }
  return (int64_t)(out - start);
}

// Skink_mem_write_byte stores one byte at ptr+idx WITHOUT the string
// bounds check. Internal stdlib API for building byte buffers that are
// not yet NUL-terminated: the caller guarantees ptr has at least idx+1
// allocated bytes (e.g. a freshly Skink_mem_alloc'd buffer whose
// terminator byte is written at index size-1, which the semantic string
// length — size-1 — would reject; comp_error.md #149). Never use on
// untrusted/arbitrary pointers.
void Skink_mem_write_byte(void *ptr, int64_t idx, int val) {
  if (!ptr || idx < 0)
    return;
  ((char *)ptr)[idx] = (char)val;
}

// Skink_mem_byte reads one byte at ptr+idx WITHOUT the string bounds
// check — counterpart of Skink_mem_write_byte for buffers that are not
// yet NUL-terminated (a strlen-based length on an uninitialized raw
// buffer is garbage, so indexed reads on them cannot be bounds-checked
// meaningfully; comp_error.md #149). Caller guarantees idx < allocated
// size.
int Skink_mem_byte(void *ptr, int64_t idx) {
  if (!ptr || idx < 0)
    return 0;
  return (int)((unsigned char *)ptr)[idx];
}

// Skink_rc_capacity returns the byte capacity recorded in the RC table for
// a kind-0 block — e.g. the grown size after Skink_slice_ensure reallocates
// a slice backing array. Untracked/foreign pointers yield 0.
int64_t Skink_rc_capacity(void *ptr) {
  if (!ptr)
    return 0;
  rc_rwlock_rdlock(&rc_lock_state);
  RCEntry *e = rc_table_find(ptr);
  int64_t sz = (e != NULL && e->kind == 0) ? e->size : 0;
  rc_rwlock_rdunlock(&rc_lock_state);
  return sz;
}

// Skink_slice_wrap_raw wraps foreign (non-RC) storage in a slice header —
// e.g. argv. The header's base is NULL so nothing is ever freed.
void *Skink_slice_wrap_raw(void *data, int64_t len, int64_t cap) {
  return Skink_slice_hdr(data, len, cap, NULL);
}

// Skink_str_from_slice materializes a byte slice ([]uint8/[]int8) as a
// NUL-terminated RC string: alloc len+1, copy h->data, append 0. A slice
// header is not itself a string — the data it wraps is not NUL-terminated
// in general — so string(b) must copy. NULL slice yields NULL.
void *Skink_str_from_slice(void *h) {
  if (!h)
    return NULL;
  int64_t n = Skink_slice_len(h);
  char *d = (char *)Skink_slice_data(h);
  char *s = (char *)Skink_rc_alloc(n + 1);
  if (!s)
    return NULL;
  if (n > 0 && d)
    memcpy(s, d, (size_t)n);
  s[n] = '\0';
  return s;
}

// Skink_rc_live_bytes returns the total bytes currently allocated by the RC runtime.
int64_t Skink_rc_live_bytes(void) { return atomic_load(&rc_live_bytes); }

// Skink_rc_peak_bytes returns the maximum bytes ever allocated by the RC runtime.
int64_t Skink_rc_peak_bytes(void) { return atomic_load(&rc_peak_bytes); }

// Skink_rc_live_objects returns the number of RC-managed objects currently alive.
int64_t Skink_rc_live_objects(void) { return atomic_load(&rc_live_objects); }

// Skink_rc_debug_count_size counts live kind-0 objects with the exact
// payload size. It is a diagnostic oracle for ownership regressions; it is
// not used by generated code and performs a locked registry scan only when
// explicitly called.
int64_t Skink_rc_debug_count_size(int64_t payload_size) {
  int64_t count = 0;
  rc_rwlock_rdlock(&rc_lock_state);
  if (rc_table != NULL) {
    for (size_t i = 0; i < rc_table_cap; i++) {
      RCEntry *e = &rc_table[i];
      if (e->key != NULL && e->kind == 0 && e->size == payload_size) {
        RCHeader *h = (RCHeader *)((char *)e->key - RC_PREFIX_SIZE);
        if (atomic_load(&h->count) > 0)
          count++;
      }
    }
  }
  rc_rwlock_rdunlock(&rc_lock_state);
  return count;
}

// === Weak References ===
//
// A weak reference is a small RC-managed object (kind 0, allocated with
// Skink_rc_alloc_typed and Skink_weakref_dtor) whose single payload word
// holds the RAW pointer of its target — no retain is ever taken on the
// target, so the weak reference does not keep it alive.  Every (target,
// weakref) pair is registered in a global weak table so the release path
// can zero the payload word of every weakref naming a target whose
// refcount reaches zero.
//
// Zeroing hook ordering: rc_weak_zero_target_locked runs inside the SAME
// rc_lock write-side critical section in rc_release_locked that stores
// count = 0 and removes the registry entry — strictly BEFORE the object's
// destructor runs (destructors execute outside the lock in Skink_rc_release)
// and therefore before any cascade can free the memory.  Because the
// zeroing, the count transition, and the registry removal are atomic with
// respect to any Skink_weak_get critical section (read lock), an upgrade
// can never observe a half-dead target: either the registry lookup still
// finds the entry with count > 0 and the weakref slot still names the
// target — in which case no death critical section has begun and the
// retain inside the lock keeps it alive — or the slot is NULL / the entry
// is gone and the upgrade returns NULL.
//
// Lock ordering: every weak-table mutation happens entirely inside an
// rc_lock critical section.  Skink_weakref_dtor runs outside rc_lock
// (destructors always do) and acquires the write lock itself to unlink its
// node; it never holds any other lock first, so no lock-order inversion
// is possible.
//
// The retire-quarantine (rc_retire) additionally prevents the ABA reuse of
// a dead target's address for the length of the quarantine, closing the
// theoretical window where an upgrade validates a recycled address.

#define RC_WEAK_BUCKETS 64

// RCWeakNode links one weakref payload to its target in a bucket chain.
typedef struct RCWeakNode {
  void *target;
  void *weakref; // payload pointer of the weakref object
  struct RCWeakNode *next;
} RCWeakNode;

// rc_weak_buckets is the global weak table: target pointer hash bucket ->
// chain of (target, weakref) nodes.  All accesses under rc_lock.
static RCWeakNode *rc_weak_buckets[RC_WEAK_BUCKETS];

// rc_weak_hash maps a target pointer to its bucket index.
static inline size_t rc_weak_hash(void *target) {
  uint64_t h = ((uint64_t)(uintptr_t)target >> 3) * 0x9E3779B97F4A7C15ULL;
  return (size_t)(h & (uint64_t)(RC_WEAK_BUCKETS - 1));
}

// rc_weak_slot returns a pointer to the weakref's atomic target word.
// The pointed-to type must be platform-dependent: the POSIX path uses C11
// stdatomic, whose functions require _Atomic-qualified objects, while the
// Windows shim forwards to __atomic builtins, which REJECT _Atomic-
// qualified pointees on strict targets (llvm-mingw clang errors with
// "address argument to atomic operation must be a pointer to integer,
// pointer or supported floating point type"). On Windows the builtins
// themselves carry the atomicity, so the plain pointer type is correct.
#if defined(_WIN32) || defined(__MINGW32__)
static inline void **rc_weak_slot(void *weakref) {
  return (void **)weakref;
}
#else
static inline _Atomic(void *) *rc_weak_slot(void *weakref) {
  return (_Atomic(void *) *)weakref;
}
#endif

// rc_weak_zero_target_locked zeroes the payload slot of every weakref
// targeting `target` and unlinks their nodes.  Must be called with the
// rc_lock write lock held, from the same critical section that finalizes
// the target's death (see the ordering proof above).
static void rc_weak_zero_target_locked(void *target) {
  size_t b = rc_weak_hash(target);
  RCWeakNode **pp = &rc_weak_buckets[b];
  while (*pp) {
    if ((*pp)->target == target) {
      RCWeakNode *dead = *pp;
      atomic_store(rc_weak_slot(dead->weakref), (void *)NULL);
      *pp = dead->next;
      free(dead);
      atomic_fetch_sub(&rc_weak_live_count, 1);
    } else {
      pp = &(*pp)->next;
    }
  }
}

// Skink_weakref_dtor unregisters a dying weakref from the weak table.
// Runs outside rc_lock (standard destructor contract) and re-acquires the
// write lock.  If the target died first, the zeroing pass already unlinked
// the node AND stored NULL into this payload — reading the slot before
// taking the lock is safe because the word is atomic and the payload is
// still valid memory (the pending-free list keeps the raw block rooted
// until free() completes after this destructor returns).
void Skink_weakref_dtor(void *w) {
  if (!w)
    return;
  void *target = atomic_load(rc_weak_slot(w));
  if (!target)
    return; // target died first; node already unlinked by the zeroing pass
  rc_rwlock_wrlock(&rc_lock_state);
  size_t b = rc_weak_hash(target);
  RCWeakNode **pp = &rc_weak_buckets[b];
  while (*pp) {
    if ((*pp)->weakref == w) {
      RCWeakNode *dead = *pp;
      *pp = dead->next;
      free(dead);
      atomic_fetch_sub(&rc_weak_live_count, 1);
      break;
    }
    pp = &(*pp)->next;
  }
  rc_rwlock_wrunlock(&rc_lock_state);
}

// Skink_weak_make creates a weak reference to target, which must be an
// RC-managed (kind 0) object — heap structs, boxed values, slice headers,
// closure environments.  The weakref does NOT retain the target.  Returns
// the RC-managed weakref object (owned reference, count 1), or NULL for a
// NULL target or allocation failure.  Weakrefs to non-RC memory are
// meaningless and return NULL.
void *Skink_weak_make(void *target) {
  if (!target)
    return NULL;
  // Validate AND retain in one read-side critical section. Death is
  // finalized in a write-side critical section, so if the count is positive
  // here the increment provably lands on a live object — and once it lands,
  // the target cannot die until this thread releases that reference. The
  // strong reference is held across the whole allocate-and-link window:
  // without it the last concurrent release could finalize the target before
  // the node is linked, the exact-size reuse pool could hand the memory to a
  // new object of the same size/destructor class, and the weak node would
  // then link against — and later upgrade to — the WRONG object.
  rc_rwlock_rdlock(&rc_lock_state);
  RCEntry *te = rc_table_find(target);
  int ok = 0;
  if (te != NULL && te->kind == 0) {
    RCHeader *h = (RCHeader *)((char *)target - RC_PREFIX_SIZE);
    if (atomic_load(&h->count) > 0) {
      atomic_fetch_add(&h->count, 1);
      ok = 1;
    }
  }
  rc_rwlock_rdunlock(&rc_lock_state);
  if (!ok)
    return NULL;
  void *w = Skink_rc_alloc_typed((int64_t)sizeof(void *), Skink_weakref_dtor);
  if (!w) {
    Skink_rc_release(target);
    return NULL;
  }
  atomic_store(rc_weak_slot(w), target);
  RCWeakNode *n = (RCWeakNode *)malloc(sizeof(RCWeakNode));
  if (!n) {
    // Without the registry node the weakref can never be zeroed — it would
    // dangle.  Fail the creation instead of handing out a broken weakref.
    Skink_rc_release(w);
    Skink_rc_release(target);
    return NULL;
  }
  n->target = target;
  n->weakref = w;
  rc_rwlock_wrlock(&rc_lock_state);
  size_t b = rc_weak_hash(target);
  n->next = rc_weak_buckets[b];
  rc_weak_buckets[b] = n;
  atomic_fetch_add(&rc_weak_live_count, 1);
  rc_rwlock_wrunlock(&rc_lock_state);
  Skink_rc_release(target);
  return w;
}

// Skink_weak_get upgrades a weak reference to a strong one.  Returns the
// target with one reference RETAINED for the caller (inside the critical
// section, before any concurrent release can finalize the object), or NULL
// if the target has already died or w is not a weakref.
//
// Correctness proof for the validation: the target's death is finalized in
// exactly one rc_lock write-side critical section which (a) stores count 0,
// (b) zeroes every weakref slot naming it, and (c) removes its registry
// entry — atomically with respect to this read-side critical section.  If
// we observe, inside the lock, that the registry entry is present with
// count > 0 AND the weakref slot still equals the target, then no death
// critical section for the target has run (it would have zeroed the slot)
// and none can run concurrently (the write lock excludes us), so the
// retain lands on a live object.  The slot comparison is stable inside
// the critical section because the only write to it happens under the
// write lock.
void *Skink_weak_get(void *w) {
  if (!w)
    return NULL;
  void *ret = NULL;
  rc_rwlock_rdlock(&rc_lock_state);
  RCEntry *we = rc_table_find(w);
  if (we != NULL && we->kind == 0 && we->dtor == Skink_weakref_dtor) {
    void *target = atomic_load(rc_weak_slot(w));
    if (target) {
      RCEntry *te = rc_table_find(target);
      if (te != NULL && te->kind == 0) {
        RCHeader *h = (RCHeader *)((char *)target - RC_PREFIX_SIZE);
        if (atomic_load(&h->count) > 0 &&
            atomic_load(rc_weak_slot(w)) == target) {
          atomic_fetch_add(&h->count, 1);
          ret = target;
        }
      }
    }
  }
  rc_rwlock_rdunlock(&rc_lock_state);
  return ret;
}

// === Reference Graph Reconstruction (shared by detector and collector) ===
//
// Because rc_table records every live kind-0 RC payload pointer along with
// its byte size and destructor, we can reconstruct the exact directed
// reference graph among live composite RC objects (those with dtor != NULL,
// i.e. heap structs, boxed variables, slice headers, typed slice backing
// arrays, template boxes, weakrefs, and closure environments).
//
// Both the Tarjan cycle detector and the mark-and-sweep cycle collector
// consume graphs built by rc_graph_build so the two can never diverge in
// what counts as a vertex or an edge:
//
//   vertices: every live registered kind-0 object with a non-NULL destructor.
//   edges:    pointer-sized words of the payload that exactly equal another
//             vertex's key, EXCEPT:
//               - slice headers contribute only `base` (`data` is an alias),
//               - template boxes contribute only slot 0 (rest are code ptrs),
//               - weakrefs contribute NO edges (slot 0 is a weak raw target).
//   rcs[]:    refcount snapshot per vertex.
//   in_deg[]: number of in-edges found within the vertex set.
//   xroots[]: vertex indices externally rooted by live kind-3 slice views
//             (legacy ABI entries; nothing creates them any more, but a
//             live view's backing must never be treated as garbage).

// RCGraph is a snapshot of the object reference graph among live vertices.
typedef struct {
  int n;              // vertex count
  void **keys;        // payload pointer per vertex
  int64_t *sizes;     // registry byte size per vertex
  SkinkDtor *dtors;   // destructor per vertex
  int64_t *rcs;       // refcount snapshot per vertex
  int64_t *in_deg;    // in-edge count per vertex
  int *self_loop;     // 1 if vertex has an edge to itself
  int *edge_head;     // adjacency list heads (index into edge_to/edge_next)
  int *edge_to;       // edge targets (vertex indices)
  int *edge_next;     // next edge index in adjacency list
  int edge_cnt;       // number of edges
  int *xroots;        // vertex indices externally rooted by kind-3 views
  int xroot_cnt;      // number of entries in xroots
} RCGraph;

static int rc_find_vertex_idx(void **keys, int *bucket_head, int *bucket_next,
                              int mask, void *ptr) {
  if (!ptr)
    return -1;
  uint64_t h = ((uint64_t)(uintptr_t)ptr >> 3) * 0x9E3779B97F4A7C15ULL;
  int b = (int)(h & (uint64_t)mask);
  for (int idx = bucket_head[b]; idx != -1; idx = bucket_next[idx]) {
    if (keys[idx] == ptr)
      return idx;
  }
  return -1;
}

// rc_graph_free releases all memory held by a graph snapshot.
static void rc_graph_free(RCGraph *g) {
  free(g->keys);
  free(g->sizes);
  free(g->dtors);
  free(g->rcs);
  free(g->in_deg);
  free(g->self_loop);
  free(g->edge_head);
  free(g->edge_to);
  free(g->edge_next);
  free(g->xroots);
  memset(g, 0, sizeof(*g));
}

// rc_graph_reserve_edge grows the parallel edge arrays without losing the
// old allocation when either realloc fails.  The capacity is only updated
// after both arrays are known to be large enough; if exactly one realloc
// succeeds, keeping the old capacity is still safe because the other array
// is larger than needed rather than smaller.
static int rc_graph_reserve_edge(int **edge_to, int **edge_next, int *edge_cap,
                                 int needed) {
  if (needed < *edge_cap)
    return 1;
  int new_cap = *edge_cap * 2;
  while (new_cap <= needed)
    new_cap *= 2;
  int *new_to = (int *)realloc(*edge_to, (size_t)new_cap * sizeof(int));
  int *new_next = (int *)realloc(*edge_next, (size_t)new_cap * sizeof(int));
  if (new_to)
    *edge_to = new_to;
  if (new_next)
    *edge_next = new_next;
  if (!new_to || !new_next)
    return 0;
  *edge_cap = new_cap;
  return 1;
}

// rc_graph_build snapshots the live object graph.  Returns 1 on success
// (g->n may still be 0, meaning no vertices exist), 0 on allocation
// failure.  On success the caller must rc_graph_free.  Takes the rc_lock
// read lock internally; MUST be called without any rc_lock held.
static int rc_graph_build(RCGraph *g) {
  memset(g, 0, sizeof(*g));
  rc_rwlock_rdlock(&rc_lock_state);
  if (!rc_table || rc_table_cap == 0) {
    rc_rwlock_rdunlock(&rc_lock_state);
    return 1;
  }

  int n = 0;
  for (size_t i = 0; i < rc_table_cap; i++) {
    if (rc_table[i].key != NULL && rc_table[i].kind == 0 &&
        rc_table[i].dtor != NULL) {
      // Exact-size reuse keeps dead pooled blocks registered so their
      // identity can be recycled without mutating the table. They are not
      // graph vertices while count == 0: their payloads contain stale
      // references owned by the previous incarnation, and treating those
      // bytes as live edges corrupts both root and in-degree accounting.
      RCHeader *hdr = (RCHeader *)((char *)rc_table[i].key - RC_PREFIX_SIZE);
      if (atomic_load(&hdr->count) > 0)
        n++;
    }
  }
  if (n == 0) {
    rc_rwlock_rdunlock(&rc_lock_state);
    return 1;
  }

  int hash_cap = 16;
  while (hash_cap < n * 2)
    hash_cap <<= 1;
  int hash_mask = hash_cap - 1;

  void **keys = (void **)calloc((size_t)n, sizeof(void *));
  int64_t *sizes = (int64_t *)calloc((size_t)n, sizeof(int64_t));
  SkinkDtor *dtors = (SkinkDtor *)calloc((size_t)n, sizeof(SkinkDtor));
  int64_t *rcs = (int64_t *)calloc((size_t)n, sizeof(int64_t));
  int *bucket_head = (int *)malloc((size_t)hash_cap * sizeof(int));
  int *bucket_next = (int *)malloc((size_t)n * sizeof(int));
  int *xroots = (int *)malloc((size_t)n * sizeof(int));
  if (!keys || !sizes || !dtors || !rcs || !bucket_head || !bucket_next ||
      !xroots) {
    rc_rwlock_rdunlock(&rc_lock_state);
    free(keys);
    free(sizes);
    free(dtors);
    free(rcs);
    free(bucket_head);
    free(bucket_next);
    free(xroots);
    return 0;
  }
  memset(bucket_head, -1, (size_t)hash_cap * sizeof(int));

  int idx = 0;
  for (size_t i = 0; i < rc_table_cap; i++) {
    if (rc_table[i].key != NULL && rc_table[i].kind == 0 &&
        rc_table[i].dtor != NULL) {
      void *k = rc_table[i].key;
      RCHeader *hdr = (RCHeader *)((char *)k - RC_PREFIX_SIZE);
      int64_t live_count = atomic_load(&hdr->count);
      if (live_count <= 0)
        continue;
      keys[idx] = k;
      sizes[idx] = rc_table[i].size;
      dtors[idx] = rc_table[i].dtor;
      rcs[idx] = live_count;
      uint64_t h = ((uint64_t)(uintptr_t)k >> 3) * 0x9E3779B97F4A7C15ULL;
      int b = (int)(h & (uint64_t)hash_mask);
      bucket_next[idx] = bucket_head[b];
      bucket_head[b] = idx;
      idx++;
    }
  }

  // Kind-3 slice views (legacy thin-slice ABI — no longer created, but the
  // registry still honours them): a live view externally roots its backing
  // array, exactly as the backing's owning reference implies.  Record every
  // such backing vertex as an extra root.
  int xroot_cnt = 0;
  for (size_t i = 0; i < rc_table_cap; i++) {
    if (rc_table[i].key != NULL && rc_table[i].kind == 3 &&
        atomic_load(&rc_table[i].refs) > 0 && rc_table[i].view_base) {
      int v = rc_find_vertex_idx(keys, bucket_head, bucket_next, hash_mask,
                                 rc_table[i].view_base);
      if (v >= 0 && xroot_cnt < n)
        xroots[xroot_cnt++] = v;
    }
  }

  int edge_cap = n * 4 + 16;
  int edge_cnt = 0;
  int *edge_head = (int *)malloc((size_t)n * sizeof(int));
  int *edge_to = (int *)malloc((size_t)edge_cap * sizeof(int));
  int *edge_next = (int *)malloc((size_t)edge_cap * sizeof(int));
  int64_t *in_deg = (int64_t *)calloc((size_t)n, sizeof(int64_t));
  int *self_loop = (int *)calloc((size_t)n, sizeof(int));
  if (!edge_head || !edge_to || !edge_next || !in_deg || !self_loop) {
    rc_rwlock_rdunlock(&rc_lock_state);
    free(keys);
    free(sizes);
    free(dtors);
    free(rcs);
    free(bucket_head);
    free(bucket_next);
    free(xroots);
    free(edge_head);
    free(edge_to);
    free(edge_next);
    free(in_deg);
    free(self_loop);
    return 0;
  }
  memset(edge_head, -1, (size_t)n * sizeof(int));

  int edge_oom = 0;
  for (int u = 0; u < n && !edge_oom; u++) {
    void *k = keys[u];
    int64_t sz = sizes[u];
    SkinkDtor dtor = dtors[u];
    if (dtor == Skink_weakref_dtor) {
      // Weakref: slot 0 is a WEAK raw target — no retain is held, so it
      // must not contribute an edge; treating it as strong would both
      // hide collectible cycles and corrupt the in-degree accounting the
      // collector's root rule relies on.
      continue;
    }
    if (dtor == Skink_slicehdr_dtor) {
      // Slice header: only `base` owns an RC reference (`data` is an alias).
      SkinkSliceHdr *sh = (SkinkSliceHdr *)k;
      int v = rc_find_vertex_idx(keys, bucket_head, bucket_next, hash_mask,
                                 sh->base);
      if (v >= 0) {
        if (!rc_graph_reserve_edge(&edge_to, &edge_next, &edge_cap, edge_cnt)) {
          edge_oom = 1;
          break;
        }
        edge_to[edge_cnt] = v;
        edge_next[edge_cnt] = edge_head[u];
        edge_head[u] = edge_cnt++;
        in_deg[v]++;
        if (u == v)
          self_loop[u] = 1;
      }
      continue;
    }
    if (dtor == Skink_template_box_dtor) {
      // Template box: only slot 0 is the boxed data pointer; remaining slots
      // are function pointers.
      sz = (int64_t)sizeof(void *);
    }
    int64_t words = sz / (int64_t)sizeof(void *);
    void **slots = (void **)k;
    for (int64_t w = 0; w < words; w++) {
      int v = rc_find_vertex_idx(keys, bucket_head, bucket_next, hash_mask,
                                 slots[w]);
      if (v >= 0) {
        if (!rc_graph_reserve_edge(&edge_to, &edge_next, &edge_cap, edge_cnt)) {
          edge_oom = 1;
          break;
        }
        edge_to[edge_cnt] = v;
        edge_next[edge_cnt] = edge_head[u];
        edge_head[u] = edge_cnt++;
        in_deg[v]++;
        if (u == v)
          self_loop[u] = 1;
      }
    }
  }
  rc_rwlock_rdunlock(&rc_lock_state);
  free(bucket_head);
  free(bucket_next);

  if (edge_oom) {
    free(keys);
    free(sizes);
    free(dtors);
    free(rcs);
    free(xroots);
    free(edge_head);
    free(edge_to);
    free(edge_next);
    free(in_deg);
    free(self_loop);
    return 0;
  }

  g->n = n;
  g->keys = keys;
  g->sizes = sizes;
  g->dtors = dtors;
  g->rcs = rcs;
  g->in_deg = in_deg;
  g->self_loop = self_loop;
  g->edge_head = edge_head;
  g->edge_to = edge_to;
  g->edge_next = edge_next;
  g->edge_cnt = edge_cnt;
  g->xroots = xroots;
  g->xroot_cnt = xroot_cnt;
  return 1;
}

// === Debug-Mode Reference Cycle Detection ===
//
// Tarjan's strongly-connected-components algorithm over the snapshot graph
// in O(V + E) time.  Any SCC with > 1 vertex, or 1 vertex with a
// self-edge, is a live reference cycle that pure reference counting will
// never reclaim unless broken (or collected via Skink_rc_collect_cycles).

static int64_t rc_scan_cycles_impl(int report) {
  RCGraph g;
  if (!rc_graph_build(&g)) {
    if (report)
      fprintf(stderr, "[skink-rc] cycle detector: graph build failed\n");
    return 0;
  }
  int n = g.n;
  if (n == 0) {
    if (report)
      fprintf(stderr, "[skink-rc] cycle detector: 0 cyclic objects found\n");
    rc_graph_free(&g);
    return 0;
  }
  void **keys = g.keys;
  int64_t *sizes = g.sizes;
  int64_t *rcs = g.rcs;
  int64_t *in_deg = g.in_deg;
  int *self_loop = g.self_loop;
  int *edge_head = g.edge_head;
  int *edge_to = g.edge_to;
  int *edge_next = g.edge_next;

  // Iterative Tarjan SCC over (n, edge_head, edge_to, edge_next).
  int *disc = (int *)malloc((size_t)n * sizeof(int));
  int *low = (int *)malloc((size_t)n * sizeof(int));
  int *on_stack = (int *)calloc((size_t)n, sizeof(int));
  int *scc_stack = (int *)malloc((size_t)n * sizeof(int));
  int *dfs_node = (int *)malloc((size_t)n * sizeof(int));
  int *dfs_edge = (int *)malloc((size_t)n * sizeof(int));
  int *dfs_parent = (int *)malloc((size_t)n * sizeof(int));
  if (!disc || !low || !on_stack || !scc_stack || !dfs_node || !dfs_edge ||
      !dfs_parent) {
    free(disc);
    free(low);
    free(on_stack);
    free(scc_stack);
    free(dfs_node);
    free(dfs_edge);
    free(dfs_parent);
    rc_graph_free(&g);
    return 0;
  }
  memset(disc, -1, (size_t)n * sizeof(int));

  int timer = 0;
  int scc_top = 0;
  int64_t cyclic_groups = 0;
  int64_t cyclic_objects = 0;
  int64_t cyclic_bytes = 0;

  for (int root = 0; root < n; root++) {
    if (disc[root] != -1)
      continue;
    int dtop = 0;
    disc[root] = low[root] = timer++;
    scc_stack[scc_top++] = root;
    on_stack[root] = 1;
    dfs_node[dtop] = root;
    dfs_edge[dtop] = edge_head[root];
    dfs_parent[dtop] = -1;
    dtop++;

    while (dtop > 0) {
      int u = dfs_node[dtop - 1];
      int e = dfs_edge[dtop - 1];
      if (e != -1) {
        dfs_edge[dtop - 1] = edge_next[e];
        int v = edge_to[e];
        if (disc[v] == -1) {
          disc[v] = low[v] = timer++;
          scc_stack[scc_top++] = v;
          on_stack[v] = 1;
          dfs_node[dtop] = v;
          dfs_edge[dtop] = edge_head[v];
          dfs_parent[dtop] = u;
          dtop++;
        } else if (on_stack[v]) {
          if (disc[v] < low[u])
            low[u] = disc[v];
        }
      } else {
        int p = dfs_parent[dtop - 1];
        dtop--;
        if (p != -1 && low[u] < low[p])
          low[p] = low[u];
        if (low[u] == disc[u]) {
          // Pop SCC rooted at u.
          int scc_start = scc_top;
          while (scc_top > 0) {
            int w = scc_stack[--scc_top];
            on_stack[w] = 0;
            if (w == u)
              break;
          }
          int scc_len = scc_start - scc_top;
          int is_cycle = (scc_len > 1) || (scc_len == 1 && self_loop[u]);
          if (is_cycle) {
            cyclic_groups++;
            cyclic_objects += scc_len;
            int64_t grp_bytes = 0;
            int all_internal = 1;
            for (int k = scc_top; k < scc_start; k++) {
              int m = scc_stack[k];
              grp_bytes += sizes[m];
              if (rcs[m] > in_deg[m])
                all_internal = 0;
            }
            cyclic_bytes += grp_bytes;
            if (report) {
              fprintf(stderr,
                      "  cycle #%lld: %d object(s), %lld bytes (%s)\n",
                      (long long)cyclic_groups, scc_len, (long long)grp_bytes,
                      all_internal ? "unreachable/leaked" : "externally reachable");
              for (int k = scc_top; k < scc_start; k++) {
                int m = scc_stack[k];
                fprintf(stderr,
                        "    obj %p (size=%lldB, rc=%lld, heap_in_refs=%lld)\n",
                        keys[m], (long long)sizes[m], (long long)rcs[m],
                        (long long)in_deg[m]);
              }
            }
          }
        }
      }
    }
  }

  if (report) {
    fprintf(stderr,
            "[skink-rc] cycle detector: %lld cyclic object(s) in %lld cycle group(s) (%lld bytes)\n",
            (long long)cyclic_objects, (long long)cyclic_groups,
            (long long)cyclic_bytes);
  }

  free(disc);
  free(low);
  free(on_stack);
  free(scc_stack);
  free(dfs_node);
  free(dfs_edge);
  free(dfs_parent);
  rc_graph_free(&g);
  return cyclic_objects;
}

// === Cycle Collection (mark-and-sweep over the RC object graph) ===
//
// Skink_rc_collect_cycles reclaims objects that are unreachable except
// through dead reference cycles.  The algorithm:
//
//   1. SNAPSHOT the exact object graph via rc_graph_build — the same
//      construction the Tarjan detector uses, so the two can never
//      diverge on what counts as a vertex or an edge.
//
//   2. MARK every live object.  Roots are:
//        a. vertices whose refcount EXCEEDS their scanned in-degree —
//           the surplus references must come from outside the scanned
//           vertex set: stack locals, globals, non-vertex RC objects,
//           malloc'd memory (channel queue nodes), or foreign memory.
//           Every scanned in-edge corresponds to exactly one strong
//           retain, so a vertex whose references are ALL internal has
//           rc == in_deg exactly.  Vertices with rc < in_deg can only
//           arise from scanner noise (stale or coincidental payload
//           words) and are conservatively treated as roots as well —
//           the rule is rc != in_deg, never rc > in_deg alone.
//        b. vertices named by xroots[] — the backing arrays of live
//           legacy kind-3 slice views.
//      Marking floods outward over edges by iterative DFS, so any object
//      reachable from a root through ANY chain of live objects survives.
//      In particular an object referenced only through a channel buffer
//      or closure environment keeps a surplus refcount (the queue node /
//      env capture inflates rc beyond its scanned in-degree) and becomes
//      or feeds a root — the safe direction for unscannable memory.
//
//   3. SWEEP: every unmarked vertex is provably garbage: all of its
//      references originate inside other garbage vertices.  Reclamation
//      reuses the normal RC teardown machinery rather than freeing
//      anything directly: for each unmarked vertex still registered with
//      count > 0, atomically store count = 1 and call Skink_rc_release.
//      Proof of correctness:
//        - The store of 1 cannot lose a reference: by the quiescent-point
//          contract no other thread mutates references during collection,
//          so the count snapshot is exact, and every reference the count
//          represents is internal to the garbage set — dropping all of
//          them at once is precisely what teardown must do.
//        - Skink_rc_release then drives count 1 -> 0 through
//          rc_release_locked, which removes the registry entry and runs
//          the destructor.  The destructor releases each outbound edge,
//          cascading through the cycle: a neighbour's count decrements
//          per edge, possibly reaching 0 naturally (teardown again) or
//          surviving until its own force-release — either way exactly
//          one destructor run per object, because the count reaches 0
//          exactly once and rc_release_locked treats a count <= 0
//          release as a no-op.
//        - Because a cascade may free later garbage vertices before the
//          sweep loop reaches them, the sweep RE-CHECKS registration and
//          count under the write lock before force-releasing each vertex;
//          an already-reclaimed vertex fails the lookup and is skipped.
//        - No lock is held while destructors run: Skink_rc_release drops
//          rc_lock before invoking the destructor, so cascading releases
//          never re-enter a held rwlock.
//
//   THREAD-SAFETY CONTRACT — READ BEFORE CALLING:
//   Skink_rc_collect_cycles MUST only be called at a quiescent point when
//   no other thread is mutating heap object references.  Scanning payload
//   words while another thread writes fields can tear pointer reads, and
//   refcounts changing mid-collection invalidate the rc == in_deg root
//   accounting.  This is an inherent limitation of conservative collection
//   without stop-the-world and cannot be fixed inside the collector.
//
//   CONSERVATIVE-SCANNING SOUNDNESS NOTE: scanning has no type or layout
//   information, so a non-pointer payload word (integer, float bits) that
//   coincidentally equals a live vertex's address is indistinguishable
//   from a real edge.  Such false edges inflate in-degree, which can
//   cause a live object to be misclassified as garbage if ALL of its real
//   in-edges come from garbage and the false edge exactly balances its
//   external refcount.  This is the fundamental caveat of any
//   conservative collector; the probability is low but nonzero.  The
//   reverse direction — real references hidden in unscannable memory —
//   is always safe (the surplus refcount marks the object as a root).
//   Do not use cycle collection in programs that cannot tolerate this
//   residual risk, and prefer weak references for long-lived cyclic
//   structures.
//
// Returns the number of objects reclaimed.

// Skink_rc_collect_cycles collects unreachable reference cycles and
// returns the number of objects reclaimed.  See the algorithm proof and
// the quiescent-point contract above.
int64_t Skink_rc_collect_cycles(void) {
  RCGraph g;
  if (!rc_graph_build(&g))
    return 0;
  int n = g.n;
  if (n == 0) {
    rc_graph_free(&g);
    return 0;
  }

  // --- MARK ---
  int *mark = (int *)calloc((size_t)n, sizeof(int));
  int *stack = (int *)malloc((size_t)n * sizeof(int));
  if (!mark || !stack) {
    free(mark);
    free(stack);
    rc_graph_free(&g);
    return 0;
  }
  int top = 0;
  for (int i = 0; i < n; i++) {
    // Root rule (a): surplus or deficit refcount proves references from
    // outside the scanned vertex set (or scanner noise — safe direction).
    if (g.rcs[i] != g.in_deg[i]) {
      mark[i] = 1;
      stack[top++] = i;
    }
  }
  // Root rule (b): backing arrays of live legacy kind-3 slice views.
  for (int i = 0; i < g.xroot_cnt; i++) {
    int v = g.xroots[i];
    if (!mark[v]) {
      mark[v] = 1;
      stack[top++] = v;
    }
  }
  while (top > 0) {
    int u = stack[--top];
    for (int e = g.edge_head[u]; e != -1; e = g.edge_next[e]) {
      int v = g.edge_to[e];
      if (!mark[v]) {
        mark[v] = 1;
        stack[top++] = v;
      }
    }
  }

  // --- SWEEP ---
  int64_t reclaimed = 0;
  for (int i = 0; i < n; i++) {
    if (mark[i])
      continue;
    void *k = g.keys[i];
    // Re-check registration under the write lock: destructor cascades from
    // earlier force-releases may already have reclaimed this vertex.
    int doRelease = 0;
    rc_rwlock_wrlock(&rc_lock_state);
    RCEntry *e = rc_table_find(k);
    if (e != NULL && e->kind == 0) {
      RCHeader *h = (RCHeader *)((char *)k - RC_PREFIX_SIZE);
      int64_t c = atomic_load(&h->count);
      if (c > 0) {
        atomic_store(&h->count, 1);
        doRelease = 1;
      }
    }
    rc_rwlock_wrunlock(&rc_lock_state);
    if (doRelease) {
      // count 1 -> 0 runs the destructor outside the lock and cascades
      // through the cycle (see the proof above).
      Skink_rc_release(k);
      reclaimed++;
    }
  }

  free(mark);
  free(stack);
  rc_graph_free(&g);
  return reclaimed;
}


// Skink_rc_detect_cycles scans the live RC object graph and returns the
// number of objects currently participating in reference cycles.
int64_t Skink_rc_detect_cycles(void) { return rc_scan_cycles_impl(0); }

// Skink_rc_report_cycles scans the live RC object graph, prints a human-
// readable report of any reference cycles to stderr, and returns the number
// of cyclic objects found.
int64_t Skink_rc_report_cycles(void) { return rc_scan_cycles_impl(1); }

// Automatic exit-time cycle check when SKINK_RC_DETECT_CYCLES=1 is set.
// Setting SKINK_RC_STRICT_CYCLES=1 additionally exits with status 2 when
// cycles are detected at process exit.
#if defined(__GNUC__) || defined(__clang__)
__attribute__((destructor)) static void rc_exit_cycle_check(void) {
  const char *env = getenv("SKINK_RC_DETECT_CYCLES");
  if (env && env[0] != '\0' && strcmp(env, "0") != 0) {
    int64_t cyc = Skink_rc_report_cycles();
    const char *strict = getenv("SKINK_RC_STRICT_CYCLES");
    if (cyc > 0 && strict && strict[0] != '\0' && strcmp(strict, "0") != 0) {
      _Exit(2);
    }
  }
}
#endif
