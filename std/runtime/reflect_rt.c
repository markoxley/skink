// Copyright 2026 Mark Oxley. All rights reserved.
//
// Project: Skink — A self-hosted, statically-typed programming language
//          targeting LLVM IR, designed for systems programming with
//          modern ergonomics and a Go-inspired syntax.
//
// File:    std/runtime/reflect_rt.c
// Purpose: C runtime support for reflect rt.
// Author:  Mark Oxley
// Created: 2026
//
// SPDX-License-Identifier: MIT
//
// See the LICENSE file in the repository root for the full license text.

#include <stdint.h>
#include <string.h>

// ---------------------------------------------------------------------------
// Type-directed hashing and equality for `any` values.
//
// Generics are monomorphized, so callers can supply the concrete type name.
// Only an explicit "string" type is dereferenced as string content. Every
// other value is compared and hashed by the raw bits in its erased i8* word:
// scalar values are inttoptr'd bit patterns and pointer values are identities.
// There is deliberately no memory-shape heuristic here. Guessing whether an
// arbitrary word is a string pointer is both unsafe and semantically wrong:
// integer key bits can numerically equal a live address whose bytes happen
// to be NUL-terminated text (comp_error.md #143/#148).
// ---------------------------------------------------------------------------

extern void *Skink_rc_alloc(int64_t payload_size);

// Returns 1 if typeName is exactly "string".
static int skink_is_string_type(const char *typeName) {
  return typeName && typeName[0] == 's' && typeName[1] == 't' &&
         typeName[2] == 'r' && typeName[3] == 'i' && typeName[4] == 'n' &&
         typeName[5] == 'g' && typeName[6] == '\0';
}

// Hash a NUL-terminated C string (djb2-like, matches the old algorithm).
// Made public so the emitter can call it for hash-based map lookups.
int Skink_str_hash(const char *s) {
  if (!s)
    return 0;
  int hash = 0;
  for (int i = 0; s[i]; i++)
    hash = hash * 31 + s[i];
  return hash;
}

static int skink_hash_string(const char *s) {
  return Skink_str_hash(s);
}

// Null-safe string equality: returns 1 if equal, 0 if not.
static int skink_streq(const char *sa, const char *sb) {
  while (*sa && *sb) {
    if (*sa != *sb)
      return 0;
    sa++;
    sb++;
  }
  return *sa == *sb;
}

// reflect_get_bool reads a boolean value at the given offset from a struct address.
int reflect_get_bool(uintptr_t addr, int offset) {
  return *((uint8_t *)(addr + offset)) != 0;
}

// reflect_set_bool writes a boolean value at the given offset in a struct address.
void reflect_set_bool(uintptr_t addr, int offset, int val) {
  *((uint8_t *)(addr + offset)) = val ? 1 : 0;
}

// reflect_get_int reads an int value at the given offset from a struct address.
int reflect_get_int(uintptr_t addr, int offset) {
  return *(int *)(addr + offset);
}

// reflect_set_int writes an int value at the given offset in a struct address.
void reflect_set_int(uintptr_t addr, int offset, int val) {
  *(int *)(addr + offset) = val;
}

// reflect_get_int8 reads an int8/uint8 value at the given offset.
int reflect_get_int8(uintptr_t addr, int offset) {
  return *(int8_t *)(addr + offset);
}

// reflect_set_int8 writes an int8/uint8 value at the given offset.
void reflect_set_int8(uintptr_t addr, int offset, int val) {
  *(int8_t *)(addr + offset) = (int8_t)val;
}

// reflect_get_int16 reads an int16/uint16 value at the given offset.
int reflect_get_int16(uintptr_t addr, int offset) {
  return *(int16_t *)(addr + offset);
}

// reflect_set_int16 writes an int16/uint16 value at the given offset.
void reflect_set_int16(uintptr_t addr, int offset, int val) {
  *(int16_t *)(addr + offset) = (int16_t)val;
}

// reflect_alloc exposes Skink_rc_alloc for building reflected slices.
uintptr_t reflect_alloc(int64_t bytes) {
  return (uintptr_t)Skink_rc_alloc(bytes);
}

// reflect_get_int64 reads an int64 value at the given offset from a struct address.
int64_t reflect_get_int64(uintptr_t addr, int offset) {
  return *(int64_t *)(addr + offset);
}

// reflect_set_int64 writes an int64 value at the given offset in a struct address.
void reflect_set_int64(uintptr_t addr, int offset, int64_t val) {
  *(int64_t *)(addr + offset) = val;
}

// reflect_get_string reads a string pointer at the given offset from a struct address.
const char *reflect_get_string(uintptr_t addr, int offset) {
  return *(const char **)(addr + offset);
}

// reflect_set_string writes a string pointer at the given offset in a struct address.
void reflect_set_string(uintptr_t addr, int offset, const char *val) {
  *(const char **)(addr + offset) = val;
}

// reflect_get_float reads a double value at the given offset from a struct address.
double reflect_get_float(uintptr_t addr, int offset) {
  return *(double *)(addr + offset);
}

// reflect_set_float writes a double value at the given offset in a struct address.
void reflect_set_float(uintptr_t addr, int offset, double val) {
  *(double *)(addr + offset) = val;
}

// reflect_hash computes a hash for a value using its explicit type name.
// String content is hashed only for the concrete string type. All other
// values use the raw erased word, which is exactly how scalar bit patterns
// and pointer identities are represented at the `any` ABI boundary.
int reflect_hash(void *addrPtr, const char *typeName) {
  if (skink_is_string_type(typeName))
    return skink_hash_string((const char *)addrPtr);
  int64_t addr = (int64_t)(uintptr_t)addrPtr;
  unsigned int raw = (unsigned int)(addr ^ (addr >> 32));
  return (int)(raw & 0x7fffffff);
}

// reflect_equals compares two values using its explicit type name. String
// content is compared only for the concrete string type; all other values
// use raw-word equality. No non-string operand is ever dereferenced.
int reflect_equals(void *a, void *b, const char *typeName) {
  if (a == b)
    return 1;
  if (!a || !b)
    return 0;
  if (skink_is_string_type(typeName))
    return skink_streq((const char *)a, (const char *)b);
  return 0;
}
