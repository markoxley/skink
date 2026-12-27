// Copyright 2026 Mark Oxley. All rights reserved.
//
// Project: Skink — A self-hosted, statically-typed programming language
//          targeting LLVM IR, designed for systems programming with
//          modern ergonomics and a Go-inspired syntax.
//
// File:    bench/c/core_bench.c
// Purpose: C reference baselines for the deterministic Skink benchmark
//          corpus. These programs use equivalent logical work and identical
//          machine-readable output so comparisons are explicit rather than
//          anecdotal.
// Author:  Mark Oxley
// Created: 2026
//
// SPDX-License-Identifier: MIT

#define _POSIX_C_SOURCE 199309L

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int64_t now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000ll + ts.tv_nsec;
}

static void report(const char *name, int64_t ops, int64_t start, int64_t checksum) {
    int64_t total = now_ns() - start;
    printf("BENCH|%s|%lld|%lld|%lld|0|0\n", name,
           (long long)ops, (long long)total, (long long)checksum);
}

// escape_memory makes a generated buffer observable to the optimizer without
// adding measured instructions. Without this, clang can fold constant-output
// malloc/free microbenchmark loops away instead of performing the logical work.
static void escape_memory(const void *ptr) {
    __asm__ volatile("" : : "r"(ptr) : "memory");
}

static int string_scan_sum(const unsigned char *data, size_t n, int iterations) {
    int sum = 0;
    for (int r = 0; r < iterations; r++) {
        for (size_t i = 0; i < n; i++) sum += data[i];
    }
    return sum;
}

static int slice_scan_sum(const int *data, size_t n, int iterations) {
    int sum = 0;
    for (int r = 0; r < iterations; r++) {
        for (size_t i = 0; i < n; i++) sum += data[i];
    }
    return sum;
}

static int dot_product(const double *a, const double *b, size_t n, int iterations) {
    double total = 0.0;
    for (int r = 0; r < iterations; r++) {
        double acc = 0.0;
        for (size_t i = 0; i < n; i++) acc += a[i] * b[i];
        total += acc;
    }
    return (int)total;
}

__attribute__((noinline)) static size_t use_string(const char *s, size_t len) {
    (void)s;
    __asm__ volatile("" ::: "memory");
    return len;
}

__attribute__((noinline)) static size_t use_slice(const int *a, size_t len) {
    (void)a;
    __asm__ volatile("" ::: "memory");
    return len;
}

static int bench_string_param(const char *s, size_t len, int iterations) {
    int sum = 0;
    for (int i = 0; i < iterations; i++) sum += (int)use_string(s, len);
    return sum;
}

static int bench_slice_param(const int *a, size_t len, int iterations) {
    int sum = 0;
    for (int i = 0; i < iterations; i++) sum += (int)use_slice(a, len);
    return sum;
}

static int bench_concat_chain(int iterations) {
    int sum = 0;
    for (int i = 0; i < iterations; i++) {
        const char *parts[] = {"alpha", "-", "beta", "-", "gamma"};
        size_t len = 0;
        for (int p = 0; p < 5; p++) len += strlen(parts[p]);
        char *out = (char *)malloc(len + 1);
        char *w = out;
        for (int p = 0; p < 5; p++) {
            size_t n = strlen(parts[p]);
            memcpy(w, parts[p], n);
            w += n;
        }
        *w = 0;
        escape_memory(out);
        sum += (int)len + (unsigned char)out[0] + (unsigned char)out[len - 1] + i;
        free(out);
    }
    return sum;
}

static int bench_append_self(int iterations) {
    size_t len = 0, cap = 0;
    int *arr = NULL;
    for (int i = 0; i < iterations; i++) {
        if (len == cap) {
            cap = cap ? cap * 2 : 8;
            arr = (int *)realloc(arr, cap * sizeof(int));
        }
        arr[len++] = i % 17;
    }
    int checksum = (int)len ^ arr[len - 1];
    free(arr);
    return checksum;
}

static int word_byte(int b) {
    return (b >= 'A' && b <= 'Z') || (b >= 'a' && b <= 'z') ||
           (b >= '0' && b <= '9') || b == '_';
}

