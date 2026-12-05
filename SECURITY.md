# Security Policy

## Supported Versions

Security fixes are applied to the `main` branch and released in the next numbered Skink release. Only the latest release line is supported.

## Reporting a Vulnerability

Please do not open a public issue for a vulnerability report. Use GitHub's private vulnerability reporting for `markoxley/skink` when available, or contact the maintainer through the GitHub repository profile.

Include:

- the affected version and platform;
- a minimal reproduction or proof of concept;
- the security impact and attack scenario;
- whether the issue requires local code execution, network access, or a malicious package/input.

## Scope

The compiler, runtime, standard library, installer, release tooling, and package-management integration are in scope. Vulnerabilities in third-party tools or libraries should normally be reported upstream, but please report them here as well when Skink's integration makes them exploitable.

## Response Expectations

Reports will be triaged as soon as practical. Confirmed vulnerabilities should receive a fix, regression test, and security-note update before public disclosure whenever possible.
