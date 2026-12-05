# Contributing to Skink

## Development Setup

Skink is self-hosting, so building from source requires an existing stage-0 `skink` binary. Install the latest release or use a previously built compiler, then run:

```bash
make
make test
```

The full self-hosting verification is:

```bash
make stage2
make check
```

## Required Change Hygiene

Every compiler, runtime, or standard-library behavior change must include regression tests. Tests should fail before the fix where feasible and pass after it. New public functions and types require doc comments, and new files require the canonical file-purpose header.

Useful checks before submitting changes:

```bash
bash run_tests.sh
python3 scripts/audit_comments.py
bash tests/build_hygiene_test.sh
```

Use `ASAN=1 bash run_tests.sh` for runtime/memory changes when practical.

## Style

Follow the surrounding Skink, C, and shell style. Keep compiler diagnostics explicit: do not silently skip malformed syntax or silently miscompile valid programs. Prefer safe APIs and byte-exact/length-aware interfaces over deprecated NUL-sensitive forms.

## Security

Do not commit secrets, credentials, or private keys. Report vulnerabilities privately as described in [SECURITY.md](SECURITY.md).
