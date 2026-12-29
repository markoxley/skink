// Copyright 2026 Mark Oxley. All rights reserved.
//
// Project: Skink — A self-hosted, statically-typed programming language
//          targeting LLVM IR, designed for systems programming with
//          modern ergonomics and a Go-inspired syntax.
//
// File:    tests/runtime_alloc_test.c
// Purpose: Fault-injection regression harness for runtime allocation
//          failure handling (prod_fixes.md item 3).
// Author:  Mark Oxley
// Created: 2026
//
// SPDX-License-Identifier: MIT
//
// See the LICENSE file in the repository root for the full license text.

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <pthread.h>

typedef void (*SkinkDtor)(void *payload);

void *Skink_rc_alloc(int64_t payload_size);
void *Skink_rc_alloc_typed(int64_t payload_size, SkinkDtor dtor);
void Skink_rc_release(void *ptr);
void Skink_mem_free(void *ptr);
int64_t Skink_rc_live_bytes(void);
int64_t Skink_rc_count(void *ptr);
void *Skink_rc_retain(void *ptr);
void *Skink_weak_make(void *target);
void *Skink_weak_get(void *weakref);
void *Skink_mem_realloc(void *ptr, int64_t size);
int64_t Skink_str_len(void *p);
int Skink_str_set_len(void *p, int64_t len);
int64_t Skink_rc_live_objects(void);

// rc_rt.c references Skink_panic only on impossible/defensive paths. The
// harness supplies a tiny implementation so the runtime object links alone.
void Skink_panic(char *msg) {
    (void)msg;
    fprintf(stderr, "unexpected Skink panic in allocation harness\n");
    exit(2);
}

static int typed_dtor_calls = 0;
static void typed_counting_dtor(void *payload) {
    (void)payload;
    typed_dtor_calls++;
}

// rc_rt.c is compiled with malloc/calloc/realloc renamed to these wrappers.
// They forward to the real allocators until the test asks them to fail.
static int calloc_calls = 0;
static int fail_all_calloc = 0;
static int fail_calloc_after_first = 0;

void *skink_test_malloc(size_t n) {
    return malloc(n);
}

void *skink_test_calloc(size_t n, size_t sz) {
    calloc_calls++;
    if (fail_all_calloc) {
        return NULL;
    }
    if (fail_calloc_after_first && calloc_calls > 1) {
        return NULL;
    }
    return calloc(n, sz);
}

void *skink_test_realloc(void *p, size_t n) {
    return realloc(p, n);
}

// skink_test_free counts actual frees so the pool thread-exit drain test
// can observe memory returning to the system allocator.
static int free_calls = 0;

void skink_test_free(void *p) {
    if (p)
        free_calls++;
    free(p);
}

// Pool thread-exit drain stress. Each worker allocates one object of every
// exact small size and releases them all, filling its thread-local reuse
// pool, then exits. Without the drain hook the pooled blocks would strand
// their registry entries and memory forever; with it, thread exit retires
// them. The retire quarantine holds at most 4096 entries, so after several
// workers the queue must overflow and real frees must be observed — zero
// observed frees means the drain never ran.
#define DRAIN_WORKERS 6
#define DRAIN_MAX_SIZE 2048

static void *drain_worker(void *unused) {
    (void)unused;
    for (int64_t sz = 1; sz <= DRAIN_MAX_SIZE; sz++) {
        void *p = Skink_rc_alloc(sz);
        if (p)
            Skink_rc_release(p);
    }
    return NULL;
}

// Weak-make death race stress (P1.3). Thread A publishes a live object,
// drops its last reference, and immediately reallocates the same size class
// with different content — exact-size pool reuse makes the replacement land
// on the same address. Thread B races weak_make/weak_get against that
// window. A correct runtime never upgrades to the replacement object.
static pthread_barrier_t weak_race_barrier;
static void *weak_race_target;
static int weak_race_bug = 0;

#define WEAK_RACE_ITERS 20000

static void *weak_race_producer(void *unused) {
    (void)unused;
    for (int i = 0; i < WEAK_RACE_ITERS; i++) {
        unsigned char *t = (unsigned char *)Skink_rc_alloc(32);
        if (!t)
            return NULL;
        memset(t, 0xA5, 32);
        weak_race_target = t;
        // Hand a second strong reference to the consumer so its weak_make
        // input is always valid — the race under test is the producer's
        // concurrent release and same-size reallocation, not a dangling
        // caller pointer (which no runtime behavior can make meaningful).
        Skink_rc_retain(t);
        pthread_barrier_wait(&weak_race_barrier);
        Skink_rc_release(t);
        unsigned char *r = (unsigned char *)Skink_rc_alloc(32);
        if (r)
            memset(r, 0xFF, 32);
        pthread_barrier_wait(&weak_race_barrier);
        if (r)
            Skink_rc_release(r);
    }
    return NULL;
}