static int tag_at(const unsigned char *line, size_t len, size_t pos) {
    static const char *tags[] = {"TODO", "FIXME", "XXX", "HACK"};
    if (pos > 0 && word_byte(line[pos - 1])) return 0;
    for (int t = 0; t < 4; t++) {
        size_t n = strlen(tags[t]);
        if (pos + n > len) continue;
        if (memcmp(line + pos, tags[t], n) != 0) continue;
        if (pos + n < len && word_byte(line[pos + n])) continue;
        return (int)n;
    }
    return 0;
}

static int bench_scanner(const unsigned char *content, size_t n) {
    int hits = 0;
    size_t bytes = 0;
    size_t start = 0;
    while (start <= n) {
        size_t end = start;
        while (end < n && content[end] != '\n') end++;
        size_t len = end - start;
        bytes += len;
        for (size_t pos = 0; pos < len; pos++) {
            int hit = tag_at(content + start, len, pos);
            if (hit) {
                hits += hit;
                break;
            }
        }
        if (end == n) break;
        start = end + 1;
    }
    return hits ^ (int)bytes;
}

typedef struct {
    int64_t *keys;
    int64_t *vals;
    uint8_t *used;
    size_t cap;
} IntMap;

static uint64_t mix64(uint64_t x) {
    x ^= x >> 30;
    x *= UINT64_C(0xbf58476d1ce4e5b9);
    x ^= x >> 27;
    x *= UINT64_C(0x94d049bb133111eb);
    x ^= x >> 31;
    return x;
}

static void intmap_init(IntMap *m, size_t cap) {
    m->keys = (int64_t *)calloc(cap, sizeof(int64_t));
    m->vals = (int64_t *)calloc(cap, sizeof(int64_t));
    m->used = (uint8_t *)calloc(cap, 1);
    m->cap = cap;
}

static void intmap_free(IntMap *m) {
    free(m->keys);
    free(m->vals);
    free(m->used);
}

static void intmap_put(IntMap *m, int64_t key, int64_t val) {
    size_t idx = (size_t)mix64((uint64_t)key) & (m->cap - 1);
    while (m->used[idx] && m->keys[idx] != key) idx = (idx + 1) & (m->cap - 1);
    m->used[idx] = 1;
    m->keys[idx] = key;
    m->vals[idx] = val;
}

static int64_t intmap_get(IntMap *m, int64_t key) {
    size_t idx = (size_t)mix64((uint64_t)key) & (m->cap - 1);
    while (m->used[idx]) {
        if (m->keys[idx] == key) return m->vals[idx];
        idx = (idx + 1) & (m->cap - 1);
    }
    return 0;
}

static int bench_native_int_map(int n) {
    IntMap m;
    intmap_init(&m, 32768);
    for (int i = 0; i < n; i++) intmap_put(&m, i, i * 3);
    int sum = 0;
    for (int i = 0; i < n; i++) sum += (int)intmap_get(&m, i);
    intmap_free(&m);
    return sum;
}

typedef struct {
    char **keys;
    int64_t *vals;
    uint8_t *used;
    size_t cap;
} StrMap;

static uint64_t fnv1a(const char *s) {
    uint64_t h = UINT64_C(1469598103934665603);
    while (*s) {
        h ^= (unsigned char)*s++;
        h *= UINT64_C(1099511628211);
    }
    return mix64(h);
}

static void strmap_init(StrMap *m, size_t cap) {
    m->keys = (char **)calloc(cap, sizeof(char *));
    m->vals = (int64_t *)calloc(cap, sizeof(int64_t));
    m->used = (uint8_t *)calloc(cap, 1);
    m->cap = cap;
}

static void strmap_free(StrMap *m) {
    free(m->keys);
    free(m->vals);
    free(m->used);
}

static void strmap_put(StrMap *m, const char *key, int64_t val) {
    size_t idx = (size_t)fnv1a(key) & (m->cap - 1);
    while (m->used[idx] && strcmp(m->keys[idx], key) != 0) idx = (idx + 1) & (m->cap - 1);
    m->used[idx] = 1;
    m->keys[idx] = (char *)key;
    m->vals[idx] = val;
}

static int64_t strmap_get(StrMap *m, const char *key) {
    size_t idx = (size_t)fnv1a(key) & (m->cap - 1);
    while (m->used[idx]) {
        if (strcmp(m->keys[idx], key) == 0) return m->vals[idx];
        idx = (idx + 1) & (m->cap - 1);
    }
    return 0;
}

