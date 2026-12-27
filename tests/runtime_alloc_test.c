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

void *Skink_rc_alloc(int64_t payload_size);
void Skink_rc_release(void *ptr);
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

    puts("runtime allocation failure checks passed");
    return 0;
}
