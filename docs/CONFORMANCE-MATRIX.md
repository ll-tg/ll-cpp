# C++ conformance matrix

The comparison baseline is the `ll-tg/lazygram` source tree inspected for this audit. The C++ port is constrained to native C++17 and POSIX/OpenSSL facilities. This matrix records verified coverage and known differences; it does not claim complete parity.

| Area | C++ status | Verification |
|---|---|---|
| Import-free launcher and shortest routes | Implemented | `ll-cpp` launcher and DSL tests |
| All live API methods and aliases | Runtime schema fetched from `https://raw.githubusercontent.com/ll-tg/api/main/api.min.json`; canonical aliases and generated positional dispatch | schema startup and API tests |
| Invalid syntax and diagnostics | Implemented, including legacy prefixes, named args, wrappers, duplicate routes, malformed JSON, keyboard shorthand, and missing values | permanent C++ tests |
| Placeholders and nested update access | Implemented for documented scalar fields with one-pass expansion; native handlers retain full payload | dispatch tests |
| Messages, media, captions, albums, sequences | Implemented with caption ordering, URL/file-id/local upload handling, album constraints, and modifiers | API/action tests |
| Replies, forwards, copies, edits, deletes | Implemented through typed helpers, shortcuts, and generic schema routes | API/action tests |
| Callbacks and inline queries | Implemented with event-bound IDs and result validation | DSL/API tests |
| Keyboards, polls, locations, permissions | Implemented through compact actions and schema validation; poll question formatting and notification modifiers are forwarded | API validation and poll-modifier regression tests |
| Webhook, polling, TLS/mTLS | Implemented in the native runtime | runtime source and startup checks |
| Durable queue, retries, dead letters | Single-process spool, fsynced frames, crash replay, explicit dead-letter replay, bounded memory-only mode, and restartable queue lifecycle; no shared queue or cluster coordination | queue and runtime tests |
| Storage abstraction | Partial: injected `Storage` exposes `put`, `get`, `erase`, and `close`, is owned/exposed by `Runtime`, and is closed once at shutdown; it does not back the durable queue or reference application persistence | `Storage`, `Runtime::storage()`, lifecycle tests; comparison with `lazygram/storage` |
| Native middleware and audit lifecycle | Implemented with transform/reject middleware and processed/retry/dead-letter/rejected audit events | runtime API and lifecycle tests |
| Process-local interval scheduler integrated with Bot lifecycle | Implemented as a C++17 API; Bot starts it after successful runtime startup and joins it on stop | `test_interval_scheduler_lifecycle`, `test_bot_interval_scheduler_lifecycle`; no persisted daemon schedule configuration or cluster coordination |
| Configuration, metrics, health/readiness | Partial: TOML and environment token override are supported; cluster leases/shared queues, polling offset/limit settings, and TLS certificate auto-reload are absent | target config/runtime compared with reference config and infra |
| Native policy admission and rate decisions | Partial: `PolicyDecision` exposes allow/bucket/cost; `Runtime` evaluates a native hook before enqueue and enforces configured in-process token buckets with monotonic/injectable time; no Lua policy loader, transform/route/principal-capability ACL integration, distributed quota, or outbound global request limiter | policy/rate regression tests; comparison with `lazygram/security` and Lua runtime |
| Language blocks and `@language {}` | **Intentional exception** | rejected with explicit diagnostics |

The matrix does not claim cross-platform certification. The current implementation is Linux/POSIX validated; Windows and macOS require separate transport, TLS, and process-level validation.

## Correct storage and endpoint semantics

`Runtime` accepts a shared `Storage` instance and exposes it through `storage()`. The public storage contract includes `put`, `get`, `erase`, and `close`; it is wired into runtime persistence and is not limited to a get/put-only interface.

The fixed health and readiness endpoints are `/health` and `/ready`. `metrics_path` and `webhook_path` are configurable independently. The generated `src/api_positional_*.inc` files are schema metadata: refresh them whenever the authoritative Telegram schema changes, then rerun the parity and API validation tests.

The installed CMake package is found with `find_package(lazygram CONFIG REQUIRED)` and exports `llcpp::llcpp`. Its generated config calls `find_dependency(Threads)` and `find_dependency(OpenSSL)`, so those requirements are resolved through CMake's normal package mechanism. Consumers can link other native C++ dependencies with their own imported targets; `examples/cmake-consumer/` demonstrates direct OpenSSL use. No package is automatically downloaded or installed by this project.

The C++ Telegram API surface is not a drop-in replacement for the Go HTTP client. Its transport abstraction is intentionally limited to a method name and encoded form body. Unlike `lazygram/api.Client`, it has no distinct GET, JSON, or multipart HTTP helper; checked `Response` type; update-mode guard; call-timing hook; outbound pacing limiter; or HTTP response status/header metadata such as `Retry-After`. No automatic retries are claimed. These capabilities remain unimplemented rather than being simulated through the legacy callback.

## Validation record

In the sandbox, CMake configure/build succeeded, CTest passed (1/1), and the installed-package example consumer configured and built successfully. `git diff --check` passed. Build dependencies (`cmake`, OpenSSL development headers) were installed in the disposable sandbox for verification; they are not added as repository files.
