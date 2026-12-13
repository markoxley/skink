#!/bin/bash
# Copyright 2026 Mark Oxley. All rights reserved.
#
# Project: Skink — A self-hosted, statically-typed programming language
#          targeting LLVM IR, designed for systems programming with
#          modern ergonomics and a Go-inspired syntax.
#
# File:    tests/pg_live_test.sh
# Purpose: Build and run the std/pg live PostgreSQL integration test. When
#          SKINK_PG_LIVE_DSN is set, uses that server directly. Otherwise,
#          if podman and a local postgres:16 image are available, creates a
#          temporary TLS-enabled server and data volume and cleans them up.
#          External-service dependencies are optional: environments without
#          them receive an explicit SKIP rather than a false failure.
# Author:  Mark Oxley
# Created: 2026
#
# SPDX-License-Identifier: MIT
#
# See the LICENSE file in the repository root for the full license text.

set -u

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
IMAGE="docker.io/library/postgres:16"

TMPDIR_TEST="$(mktemp -d /tmp/skink_pg_live.XXXXXX)"
INIT_NAME="skink-pg-live-init-$$"
LIVE_NAME="skink-pg-live-$$"
VOLUME_NAME="skink-pg-live-data-$$"
USING_CONTAINER=0

cleanup() {
    if [ "$USING_CONTAINER" = "1" ]; then
        podman rm -f "$INIT_NAME" >/dev/null 2>&1 || true
        podman rm -f "$LIVE_NAME" >/dev/null 2>&1 || true
        podman volume rm "$VOLUME_NAME" >/dev/null 2>&1 || true
    fi
    rm -rf "$TMPDIR_TEST"
}
trap cleanup EXIT

DSN="${SKINK_PG_LIVE_DSN:-}"

if [ -z "$DSN" ]; then
    if ! command -v podman >/dev/null 2>&1; then
        echo "SKIP pg_live_test (podman unavailable; set SKINK_PG_LIVE_DSN to run externally)"
        exit 0
    fi
    if ! command -v openssl >/dev/null 2>&1; then
        echo "SKIP pg_live_test (openssl unavailable; set SKINK_PG_LIVE_DSN to run externally)"
        exit 0
    fi
    if ! podman image exists "$IMAGE" >/dev/null 2>&1; then
        echo "SKIP pg_live_test (postgres:16 image not local; not pulling during tests)"
        exit 0
    fi

    USING_CONTAINER=1
    openssl req -x509 -newkey rsa:2048 -nodes \
        -keyout "$TMPDIR_TEST/server.key" -out "$TMPDIR_TEST/server.crt" \
        -days 1 -subj '/CN=localhost' >/dev/null 2>&1
    chmod 644 "$TMPDIR_TEST/server.crt" "$TMPDIR_TEST/server.key"
    podman volume create "$VOLUME_NAME" >/dev/null || {
        echo "FAIL pg_live_test (volume create)"
        exit 1
    }

    # Initialise the database once without SSL. The entrypoint starts the
    # final server with whatever command-line SSL paths are supplied, so
    # copying certificates into the data volume cannot happen in an initdb
    # script before that first start. This two-container dance copies them
    # into place with the right owner/mode and then starts the real server.
    podman run -d --name "$INIT_NAME" \
        -e POSTGRES_PASSWORD=secret -e POSTGRES_USER=alice -e POSTGRES_DB=testdb \
        -v "$VOLUME_NAME:/var/lib/postgresql/data" \
        -v "$TMPDIR_TEST:/certs:ro,Z" \
        "$IMAGE" >/dev/null || {
            echo "FAIL pg_live_test (initial container start)"
            exit 1
        }

    ready=0
    for _ in $(seq 1 60); do
        if podman exec "$INIT_NAME" pg_isready -U alice -d testdb >/dev/null 2>&1; then
            ready=1
            break
        fi
        sleep 1
    done
    if [ "$ready" != "1" ]; then
        echo "FAIL pg_live_test (initial PostgreSQL did not become ready)"
        exit 1
    fi
    podman exec "$INIT_NAME" sh -c \
        'cp /certs/server.crt /var/lib/postgresql/data/server.crt && cp /certs/server.key /var/lib/postgresql/data/server.key && chown postgres:postgres /var/lib/postgresql/data/server.* && chmod 600 /var/lib/postgresql/data/server.*' \
        >/dev/null 2>&1 || {
            echo "FAIL pg_live_test (certificate install)"
            exit 1
        }
    podman stop "$INIT_NAME" >/dev/null 2>&1 || true
    podman rm "$INIT_NAME" >/dev/null 2>&1 || true

    podman run -d --name "$LIVE_NAME" \
        -e POSTGRES_PASSWORD=secret -e POSTGRES_USER=alice -e POSTGRES_DB=testdb \
        -p 127.0.0.1::5432 \
        -v "$VOLUME_NAME:/var/lib/postgresql/data" \
        "$IMAGE" \
        -c ssl=on \
        -c ssl_cert_file=/var/lib/postgresql/data/server.crt \
        -c ssl_key_file=/var/lib/postgresql/data/server.key >/dev/null || {
            echo "FAIL pg_live_test (TLS container start)"
            exit 1
        }

    ready=0
    for _ in $(seq 1 60); do
        if podman exec "$LIVE_NAME" pg_isready -U alice -d testdb >/dev/null 2>&1; then
            ready=1
            break
        fi
        sleep 1
    done
    if [ "$ready" != "1" ]; then
        echo "FAIL pg_live_test (TLS PostgreSQL did not become ready)"
        exit 1
    fi
    port_line="$(podman port "$LIVE_NAME" 5432/tcp 2>/dev/null | head -n 1)"
    port="${port_line##*:}"
    if [ -z "$port" ] || [ "$port" = "$port_line" ]; then
        echo "FAIL pg_live_test (could not discover published port)"
        exit 1
    fi
    DSN="postgres://alice:secret@127.0.0.1:${port}/testdb?sslmode=require"
fi

if ! SKINK_HOME="$ROOT_DIR/std" timeout 240 "$ROOT_DIR/skink" \
    -o "$TMPDIR_TEST/pg_live_test_bin" "$SCRIPT_DIR/pg_live_test.skink" \
    >"$TMPDIR_TEST/compile.log" 2>&1; then
    echo "FAIL pg_live_test (compile)"
    head -30 "$TMPDIR_TEST/compile.log"
    exit 1
fi

if ! SKINK_PG_LIVE_DSN="$DSN" timeout 30 "$TMPDIR_TEST/pg_live_test_bin" \
    >"$TMPDIR_TEST/run.log" 2>&1; then
    echo "FAIL pg_live_test (live PostgreSQL run)"
    cat "$TMPDIR_TEST/run.log"
    exit 1
fi

echo "PASS pg_live_test"
exit 0
