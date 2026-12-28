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

typedef void (*SkinkDtor)(void *payload);

void *Skink_rc_alloc(int64_t payload_size);
void *Skink_rc_alloc_typed(int64_t payload_size, SkinkDtor dtor);
void Skink_rc_release(void *ptr);
void Skink_mem_free(void *ptr);
int64_t Skink_rc_live_bytes(void);
int64_t Skink_rc_count(void *ptr);
void *Skink_rc_retain(void *ptr);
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

    puts("runtime allocation failure checks passed");
    return 0;
}
