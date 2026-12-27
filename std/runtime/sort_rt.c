// Copyright 2026 Mark Oxley. All rights reserved.
//
// Project: Skink — A self-hosted, statically-typed programming language
//          targeting LLVM IR, designed for systems programming with
//          modern ergonomics and a Go-inspired syntax.
//
// File:    std/runtime/sort_rt.c
// Purpose: Bounded whole-slice sorting primitives for standard-library
//          scalar slices.
// Author:  Mark Oxley
// Created: 2026
//
// SPDX-License-Identifier: MIT
//
// See the LICENSE file in the repository root for the full license text.

#include "skink_compat.h"
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

// These entry points receive the slice header representation used by the
// emitter. They sort in place and only permute complete elements. That
// permutation is ownership-neutral: every element remains in the same slice
// backing array, so bitwise movement inside qsort cannot create or destroy a
// reference. Keeping the operation in one runtime call avoids a pair of RC
// operations for every temporary assignment in a Skink-level quicksort.

extern void *Skink_slice_data(void *h);
extern int64_t Skink_slice_len(void *h);

// cmp_int32 compares two Skink int values for qsort.
static int cmp_int32(const void *ap, const void *bp) {
  int32_t a = *(const int32_t *)ap;
  int32_t b = *(const int32_t *)bp;
  return (a > b) - (a < b);
}

// cmp_double compares two Skink float values for qsort.
static int cmp_double(const void *ap, const void *bp) {
  double a = *(const double *)ap;
  double b = *(const double *)bp;
  return (a > b) - (a < b);
}

// cmp_cstring compares two NUL-terminated Skink strings for qsort.
static int cmp_cstring(const void *ap, const void *bp) {
  const char *a = *(const char *const *)ap;
  const char *b = *(const char *const *)bp;
  if (!a)
    a = "";
  if (!b)
    b = "";
  return strcmp(a, b);
}

// sort_slice is the shared exact-size qsort wrapper for one slice header.
static void sort_slice(void *hdr, size_t elemsz,
                       int (*cmp)(const void *, const void *)) {
  if (!hdr)
    return;
  int64_t len = Skink_slice_len(hdr);
  if (len <= 1)
    return;
  void *data = Skink_slice_data(hdr);
  if (!data)
    return;
  qsort(data, (size_t)len, elemsz, cmp);
}

// Skink_sort_int_slice sorts a []int ascending in place.
void Skink_sort_int_slice(void *hdr) {
  sort_slice(hdr, sizeof(int32_t), cmp_int32);
}

// Skink_sort_float_slice sorts a []float ascending in place.
void Skink_sort_float_slice(void *hdr) {
  sort_slice(hdr, sizeof(double), cmp_double);
}

// Skink_sort_string_slice sorts a []string lexicographically in place.
void Skink_sort_string_slice(void *hdr) {
  sort_slice(hdr, sizeof(char *), cmp_cstring);
}
