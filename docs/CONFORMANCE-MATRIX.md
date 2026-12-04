# C++ conformance matrix

The C++ port is constrained to native C++17 and POSIX/OpenSSL facilities. This matrix records verified coverage and known differences; it does not claim complete parity.

| Area | C++ status | Verification |
|---|---|---|
| Import-free launcher and shortest routes | Implemented | `ll-cpp` launcher and DSL tests |
| Invalid syntax and diagnostics | Implemented, including legacy prefixes, named args, wrappers, duplicate routes, malformed JSON, keyboard shorthand, and missing values | permanent C++ tests |
| Placeholders and nested update access | Implemented for documented scalar fields with one-pass expansion; native handlers retain full payload | dispatch tests |
| Messages, media, captions, albums, sequences | Implemented with caption ordering, URL/file-id/local upload handling, album constraints, and modifiers | API/action tests |
| Replies, forwards, copies, edits, deletes | Implemented through typed helpers, shortcuts, and generic schema routes | API/action tests |
| Callbacks and inline queries | Implemented with event-bound IDs and result validation | DSL/API tests |
| Keyboards, polls, locations, permissions | Implemented through compact actions and schema validation; poll question formatting and notification modifiers are forwarded | API validation and poll-modifier regression tests |
| Webhook, polling, TLS/mTLS | Webhook and TLS/mTLS endpoints are implemented. Polling supports limit 1..100, timeout <=60s, optional checksummed durable offset, optional webhook deletion without dropping pending updates, and bounded API failure backoff. Telegram 429 `retry_after`/numeric HTTP `Retry-After` delay is honored for safe polling `getUpdates`; a delay above the configured bound or a failed one-time `deleteWebhook` stops polling instead of retrying early/repeating the side effect. | runtime source, polling config/corruption tests, startup checks |
| Durable queue, retries, dead letters | Single-process spool, fsynced frames, crash replay, explicit dead-letter replay, bounded memory-only mode, restartable lifecycle, and bounded exponential handler retry delay; no shared queue or cluster coordination. | queue, retry lifecycle, runtime tests |
| Storage abstraction | Partial: injected `Storage` exposes `put`, `get`, `erase`, and `close`, is owned/exposed by `Runtime`, and is closed once at shutdown; it does not back the durable queue or application persistence. | `Storage`, `Runtime::storage()`, lifecycle tests |
| Native middleware and audit lifecycle | Implemented with transform/reject middleware and processed/retry/dead-letter/rejected audit events | runtime API and lifecycle tests |
| Process-local interval scheduler integrated with Bot lifecycle | Implemented as a C++17 API; Bot starts it after successful runtime startup and joins it on stop | `test_interval_scheduler_lifecycle`, `test_bot_interval_scheduler_lifecycle`; no persisted scheduling or cluster coordination |
| Configuration, metrics, health/readiness | TOML and environment token override; liveness/readiness and Prometheus counters/gauges include queue, retry, dead-letter, webhook and polling state. Polling offsets/limits and retry/pacing settings are configurable. No TLS certificate reload, deployment admin endpoint, systemd install/rolling deploy/TLS-renew tools, or broad host integration. | config/error regressions, runtime support, source inspection |
| Native policy admission and rate decisions | Partial: `PolicyDecision` exposes allow/bucket/cost; `Runtime` evaluates a native hook before enqueue and enforces configured in-process token buckets with monotonic/injectable time. `Api` adds per-client method pacing. No Lua policy loader, transform/route/principal-capability ACL integration, or distributed quota. | policy/rate and API mode/pacing tests |
| Language blocks and `@language {}` | **Intentional exception** | rejected with explicit diagnostics |

The matrix does not claim cross-platform certification. The current implementation is Linux/POSIX validated; Windows and macOS require separate transport, TLS, and process-level validation.

## Correct storage and endpoint semantics

`Runtime` accepts a shared `Storage` instance and exposes it through `storage()`. The public storage contract includes `put`, `get`, `erase`, and `close`. Runtime owns its shutdown lifecycle, but this injected object does not back queue persistence or application state automatically.

The fixed health and readiness endpoints are `/health` and `/ready`. `metrics_path` and `webhook_path` are configurable independently. The generated `src/api_positional_*.inc` files are schema metadata: refresh them whenever the authoritative Telegram schema changes, then rerun the parity and API validation tests.

The installed CMake package is found with `find_package(lazygram CONFIG REQUIRED)` and exports `llcpp::llcpp`. Its generated config calls `find_dependency(Threads)` and `find_dependency(OpenSSL)`, so those requirements are resolved through CMake's normal package mechanism. Consumers can link other native C++ dependencies with their own imported targets; `examples/cmake-consumer/` demonstrates direct OpenSSL use. No package is automatically downloaded or installed by this project.

The C++ Telegram API transport remains intentionally limited to a method name and encoded form body. `Api::Error` preserves Telegram JSON error fields, HTTP status/headers, and curl transport failure status. A bounded explicit read-only allowlist retries 429 responses only when a usable delay is within configuration; side-effecting calls are never retried automatically. Polling honors the same retry delay for `getUpdates` and fails closed rather than repeating failed `deleteWebhook` or retrying beyond its configured delay bound. Remaining exact transport gaps are separate GET/JSON/multipart request APIs, a typed checked-success `Response`, timing hooks, HTTP-date `Retry-After` interpretation, and a public injectable polling transport. This covers only the scoped error/retry slice and does not establish full parity with the reference.

## Validation record

In the sandbox, CMake configure/build succeeded, CTest passed (1/1), and the installed-package example consumer configured and built successfully. `git diff --check` passed. Build dependencies (`cmake`, OpenSSL development headers) were installed in the disposable sandbox for verification; they are not added as repository files.
