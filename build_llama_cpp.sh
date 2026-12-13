#!/usr/bin/env bash
# Copyright 2026 Mark Oxley. All rights reserved.
#
# Build the optional in-process llama.cpp backend used by std/llm.
#
# The script pins upstream llama.cpp to tag b10472 and verifies that the tag
# resolves to the exact commit recorded below before building. It intentionally
# builds only the shared core libraries needed by std/runtime/llm_rt.c; Skink
# itself does not link against llama.cpp and remains buildable without it.
#
# Usage:
#   bash build_llama_cpp.sh
#   SKINK_LLAMA_CPP_LIB="$PWD/vendor/llama.cpp/build-skink/bin/libllama.so" \
#     SKINK_TEST_LLAMA_GGUF=/path/to/model.gguf bash run_tests.sh
#
# Environment overrides:
#   LLAMA_CPP_SRC    source checkout directory (default vendor/llama.cpp)
#   LLAMA_CPP_BUILD  build directory (default $LLAMA_CPP_SRC/build-skink)
#   CMAKE_GENERATOR  optional CMake generator name

set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
TAG="b10472"
PINNED_COMMIT="60eeeb6082c1126bb8bc72902c83123cd056811b"
SRC="${LLAMA_CPP_SRC:-$ROOT/vendor/llama.cpp}"
BUILD="${LLAMA_CPP_BUILD:-$SRC/build-skink}"

need() {
    if ! command -v "$1" >/dev/null 2>&1; then
        echo "build_llama_cpp.sh: required command not found: $1" >&2
        exit 1
    fi
}

need git
need cmake

if [ ! -d "$SRC/.git" ]; then
    if [ -e "$SRC" ]; then
        echo "build_llama_cpp.sh: $SRC exists but is not a git checkout" >&2
        echo "remove it or set LLAMA_CPP_SRC to a clean checkout path" >&2
        exit 1
    fi
    mkdir -p "$(dirname "$SRC")"
    git clone --depth 1 --branch "$TAG" \
        https://github.com/ggml-org/llama.cpp.git "$SRC"
fi

if ! git -C "$SRC" diff --quiet || ! git -C "$SRC" diff --cached --quiet; then
    echo "build_llama_cpp.sh: $SRC has uncommitted changes; refusing to overwrite them" >&2
    exit 1
fi

# Fetch the pinned commit and tag when an existing shallow checkout does not
# have them. The human-readable tag is convenient, but the commit hash is the
# reproducibility pin; fail closed if the two do not agree.
if ! git -C "$SRC" cat-file -e "$PINNED_COMMIT^{commit}" 2>/dev/null; then
    git -C "$SRC" fetch --depth 1 origin "$PINNED_COMMIT"
fi
if ! git -C "$SRC" rev-parse --verify --quiet "refs/tags/$TAG" >/dev/null; then
    git -C "$SRC" fetch --depth 1 origin "tag $TAG"
fi
TAG_COMMIT="$(git -C "$SRC" rev-parse "$TAG^{commit}")"
if [ "$TAG_COMMIT" != "$PINNED_COMMIT" ]; then
    echo "build_llama_cpp.sh: tag $TAG resolves to $TAG_COMMIT, not $PINNED_COMMIT" >&2
    exit 1
fi
git -C "$SRC" checkout --detach "$PINNED_COMMIT"

CMAKE_ARGS=(
    -S "$SRC"
    -B "$BUILD"
    -DCMAKE_BUILD_TYPE=Release
    -DBUILD_SHARED_LIBS=ON
    -DGGML_NATIVE=OFF
    -DGGML_BACKEND_DL=OFF
    -DGGML_BLAS=OFF
    -DLLAMA_BUILD_COMMON=OFF
    -DLLAMA_BUILD_TESTS=OFF
    -DLLAMA_BUILD_TOOLS=OFF
    -DLLAMA_BUILD_EXAMPLES=OFF
    -DLLAMA_BUILD_SERVER=OFF
    -DLLAMA_BUILD_APP=OFF
    -DLLAMA_BUILD_UI=OFF
)
if [ -n "${CMAKE_GENERATOR:-}" ]; then
    CMAKE_ARGS=(-G "$CMAKE_GENERATOR" "${CMAKE_ARGS[@]}")
fi

cmake "${CMAKE_ARGS[@]}"
cmake --build "$BUILD" --target llama --parallel "${LLAMA_CPP_JOBS:-$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 2)}"

LIB=""
for candidate in \
    "$BUILD/bin/libllama.so" \
    "$BUILD/bin/libllama.dylib" \
    "$BUILD/bin/libllama.dll" \
    "$BUILD/libllama.so" \
    "$BUILD/libllama.dylib" \
    "$BUILD/libllama.dll"; do
    if [ -f "$candidate" ]; then
        LIB="$candidate"
        break
    fi
done
if [ -z "$LIB" ]; then
    LIB="$(find "$BUILD" -type f \( -name 'libllama.so' -o -name 'libllama.dylib' -o -name 'libllama.dll' \) | head -n 1)"
fi
if [ -z "$LIB" ]; then
    echo "build_llama_cpp.sh: build finished but libllama was not found under $BUILD" >&2
    exit 1
fi

cat <<MSG
llama.cpp $TAG ($PINNED_COMMIT) built successfully.

Use it with:
  export SKINK_LLAMA_CPP_LIB="$LIB"

For the opt-in native std/llm integration test, also set:
  export SKINK_TEST_LLAMA_GGUF=/path/to/a/model.gguf
MSG
