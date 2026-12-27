// Copyright 2026 Mark Oxley. All rights reserved.
//
// Project: Skink — A self-hosted, statically-typed programming language
//          targeting LLVM IR, designed for systems programming with
//          modern ergonomics and a Go-inspired syntax.
//
// File:    std/runtime/sys_rt.c
// Purpose: sys_rt.c — Platform introspection runtime for Skink. Backs the
//          std/runtime module: identifies the host OS and CPU architecture
//          at compile time (preprocessor) and reports per-process values
//          (executable path, CPU count, page size) at run time.
// Author:  Mark Oxley
// Created: 2026
//
// SPDX-License-Identifier: MIT
//
// See the LICENSE file in the repository root for the full license text.

// sys_rt.c — Platform introspection runtime for Skink.
//
// The OS/architecture strings are resolved by the preprocessor so a
// cross-compiled binary reports the target it was built for, not the
// machine that happens to run the compiler. Per-process values come from
// the C library / OS APIs so they reflect the running executable.

#include "skink_compat.h"

#include <stdint.h>

#ifdef _WIN32

// === Windows includes ===
#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
// windows.h comes in via skink_compat.h; GetModuleFileNameA, GetSystemInfo,
// and MAX_PATH are declared there.

#else

// === POSIX includes ===
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifdef __APPLE__
#include <mach-o/dyld.h>   // _NSGetExecutablePath
#include <stdint.h>
#endif

#endif

// Skink_rt_os — name of the operating system this binary was compiled for.
// Values deliberately mirror the release target naming used by release.sh
// ("linux", "darwin", "windows") so a program can compare runtime.OS()
// against the archive suffixes.
const char *Skink_rt_os(void) {
#if defined(_WIN32)
  return "windows";
#elif defined(__APPLE__)
  return "darwin";
#elif defined(__linux__)
  return "linux";
#elif defined(__FreeBSD__)
  return "freebsd";
#elif defined(__OpenBSD__)
  return "openbsd";
#elif defined(__NetBSD__)
  return "netbsd";
#elif defined(__unix__) || defined(__unix)
  return "unix";
#else
  return "unknown";
#endif
}

// Skink_rt_arch — name of the CPU architecture this binary was compiled for.
// Uses the same spelling as uname -m / release.sh ("x86_64", "arm64") so
// values compose with the rest of the toolchain.
const char *Skink_rt_arch(void) {
#if defined(__x86_64__) || defined(_M_X64) || defined(_M_AMD64)
  return "x86_64";
#elif defined(__aarch64__) || defined(_M_ARM64)
  return "arm64";
#elif defined(__arm__) || defined(_M_ARM)
  return "arm";
#elif defined(__i386__) || defined(_M_IX86)
  return "x86";
#elif defined(__riscv) && (__riscv_xlen == 64)
  return "riscv64";
#elif defined(__powerpc64__) || defined(__ppc64__)
  return "ppc64";
#else
  return "unknown";
#endif
}

// Skink_rt_executable_path — absolute path of the running executable,
// returned as a fresh heap allocation on success. Returns the empty string
// when the platform cannot supply the path or memory allocation fails; that
// empty fallback may be static storage, so callers must treat the result as
// borrowed rather than freeing it directly.
char *Skink_rt_executable_path(void) {
#ifdef _WIN32
  // GetModuleFileNameA truncates at the buffer size, so grow until the
  // result fits (n < cap-1 means untruncated).
  DWORD cap = MAX_PATH;
  for (;;) {
    char *buf = (char *)malloc(cap);
    if (!buf) {
      return (char *)"";
    }
    DWORD n = GetModuleFileNameA(NULL, buf, cap);
    if (n == 0) {
      free(buf);
      return (char *)"";
    }
    if (n < cap - 1) {
      return buf;
    }
    free(buf);
    cap *= 2;
    if (cap > 65536) {
      return (char *)"";
    }
  }
#elif defined(__APPLE__)
  // _NSGetExecutablePath reports the required size via bufsize when the
  // buffer is too small; the returned path may contain symlinks, so
  // canonicalise with realpath when possible.
  uint32_t cap = 1024;
  for (;;) {
    char *buf = (char *)malloc(cap);
    if (!buf) {
      return (char *)"";
    }
    if (_NSGetExecutablePath(buf, &cap) == 0) {
      char *resolved = realpath(buf, NULL);
      if (resolved) {
        free(buf);
        return resolved;
      }
      return buf;
    }
    free(buf);
    if (cap > 65536) {
      return (char *)"";
    }
  }
#else
  // Linux exposes the canonical executable path through /proc/self/exe;
  // the BSDs use /proc/curproc/file when procfs is mounted. readlink does
  // not NUL-terminate and truncates silently, so grow the buffer until the
  // result fits.
  size_t cap = 1024;
  for (;;) {
    char *buf = (char *)malloc(cap);
    if (!buf) {
      return (char *)"";
    }
    ssize_t n = readlink("/proc/self/exe", buf, cap - 1);
#if defined(__FreeBSD__) || defined(__NetBSD__) || defined(__OpenBSD__)
    if (n < 0) {
      n = readlink("/proc/curproc/file", buf, cap - 1);
    }
#endif
    if (n < 0) {
      free(buf);
      return (char *)"";
    }
    if ((size_t)n < cap - 1) {
      buf[n] = '\0';
      return buf;
    }
    free(buf);
    cap *= 2;
    if (cap > (1 << 20)) {
      return (char *)"";
    }
  }
#endif
}

