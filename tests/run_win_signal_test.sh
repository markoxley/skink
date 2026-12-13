#!/usr/bin/env bash
# Copyright 2026 Mark Oxley. All rights reserved.
#
# tests/run_win_signal_test.sh — Cross-compile tests/win_signal_test.skink
# for Windows x86_64 and execute it under Wine (NewTODO item 2
# regression guard). Skips cleanly when the MinGW toolchain, the mingw
# sysroot, or wine is unavailable. On a real Windows machine the
# produced win_signal_test.exe can be run directly — it prints
# WIN_SIGNAL_TEST_PASS on success.

set -u

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"
SRC="${SCRIPT_DIR}/win_signal_test.skink"

# --- prerequisite: host skink compiler for -emit-ll ---
SKINK_BIN="${SKINK:-$(command -v skink || echo "${ROOT}/skink")}"
if [[ ! -x "${SKINK_BIN}" ]]; then
    echo "SKIP win_signal_test (no skink compiler)"
    exit 0
fi

# --- prerequisite: mingw sysroot ---
MINGW_SYSROOT=""
for candidate in \
    "/usr/x86_64-w64-mingw32/sys-root/mingw" \
    "/tmp/mingw-sysroot/usr/x86_64-w64-mingw32/sys-root/mingw" \
    "$HOME/mingw-sysroot/usr/x86_64-w64-mingw32/sys-root/mingw"; do
    if [[ -d "$candidate" ]] && [[ -f "$candidate/lib/crt2.o" ]]; then
        MINGW_SYSROOT="$candidate"
        break
    fi
done
if [[ -z "$MINGW_SYSROOT" ]]; then
    echo "SKIP win_signal_test (no mingw sysroot)"
    exit 0
fi

# --- prerequisite: wine to execute the cross-compiled binary ---
if ! command -v wine64 >/dev/null 2>&1 && ! command -v wine >/dev/null 2>&1; then
    echo "SKIP win_signal_test (no wine)"
    exit 0
fi
WINE_BIN="$(command -v wine64 || command -v wine)"

WORK="$(mktemp -d /tmp/win_signal_test.XXXXXX)"
trap 'rm -rf "$WORK"' EXIT

# --- emit LLVM IR ---
if ! SKINK_HOME="${ROOT}/std" "$SKINK_BIN" -emit-ll "$SRC" > "${WORK}/win_signal_test.ll" 2>"${WORK}/emit.err"; then
    echo "FAIL win_signal_test (emit-ll failed)"
    cat "${WORK}/emit.err" | head -20
    exit 1
fi
[[ -s "${WORK}/win_signal_test.ll" ]] || { echo "FAIL win_signal_test (empty IR)"; exit 1; }

# --- runtime files: all of std/runtime/*.c except ui_rt.c (SDL2-only),
#     plus the template bridge IR — same selection as build_windows.sh ---
RUNTIME_FILES=""
for f in "${ROOT}"/std/runtime/*.c; do
    case "$(basename "$f")" in
        ui_rt.c) continue ;;
    esac
    RUNTIME_FILES="${RUNTIME_FILES} ${f}"
done
RUNTIME_FILES="${RUNTIME_FILES} ${ROOT}/std/runtime/template_bridge.ll"

# --- cross-compile ---
if ! clang \
    --target=x86_64-w64-mingw32 \
    -Wno-override-module \
    -O2 \
    -I"$MINGW_SYSROOT/include" \
    -I"${ROOT}/std/runtime" \
    -L"$MINGW_SYSROOT/lib" \
    -o "${WORK}/win_signal_test.exe" \
    "${WORK}/win_signal_test.ll" \
    ${RUNTIME_FILES} \
    -lwinpthread -lws2_32 -lssl -lcrypto -lz -lsqlite3 -lbcrypt \
    2>"${WORK}/cc.err"; then
    echo "FAIL win_signal_test (cross-compile failed)"
    head -20 "${WORK}/cc.err"
    exit 1
fi

if ! file "${WORK}/win_signal_test.exe" | grep -q "PE32+"; then
    echo "FAIL win_signal_test (output is not a PE32+ executable)"
    exit 1
fi

# --- stage dependent mingw DLLs beside the exe: wine resolves imports
#     from the executable's directory, and the runtime links openssl,
#     zlib, sqlite3 and winpthread as DLLs ---
for dll in $(objdump -p "${WORK}/win_signal_test.exe" 2>/dev/null | sed -n 's/^\s*DLL Name: //p'); do
    for cand in "$MINGW_SYSROOT/bin/$dll" "/usr/x86_64-w64-mingw32/sys-root/mingw/bin/$dll"; do
        if [[ -f "$cand" ]]; then
            cp -n "$cand" "${WORK}/" 2>/dev/null
            break
        fi
    done
done

# --- execute under wine ---
# The program prints READY once its handlers are registered; we then
# inject CTRL_C by sending a unix SIGINT to the Wine process running the
# exe — the same translation path a terminal Ctrl-C takes through the
# Wine console layer (verified against a C probe: the console control
# handler receives event 0 = CTRL_C_EVENT). GenerateConsoleCtrlEvent is
# not usable for self-injection under Wine (ERROR_INVALID_ACCESS), so
# signal injection is the faithful end-to-end trigger available here.
cd "${WORK}" || exit 1
"$WINE_BIN" ./win_signal_test.exe >"${WORK}/out.txt" 2>/dev/null &
WINE_WRAP=$!

# Wait for READY (handler registration complete).
ready=0
for _ in $(seq 1 100); do
    grep -q '^READY' "${WORK}/out.txt" 2>/dev/null && { ready=1; break; }
    kill -0 "$WINE_WRAP" 2>/dev/null || break
    sleep 0.5
done
if [[ $ready -ne 1 ]]; then
    cat "${WORK}/out.txt" 2>/dev/null
    kill "$WINE_WRAP" 2>/dev/null
    echo "FAIL win_signal_test (no READY marker)"
    exit 1
fi

# Inject SIGINT into every unix process of the wine binary: the launcher
# forwards exec into the real wineserver child, and depending on the
# wine version the exe runs in one or two unix processes.
for pid in $(ps -eo pid,cmd | grep 'win_signal_test\.exe' | grep -v grep | awk '{print $1}'); do
    kill -INT "$pid" 2>/dev/null
done

# Wait for the verdict.
verdict=""
for _ in $(seq 1 40); do
    if grep -q 'WIN_SIGNAL_TEST_PASS' "${WORK}/out.txt" 2>/dev/null; then
        verdict=pass
        break
    fi
    if grep -q 'WIN_SIGNAL_TEST_FAIL' "${WORK}/out.txt" 2>/dev/null; then
        verdict=fail
        break
    fi
    sleep 0.5
done
kill "$WINE_WRAP" 2>/dev/null
pkill -f 'win_signal_test\.exe' 2>/dev/null

cat "${WORK}/out.txt"
if [[ "$verdict" == "pass" ]]; then
    echo "PASS win_signal_test"
    exit 0
fi
echo "FAIL win_signal_test (verdict=${verdict:-timeout})"
exit 1