static void *weak_race_consumer(void *unused) {
    (void)unused;
    for (int i = 0; i < WEAK_RACE_ITERS; i++) {
        pthread_barrier_wait(&weak_race_barrier);
        void *t = weak_race_target;
        // Take the strong reference the producer published: weak_make input
        // is valid for the whole iteration regardless of the producer's
        // concurrent release.
        Skink_rc_retain(t);
        void *w = Skink_weak_make(t);
        if (w) {
            void *u = Skink_weak_get(w);
            if (u) {
                if (((unsigned char *)u)[0] != 0xA5)
                    weak_race_bug = 1;
                Skink_rc_release(u);
            }
            Skink_rc_release(w);
        }
        Skink_rc_release(t);
        Skink_rc_release(t);
        pthread_barrier_wait(&weak_race_barrier);
    }
    return NULL;
}

int main(void) {
    // Initial registry-table allocation failure must make Skink_rc_alloc
    // return NULL. Before the fix it probed a null hash table and segfaulted.
    fail_all_calloc = 1;
    if (Skink_rc_alloc(8) != NULL) {
        fprintf(stderr, "rc alloc unexpectedly succeeded with registry calloc failing\n");
        return 1;
    }
    fail_all_calloc = 0;
    calloc_calls = 0;

    // Let the initial table allocation succeed, then fail every growth
    // calloc. Insertions must continue using the spare capacity guaranteed
    // by the table's load-factor threshold instead of dereferencing a null
    // grown table. 730 allocations crosses the 70% growth threshold of the
    // initial 1024-entry table.
    fail_calloc_after_first = 1;
    void *ptrs[730];
    for (int i = 0; i < 730; i++) {
        ptrs[i] = Skink_rc_alloc(16);
        if (!ptrs[i]) {
            fprintf(stderr, "rc alloc %d failed after registry growth allocation failure\n", i);
            return 1;
        }
    }
    for (int i = 0; i < 730; i++) {
        Skink_rc_release(ptrs[i]);
    }
    fail_calloc_after_first = 0;

    // Reallocating an RC string preserves its logical length across growth
    // and clamps it when the allocation shrinks (comp_error.md #188).
    // Treating the replacement as a fresh capacity-sized string would make
    // spare capacity visible as text and regress byte-index bounds checks.
    char *logical = (char *)Skink_rc_alloc(4);
    if (!logical) {
        fprintf(stderr, "logical-length test allocation failed\n");
        return 1;
    }
    memcpy(logical, "abc", 4);
    if (!Skink_str_set_len(logical, 3)) {
        fprintf(stderr, "logical-length initial publish failed\n");
        return 1;
    }
    int64_t live_before_realloc = Skink_rc_live_objects();
    char *grown = (char *)Skink_mem_realloc(logical, 128);
    if (!grown || Skink_str_len(grown) != 3 || memcmp(grown, "abc", 4) != 0) {
        fprintf(stderr, "realloc growth did not preserve logical string length\n");
        return 1;
    }
    char *shrunk = (char *)Skink_mem_realloc(grown, 3);
    if (!shrunk || Skink_str_len(shrunk) != 2 || shrunk[0] != 'a' ||
        shrunk[1] != 'b' || shrunk[2] != '\0') {
        fprintf(stderr, "realloc shrink did not clamp and terminate logical string\n");
        return 1;
    }
    if (Skink_rc_live_objects() != live_before_realloc) {
        fprintf(stderr, "realloc changed live-object count for one allocation identity\n");
        return 1;
    }
    Skink_rc_release(shrunk);

    // Small destructor-free allocations may use the thread-local reuse
    // cache. Reuse must still present a zeroed, logically independent
    // allocation and balanced live-object accounting (performance
    // remediation regression coverage).
    int64_t live_before_pool = Skink_rc_live_objects();
    char *dirty = (char *)Skink_rc_alloc(8);
    if (!dirty) {
        fprintf(stderr, "pool first allocation failed\n");
        return 1;
    }
    memset(dirty, 0x5a, 8);
    Skink_rc_release(dirty);
    for (int i = 0; i < 200; i++) {
        unsigned char *p = (unsigned char *)Skink_rc_alloc(8);
        if (!p) {
            fprintf(stderr, "pool reuse allocation failed\n");
            return 1;
        }
        for (int j = 0; j < 8; j++) {
            if (p[j] != 0) {
                fprintf(stderr, "pool reuse returned non-zeroed byte %d\n", j);
                return 1;
            }
        }
        p[0] = (unsigned char)i;
        Skink_rc_release(p);
    }
    if (Skink_rc_live_objects() != live_before_pool) {
        fprintf(stderr, "pool churn changed live-object accounting\n");
        return 1;
    }

    // Medium exact-size blocks (notably 1201-byte base64 output buffers)
    // exercise the extended exact reuse range, while 16384-byte blocks hit
    // the final power-of-two slot. Both must remain zeroed and balanced.
    int medium_sizes[] = {1201, 16384};
    for (int s = 0; s < 2; s++) {
        int64_t size = medium_sizes[s];
        int64_t before = Skink_rc_live_objects();
        for (int i = 0; i < 8; i++) {
            unsigned char *p = (unsigned char *)Skink_rc_alloc(size);
            if (!p) {
                fprintf(stderr, "medium pool allocation failed\n");
                return 1;
            }
            if (p[0] != 0 || p[size - 1] != 0) {
                fprintf(stderr, "medium pool reuse returned non-zeroed memory\n");
                return 1;
            }
            p[0] = 1;
            p[size - 1] = 1;
            Skink_rc_release(p);
        }
        if (Skink_rc_live_objects() != before) {
            fprintf(stderr, "medium pool churn changed live-object accounting\n");
            return 1;
        }
    }

    // Skink_mem_free of a pooled destructor-free block must complete the
    // same death accounting as Skink_rc_release: before the fix it ignored
    // pooled statuses entirely, so live-byte counters grew monotonically on
    // every libc.free of a small RC block (e.g. str.Builder.Free on an
    // exactly-full buffer).
    int64_t mf_bytes0 = Skink_rc_live_bytes();
    int64_t mf_objs0 = Skink_rc_live_objects();
    void *mfu = Skink_rc_alloc(16);
    if (!mfu) {
        fprintf(stderr, "mem_free untyped allocation failed\n");
        return 1;
    }
    Skink_mem_free(mfu);
    if (Skink_rc_live_bytes() != mf_bytes0 || Skink_rc_live_objects() != mf_objs0) {
        fprintf(stderr, "mem_free of pooled untyped block unbalanced counters\n");
        return 1;
    }

    // Skink_mem_free of a pooled TYPED block must run the destructor exactly
    // once and publish the pool slot as reusable. Before the fix the slot
    // stayed reserved-but-never-ready for that size/class, so the identical
    // allocation could never reuse the block.
    typed_dtor_calls = 0;
    void *mft = Skink_rc_alloc_typed(16, typed_counting_dtor);
    if (!mft) {
        fprintf(stderr, "mem_free typed allocation failed\n");
        return 1;
    }
    void *mft_addr = mft;
    Skink_mem_free(mft);
    if (typed_dtor_calls != 1) {
        fprintf(stderr, "mem_free of pooled typed block ran destructor %d times, want 1\n", typed_dtor_calls);
        return 1;
    }
    if (Skink_rc_live_bytes() != mf_bytes0 || Skink_rc_live_objects() != mf_objs0) {
        fprintf(stderr, "mem_free of pooled typed block unbalanced counters\n");
        return 1;
    }
    void *mft2 = Skink_rc_alloc_typed(16, typed_counting_dtor);
    if (!mft2) {
        fprintf(stderr, "mem_free typed reallocation failed\n");
        return 1;
    }
    if (mft2 != mft_addr) {
        fprintf(stderr, "mem_free typed block never became reusable in the exact-size pool\n");
        return 1;
    }
    Skink_rc_release(mft2);
    if (typed_dtor_calls != 2) {
        fprintf(stderr, "reused typed block destructor count %d, want 2\n", typed_dtor_calls);
        return 1;
    }
    if (Skink_rc_live_bytes() != mf_bytes0 || Skink_rc_live_objects() != mf_objs0) {
        fprintf(stderr, "typed pool churn unbalanced counters\n");
        return 1;
    }

    // Thread-local classification collision across foreign free -> RC birth.
    // glibc's tcache returns a just-freed chunk for the next same-size malloc,
    // which makes same-address reuse deterministic in this single-threaded
    // harness: the payload allocation for a 56-byte RC block mallocs exactly
    // 56 + RC_PREFIX_SIZE(24) = 80 bytes. Before the serial-invalidation fix,
    // the FOREIGN classification cached while probing the foreign block stayed
    // valid across the free, so retain/release on the live RC object that
    // inherited the address became silent no-ops.
    size_t coll_total = 56 + 24;
    void *foreign = malloc(coll_total);
    if (!foreign) {
        fprintf(stderr, "foreign collision allocation failed\n");
        return 1;
    }
    // Cache the FOREIGN classification through the public retain path. The
    // cached key must be the future PAYLOAD address: RC objects are keyed by
    // payload, which lives RC_PREFIX_SIZE(24) bytes into the malloc chunk.
    void *probe = (char *)foreign + 24;
    Skink_rc_retain(probe);
    free(foreign);
    // The first 80-byte malloc after the free is the RC payload allocation
    // itself: no allocation of that size can intervene inside rc_alloc_impl.
    void *inheritor = Skink_rc_alloc(56);
    if (!inheritor) {
        fprintf(stderr, "inheritor allocation failed\n");
        return 1;
    }
    if (inheritor != probe) {
        fprintf(stderr, "allocator did not reuse the freed chunk; harness assumption broken\n");
        return 1;
    }
    int64_t before_retain = Skink_rc_count(inheritor);
    if (before_retain != 1) {
        fprintf(stderr, "inheritor count %ld before retain, want 1\n", (long)before_retain);
        return 1;
    }
    Skink_rc_retain(inheritor);
    int64_t after_retain = Skink_rc_count(inheritor);
    if (after_retain != 2) {
        fprintf(stderr, "retain was a no-op on a live RC object at a reused foreign address (count %ld, want 2)\n", (long)after_retain);
        return 1;
    }
    Skink_rc_release(inheritor);
    if (Skink_rc_count(inheritor) != 1) {
        fprintf(stderr, "release was a no-op on a live RC object at a reused foreign address\n");
        return 1;
    }
    Skink_rc_release(inheritor);

    // P1.3 deterministic core: a pooled dead object keeps its registry entry
    // with count 0. weak_make must revalidate liveness, not just kind — before
    // the fix it created a weak reference to the dead block, and exact-size
    // reuse then made weak_get upgrade to a DIFFERENT live object at the same
    // address.
    unsigned char *dead_t = (unsigned char *)Skink_rc_alloc(32);
    if (!dead_t) {
        fprintf(stderr, "dead-target allocation failed\n");
        return 1;
    }
    memset(dead_t, 0xA5, 32);
    Skink_rc_release(dead_t);
    void *dead_w = Skink_weak_make(dead_t);
    if (dead_w != NULL) {
        fprintf(stderr, "weak_make accepted a dead pooled target\n");
        return 1;
    }
    unsigned char *dead_r = (unsigned char *)Skink_rc_alloc(32);
    if (dead_r)
        Skink_rc_release(dead_r);

    // Pool thread-exit drain: workers fill their thread-local reuse pools
    // and exit. The drain must retire the pooled blocks, and the bounded
    // retire quarantine must then overflow into real frees — an increase
    // in free_calls is the observable proof. Before the drain hook existed
    // the pooled memory was stranded at thread exit and this count did
    // not move.
    int frees_before_drain = free_calls;
    pthread_t drain_threads[DRAIN_WORKERS];
    for (int i = 0; i < DRAIN_WORKERS; i++) {
        if (pthread_create(&drain_threads[i], NULL, drain_worker, NULL) != 0) {
            fprintf(stderr, "drain worker creation failed\n");
            return 1;
        }
    }
    for (int i = 0; i < DRAIN_WORKERS; i++)
        pthread_join(drain_threads[i], NULL);
    if (free_calls - frees_before_drain < 1000) {
        fprintf(stderr, "pool thread-exit drain did not free pooled memory (frees %d -> %d)\n",
                frees_before_drain, free_calls);
        return 1;
    }

    // P1.3 stress: weak reference creation racing last-release plus
    // same-size reallocation must never upgrade to the replacement object.
    pthread_t race_a, race_b;
    pthread_barrier_init(&weak_race_barrier, NULL, 2);
    weak_race_bug = 0;
    if (pthread_create(&race_a, NULL, weak_race_producer, NULL) != 0 ||
        pthread_create(&race_b, NULL, weak_race_consumer, NULL) != 0) {
        fprintf(stderr, "weak race thread creation failed\n");
        return 1;
    }
    pthread_join(race_a, NULL);
    pthread_join(race_b, NULL);
    pthread_barrier_destroy(&weak_race_barrier);
    if (weak_race_bug) {
        fprintf(stderr, "weak reference upgraded to a different object across death+reuse\n");
        return 1;
    }

    puts("runtime allocation failure checks passed");
    return 0;
}