// Skink_rt_num_cpus — number of logical CPUs currently online. Always >= 1:
// a process cannot run on zero processors, so a failed query falls back to
// 1 rather than propagating an error value.
long Skink_rt_num_cpus(void) {
#ifdef _WIN32
  SYSTEM_INFO si;
  GetSystemInfo(&si);
  return (long)si.dwNumberOfProcessors;
#else
  long n = sysconf(_SC_NPROCESSORS_ONLN);
  return n > 0 ? n : 1;
#endif
}

// Skink_rt_page_size — OS memory page size in bytes (typically 4096).
// Falls back to 4096 when sysconf fails.
long Skink_rt_page_size(void) {
#ifdef _WIN32
  SYSTEM_INFO si;
  GetSystemInfo(&si);
  return (long)si.dwPageSize;
#else
  long n = sysconf(_SC_PAGESIZE);
  return n > 0 ? n : 4096;
#endif
}

// Skink_sleep_ms is the portable millisecond sleep primitive used by tests
// and runtime support code that must compile identically for POSIX and
// Windows targets. It chunks long requests so the microsecond-based POSIX
// implementation cannot overflow its usecond-sized argument.
void Skink_sleep_ms(int64_t ms) {
  while (ms > 0) {
    int chunk = ms > 1000 ? 1000 : (int)ms;
    SKINK_USLEEP((unsigned long)chunk * 1000ul);
    ms -= chunk;
  }
}

#ifdef _WIN32
// setenv/unsetenv are POSIX-only and absent from the MinGW CRT; os.Setenv
// and os.Unsetenv emit direct externs to them, so provide equivalents via
// the Win32 environment APIs. SetEnvironmentVariableA(NULL value)
// deletes the variable.
int setenv(const char *name, const char *value, int overwrite) {
  if (!overwrite && GetEnvironmentVariableA(name, NULL, 0) != 0) {
    return 0;
  }
  return SetEnvironmentVariableA(name, value) ? 0 : -1;
}

// unsetenv removes a variable from the environment (Windows shim via SetEnvironmentVariableA).
int unsetenv(const char *name) {
  return SetEnvironmentVariableA(name, NULL) ? 0 : -1;
}

// ioctl is POSIX-only; Skink sources extern it for FIONREAD (0x541B) —
// e.g. skink-lsp polls stdin availability in its read loop. Try
// ioctlsocket first (fd may be a socket), then PeekNamedPipe for
// pipe/console handles; report 0 bytes for regular files and other
// handles. Any other request is a Linux-only ioctl (i2c/spi) and fails
// with ENOTSUP, which callers already handle as "unsupported".
int ioctl(int fd, long request, void *argp) {
  if (request == 0x541B /* FIONREAD */ && argp) {
    u_long avail = 0;
    if (ioctlsocket((SOCKET)(intptr_t)fd, FIONREAD, &avail) == 0) {
      *(unsigned int *)argp = (unsigned int)avail;
      return 0;
    }
    HANDLE h = (HANDLE)(intptr_t)_get_osfhandle(fd);
    DWORD navail = 0;
    if (h != INVALID_HANDLE_VALUE &&
        PeekNamedPipe(h, NULL, 0, NULL, &navail, NULL)) {
      *(unsigned int *)argp = (unsigned int)navail;
      return 0;
    }
    *(unsigned int *)argp = 0;
    return 0;
  }
  errno = ENOTSUP;
  return -1;
}
#endif // _WIN32