static int bench_native_string_map(char **keys, int n, int constructed) {
    StrMap m;
    strmap_init(&m, 4096);
    for (int i = 0; i < n; i++) strmap_put(&m, keys[i], i);
    int sum = 0;
    for (int i = 0; i < n; i++) {
        char buf[64];
        const char *key = keys[i];
        if (constructed) {
            snprintf(buf, sizeof(buf), "key-%d", i);
            key = buf;
        }
        sum += (int)strmap_get(&m, key);
    }
    strmap_free(&m);
    return sum;
}

static int cmp_int(const void *ap, const void *bp) {
    int a = *(const int *)ap, b = *(const int *)bp;
    return (a > b) - (a < b);
}

static int bench_sort_ints(const int *src, int n) {
    int *arr = (int *)malloc((size_t)n * sizeof(int));
    memcpy(arr, src, (size_t)n * sizeof(int));
    qsort(arr, (size_t)n, sizeof(int), cmp_int);
    int checksum = arr[0] ^ arr[n - 1] ^ n;
    free(arr);
    return checksum;
}

static const char b64alpha[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static int bench_base64(const unsigned char *data, size_t len, int iterations) {
    int sum = 0;
    size_t outlen = ((len + 2) / 3) * 4;
    for (int it = 0; it < iterations; it++) {
        char *out = (char *)malloc(outlen + 1);
        size_t w = 0;
        for (size_t i = 0; i < len; i += 3) {
            unsigned a = data[i];
            unsigned b = i + 1 < len ? data[i + 1] : 0;
            unsigned c = i + 2 < len ? data[i + 2] : 0;
            out[w++] = b64alpha[a >> 2];
            out[w++] = b64alpha[((a & 3) << 4) | (b >> 4)];
            out[w++] = i + 1 < len ? b64alpha[((b & 15) << 2) | (c >> 6)] : '=';
            out[w++] = i + 2 < len ? b64alpha[c & 63] : '=';
        }
        out[w] = 0;
        escape_memory(out);
        sum += (int)w + (unsigned char)out[0] + (unsigned char)out[w - 1];
        free(out);
    }
    return sum;
}

static void matmul(const double *a, const double *b, double *c, int m, int k, int n) {
    for (int i = 0; i < m * n; i++) c[i] = 0.0;
    for (int i = 0; i < m; i++)
        for (int kk = 0; kk < k; kk++)
            for (int j = 0; j < n; j++)
                c[i * n + j] += a[i * k + kk] * b[kk * n + j];
}

static int bench_matmul(int iterations) {
    int m = 64, k = 64, n = 64;
    double *a = (double *)malloc((size_t)m * k * sizeof(double));
    double *b = (double *)malloc((size_t)k * n * sizeof(double));
    double *c = (double *)malloc((size_t)m * n * sizeof(double));
    for (int i = 0; i < m * k; i++) a[i] = (double)((i % 7) + 1) / 16.0;
    for (int i = 0; i < k * n; i++) b[i] = (double)((i % 5) + 1) / 16.0;
    double total = 0.0;
    for (int r = 0; r < iterations; r++) {
        matmul(a, b, c, m, k, n);
        escape_memory(c);
        total += c[0] + c[m * n - 1];
    }
    free(a);
    free(b);
    free(c);
    return (int)total;
}

int main(void) {
    size_t n4096 = 4096, n16384 = 16384, n65536 = 65536;
    unsigned char *text = (unsigned char *)malloc(n65536);
    for (size_t i = 0; i < n65536; i++) text[i] = (unsigned char)("abcd"[i % 4]);
    int *ints = (int *)malloc(n65536 * sizeof(int));
    for (size_t i = 0; i < n65536; i++) ints[i] = (int)((i * 7 + 3) % 251);
    double *a = (double *)malloc(n4096 * sizeof(double));
    double *b = (double *)malloc(n4096 * sizeof(double));
    for (size_t i = 0; i < n4096; i++) {
        a[i] = 2.0;
        b[i] = 0.5;
    }

    int64_t start = now_ns();
    report("c.string_index_scan.4096", 4096ll * 200, start, string_scan_sum(text, n4096, 200));
    start = now_ns();
    report("c.string_index_scan.16384", 16384ll * 50, start, string_scan_sum(text, n16384, 50));
    start = now_ns();
    report("c.string_index_scan.65536", 65536ll * 15, start, string_scan_sum(text, n65536, 15));
    start = now_ns();
    report("c.slice_index_scan.4096", 4096ll * 200, start, slice_scan_sum(ints, n4096, 200));
    start = now_ns();
    report("c.slice_index_scan.16384", 16384ll * 50, start, slice_scan_sum(ints, n16384, 50));
    start = now_ns();
    report("c.slice_index_scan.65536", 65536ll * 15, start, slice_scan_sum(ints, n65536, 15));
    start = now_ns();
    report("c.dot_product.4096", 4096ll * 100, start, dot_product(a, b, n4096, 100));
    start = now_ns();
    report("c.string_param_call", 200000, start, bench_string_param((const char *)text, n4096, 200000));
    start = now_ns();
    report("c.slice_param_call", 200000, start, bench_slice_param(ints, n4096, 200000));
    start = now_ns();
    report("c.concat_chain.small", 50000, start, bench_concat_chain(50000));
    start = now_ns();
    report("c.append_self.50000", 50000, start, bench_append_self(50000));

    const char *todo_line = "// TODO: deterministic benchmark line 0123456789abcdefghijklmnopqrstuvwxyz\n";
    const char *plain_line = "// ordinary deterministic benchmark line 0123456789abcdefghijklmnopqrstuvwxyz\n";
    size_t todo_len = strlen(todo_line);
    size_t plain_len = strlen(plain_line);
    size_t scan_cap = (todo_len > plain_len ? todo_len : plain_len) * 840;
    unsigned char *scan = (unsigned char *)malloc(scan_cap);
    size_t scanlens[3] = {0, 0, 0};
    size_t scanoff = 0;
    for (size_t i = 0; i < 840; i++) {
        const char *line = i % 10 == 0 ? todo_line : plain_line;
        size_t linelen = i % 10 == 0 ? todo_len : plain_len;
        memcpy(scan + scanoff, line, linelen);
        scanoff += linelen;
        if (i + 1 == 210) scanlens[0] = scanoff;
        if (i + 1 == 420) scanlens[1] = scanoff;
        if (i + 1 == 840) scanlens[2] = scanoff;
    }
    for (int r = 0; r < 3; r++) {
        size_t scanlen = scanlens[r];
        char scan_name[128];
        snprintf(scan_name, sizeof(scan_name), "c.studio_scan_shape.%zu", scanlen);
        start = now_ns();
        report(scan_name, (int64_t)scanlen, start, bench_scanner(scan, scanlen));
    }

    start = now_ns();
    report("c.native_map_int.put_get.20000", 40000, start, bench_native_int_map(20000));
    char **keys = (char **)malloc(2000 * sizeof(char *));
    for (int i = 0; i < 2000; i++) {
        keys[i] = (char *)malloc(32);
        snprintf(keys[i], 32, "key-%d", i);
    }
    start = now_ns();
    report("c.native_map_string_precomputed.put_get.2000", 4000, start, bench_native_string_map(keys, 2000, 0));
    start = now_ns();
    report("c.native_map_string_constructed.put_get.2000", 4000, start, bench_native_string_map(keys, 2000, 1));

    int *shuffled = (int *)malloc(1000 * sizeof(int));
    int *dups = (int *)malloc(1000 * sizeof(int));
    for (int i = 0; i < 1000; i++) {
        shuffled[i] = (i * 37 + 11) % 1000;
        dups[i] = i % 4;
    }
    start = now_ns();
    report("c.sort_ints_shuffled.copy_and_sort.1000", 1000, start, bench_sort_ints(shuffled, 1000));
    start = now_ns();
    report("c.sort_ints_duplicate_heavy.copy_and_sort.1000", 1000, start, bench_sort_ints(dups, 1000));

    const char *unit = "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ+/";
    size_t unitlen = strlen(unit);
    size_t datalen = unitlen * 14 + 4;
    unsigned char *data = (unsigned char *)malloc(datalen);
    for (size_t i = 0; i < datalen; i++) data[i] = (unsigned char)unit[i % unitlen];
    start = now_ns();
    report("c.base64_encode.900", 30, start, bench_base64(data, datalen, 30));

    start = now_ns();
    report("c.tensor_matmul.64x64", 10ll * 64 * 64 * 64, start, bench_matmul(10));

    free(data);
    free(shuffled);
    free(dups);
    for (int i = 0; i < 2000; i++) free(keys[i]);
    free(keys);
    free(scan);
    free(a);
    free(b);
    free(ints);
    free(text);
    return 0;
}
