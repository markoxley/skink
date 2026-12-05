// Copyright 2026 Mark Oxley. All rights reserved.
//
// Project: Skink — A self-hosted, statically-typed programming language
//          targeting LLVM IR, designed for systems programming with
//          modern ergonomics and a Go-inspired syntax.
//
// File:    std/runtime/compress_rt.c
// Purpose: C runtime support for compress rt.
// Author:  Mark Oxley
// Created: 2026
//
// SPDX-License-Identifier: MIT
//
// See the LICENSE file in the repository root for the full license text.

/*
 * Skink compression runtime bindings.
 *
 * This file provides thin C wrappers around the zlib library so that the
 * Skink compiler can emit calls to compression, decompression, and CRC32
 * routines without depending directly on zlib types in generated code.
 *
 * All functions return signed int values suitable for Skink's i32 type.
 * Negative values conventionally signal errors, while non-negative values
 * represent sizes or checksum results.
 */

#include <stdint.h>
#include <zlib.h>

/*
 * Skink_compress_bound
 *
 * Computes an upper bound on the number of bytes required to compress
 * `srcLen` bytes of source data. Callers can use this to allocate a
 * destination buffer large enough for Skink_compress().
 *
 * Parameters:
 *   srcLen - the number of input bytes to be compressed.
 *
 * Returns:
 *   The maximum number of bytes that compression may produce, or -1 for
 *   a negative length or a length whose bound would overflow int32
 *   (compressBound(srcLen) exceeds INT32_MAX for srcLen near 2 GiB —
 *   a wrapped negative bound previously produced an undersized/NULL
 *   destination and a zlib write into it; comp_error.md #154).
 */
// Skink_compress_bound returns the maximum compressed size for srcLen bytes, or -1 for negative/overflowing lengths.
int Skink_compress_bound(int srcLen) {
  if (srcLen < 0 || srcLen > INT32_MAX / 2)
    return -1;
  return (int)compressBound(srcLen);
}

/*
 * Skink_compress
 *
 * Compresses `srcLen` bytes from `src` into `dest` using the default
 * zlib compression level. The destination buffer must be at least
 * Skink_compress_bound(srcLen) bytes long to guarantee success.
 *
 * Parameters:
 *   src     - pointer to the uncompressed input data.
 *   srcLen  - length of the input data in bytes.
 *   dest    - pointer to the output buffer that will hold compressed data.
 *   destCap - capacity of the output buffer in bytes.
 *
 * Returns:
 *   The number of bytes written to `dest` on success, or -1 on failure.
 */
// Skink_compress compresses srcLen bytes from src into dest (default zlib level); dest must be at least Skink_compress_bound(srcLen) bytes.
int Skink_compress(const char *src, int srcLen, char *dest, int destCap) {
  /* Negative lengths/capacities would become huge uLong values in zlib,
   * reading/writing far outside the caller's buffers (comp_error.md
   * #154). Defense in depth — std/compress already validates. */
  if (srcLen < 0 || destCap < 0 || (src && !dest) || (!src && srcLen > 0))
    return -1;
  /* zlib expects the destination length as an in/out parameter. */
  uLongf destLen = destCap;

  int rc = compress((Bytef *)dest, &destLen, (const Bytef *)src, srcLen);
  if (rc != Z_OK)
    return -1;

  return (int)destLen;
}

/*
 * Skink_uncompress
 *
 * Decompresses `srcLen` bytes of zlib-compressed data from `src` into
 * `dest`. The caller must provide a destination buffer large enough to
 * hold the uncompressed output.
 *
 * Parameters:
 *   src     - pointer to the compressed input data.
 *   srcLen  - length of the compressed input in bytes.
 *   dest    - pointer to the output buffer for uncompressed data.
 *   destCap - capacity of the output buffer in bytes.
 *
 * Returns:
 *   The number of bytes written to `dest` on success, or -1 on failure.
 */
// Skink_uncompress decompresses srcLen bytes from src into dest (capacity destCap); returns bytes written or -1 on failure.
int Skink_uncompress(const char *src, int srcLen, char *dest, int destCap) {
  /* Negative lengths/capacities would become huge uLong values in zlib
   * (comp_error.md #154). Defense in depth — std/compress validates. */
  if (srcLen < 0 || destCap < 0 || (src && !dest) || (!src && srcLen > 0))
    return -1;
  /* zlib expects the destination length as an in/out parameter. */
  uLongf destLen = destCap;

  int rc = uncompress((Bytef *)dest, &destLen, (const Bytef *)src, srcLen);
  if (rc != Z_OK)
    return -1;

  return (int)destLen;
}

/*
 * Skink_crc32
 *
 * Computes the CRC-32 checksum of `len` bytes starting at `data`.
 * The checksum is initialized to zero, so this function returns the
 * standalone CRC-32 value of the provided buffer.
 *
 * Parameters:
 *   data - pointer to the input data.
 *   len  - length of the input data in bytes.
 *
 * Returns:
 *   The 32-bit CRC checksum as a signed integer.
 */
// Skink_crc32 returns the standalone CRC-32 checksum of len bytes at data.
int Skink_crc32(const char *data, int len) {
  if (len < 0)
    return 0;
  return (int)crc32(0, (const Bytef *)data, len);
}
