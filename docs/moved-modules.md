# Modules moved into the standard library (2026-12)

Several formerly-external packages now ship inside `std/` — imported like
any other stdlib module, no scales fetch required. This document is the
discoverability index the branch review (2026-12-14) asked for.

## Web framework (`std/web/`) — from skink-zilla

| Module | Surface |
|---|---|
| `std/web/ws` | RFC 6455 WebSocket server: `Upgrade` (full §4.2.1 handshake validation), frame read/write, ping/pong, TLS-aware |
| `std/web/cors` | CORS middleware: origin allowlists, preflight handling |
| `std/web/ratelimit` | Rate-limiting middleware (token bucket per key) |
| `std/web/upload` | Multipart form-data parsing (file + field extraction) |
| `std/web/ctx` | Fiber-style request context: accessors, JSON/Text/HTML senders, cookies, redirects, per-request `Locals` store |
| `std/web/app` | Application object: wraps Router+Server, request-time middleware composition, route groups with group middleware, verb helpers, static files |
| `std/web/authz` | Bearer-JWT auth middleware: `RequireAuth`/`RequireClaim`/`RequireRole` with 401/403 gating; claims land in `ctx` Locals as `authz.claim.<key>` + `authz.sub` |

JWT signing/verification and sessions were already covered by
`std/web/auth` (HS256 `JwtSign`/`JwtVerify`, `SessionStore`, CSRF) — the
authz layer builds on those. zilla claims are structured; the std
adaptation uses flat string-map claims, with stringified JSON-array
roles reparsed transparently.

A minimal app:

```skink
import "std/web/app"
import "std/web/ctx"
import "std/web/authz"

fn hello(c: *ctx.Ctx) {
    ctx.Text(c, 200, "hello")
}

pub fn main() {
    a := app.New(8080)
    app.UseWeb(&a, authz.RequireAuth("secret"))
    app.Get(&a, "/", hello)
    app.Listen(&a)
}
```

## Media / ML — from skink-cv, skink-audio, skink-tts, skink-stt, skink-vox

| Module(s) | Surface |
|---|---|
| `std/cv_*` | Computer vision core: image containers, PNG/JPEG codecs, transforms, drawing |
| `std/au_*` | Audio: PCM containers, WAV, effects, mixing (WSOLA/reverb documented as absent) |
| `std/tts_*` | Text-to-speech: template/espeak/piper-style backends, REST/proc/http interfaces |
| `std/stt_*` | Speech-to-text: whisper.cpp-style backends, REST/proc/http interfaces |
| `std/vox/` | Voice pipeline combining stt/tts with model management (multi-file module, models ship in releases; test fixtures do not) |

## Utility — from skink-nest

| Module | Surface |
|---|---|
| `std/nest*` | Nested data structure helpers (39 tests moved with it) |

## Layout note

cv/audio/tts/stt landed flat in `std/` with prefixed filenames
(`std/au_pcm`, `std/cv_png`) consistent with the existing flat stdlib;
vox uses a subdirectory because it is a multi-file module. Import paths
are public surface — treat them as stable.
