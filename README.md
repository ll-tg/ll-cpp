# ll-cpp

`ll-cpp` is the native C++17 port of [lazygram](https://github.com/ll-tg/lazygram). It keeps lazygram's import-free shortest route syntax and Telegram runtime behavior where those semantics are expressible in native C++. It does **not** implement lazygram native language blocks or `@language { ... }` syntax. The operational, storage, and configuration parity limits are also documented below; this port does not claim complete feature parity.

## Requirements and installation

The supported target is Linux with a C++17 compiler, CMake 3.16 or newer, OpenSSL 3, POSIX threads, and `curl` for Telegram HTTP requests. No Go, Rust, Lua, `.lz` source, Makefile, or local API JSON snapshot is required by this repository.

```sh
git clone https://github.com/ll-tg/ll-cpp.git
cd ll-cpp
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
sudo cmake --install build
```

The `ll-cpp` launcher accepts a complete native C++ entrypoint or a shortest-syntax route source. For native C++, include `<llcpp.hpp>`, construct `llcpp::Bot`, and register routes with `route`, `command`, `text`, or `event`. For a route source, the launcher compiles a temporary C++ registration unit; it never writes generated source into the repository.

### Using ll-cpp from a CMake application

After installing ll-cpp, a C++ application can use `find_package(lazygram CONFIG REQUIRED)` and link the exported `llcpp::llcpp` target. The package config resolves ll-cpp's transitive Threads and OpenSSL dependencies; applications can add other native dependencies using their own CMake imported targets. For example, [`examples/cmake-consumer/`](examples/cmake-consumer/) links `OpenSSL::Crypto` and calls OpenSSL directly alongside the llcpp API. This uses ordinary C++ compilation/linking; it does not install arbitrary packages automatically.

```sh
build/ll-cpp examples/shortest-syntax.cpp --validate
build/ll-cpp examples/example_bot.cpp --token "$TELEGRAM_BOT_TOKEN" --mode polling
```

Use `--help` for launcher options. `--validate` fetches and validates the live API catalog, compiles the source, starts runtime checks, and exits without serving updates.

## Configuration and runtime

`load_config` reads TOML and applies `TELEGRAM_BOT_TOKEN` last. The template is config.toml.example. Supported settings include token, webhook or polling mode, listen address, webhook path and secret, metrics path, durable spool and dead-letter paths, queue capacity, worker count, retry count, polling timeout, upload root, live schema URL, TLS/mTLS certificate paths, and client verification.

The default schema URL is `https://raw.githubusercontent.com/ll-tg/api/main/api.min.json`. `Schema::fetch` retrieves and validates that catalog at runtime; no local JSON snapshot is used. Startup fails with a diagnostic if the catalog cannot be fetched or parsed.

Webhook mode exposes health, readiness, metrics, and the configured webhook endpoint. It validates the secret header, content length, JSON update shape, duplicate queue entries, and queue capacity. Polling mode calls `getUpdates`, advances the offset only for accepted updates, and uses the same durable queue and worker pool. Failed updates are retried up to `max_retries`; exhausted updates are written to the dead-letter file. Queue frames are fsynced and replayed on restart.

Local multipart media is restricted to `upload_root`. Absolute paths, traversal, symlink escapes, missing files, non-regular files, and files larger than 16 MiB are rejected. TLS requires a certificate and private key; mTLS additionally requires a CA and can require a client certificate.

## Shortest syntax

Routes omit Telegram method names and parameter names. Positional values follow the live schema order, with compact profiles for documented shortcuts:

```text
/start "Welcome"
text "You wrote: {text}"
/photo "Photo" https://example.com/photo.jpg
/document "Manual" ./assets/manual.pdf
/location 16.8409 96.1735
/poll "Tea?" [Yes, No]
/send "Choose" [Yes:yes, No:no]
/album [photo:https://example.com/a.jpg, video:BAACAg]
/edit "Updated" 12345 7
/reply "Threaded reply"
/forward
/copy
/updates
/webhook https://example.com/hook
/off
callback_query "Received" alert
inline_query []
```

Quoted strings support escapes and multiline text. Bare atoms, numbers, booleans, URLs, local media paths, and JSON arrays/objects are accepted. `HTML`, `MARKDOWN`, `MARKDOWNV2`, `mute`/`silent`/`quiet`, `notify`/`unmute`, `pin`, and `alert` are order-independent modifiers where applicable. Captions precede media. Albums accept 2–10 items; photos and videos may mix, while audio and document albums are homogeneous. Reply, forward, copy, callback, inline-query, keyboard, poll, location, media, edit, delete, permissions, uploads, and generated API routes are validated before transport.

Placeholders include `{text}`, `{chat_id}`, `{update_id}`, `{user_id}`, `{message_id}`, `{event_id}`, event IDs, `{data}`, `{query}`, and `{invoice_payload}` when present. Expansion is one pass; inserted text is not scanned again. Missing placeholders produce an error. Native C++ handlers can inspect the full update payload and use `Context::action`, `Context::call`, and typed media helpers.

Malformed routes, duplicate routes, legacy separators, `event:` prefixes, method-call wrappers, named API assignments, unknown routes, wrong positional types, missing required fields, invalid modifiers, invalid JSON, invalid uploads, and invalid Telegram ranges fail with line-oriented or route-oriented diagnostics.

## API surface

`llcpp::Api` provides generic `call` plus compatibility aliases and typed helpers for messages, media, albums, edits, keyboards, polls, locations, replies, forwards, copies, callbacks, and inline queries. `Api::canonical_method` accepts Telegram camelCase, snake_case, kebab-case, and documented compatibility aliases. Runtime schema metadata is available through `Runtime::schema()` and is used for generic positional route validation.

`llcpp::DurableQueue` provides bounded push/pop, fsynced persistence, replay, acknowledgement, retry, dead-letter behavior, and explicit `replay_dead_letters()` recovery. Empty spool/dead-letter paths select a bounded memory-only queue without filesystem writes. `Runtime` exposes health, readiness, Prometheus-style metrics, reload, polling, webhook serving, worker processing, native `Middleware` transformation/rejection, policy admission, and `AuditHook` lifecycle events (`rejected`, `processed`, `retry`, and `dead-letter`). `Runtime::set_policy_hook` returns a `PolicyDecision` (`allow`, `bucket`, `cost`) before queue admission; configured local token buckets use `set_policy_bucket(name, capacity, refill_per_second)` and may use an injected steady clock with `set_policy_clock`. An empty bucket is unmetered; a named but unconfigured bucket, a negative cost, a denying decision, or a hook exception rejects admission. This is in-process rate limiting, not a distributed quota service. `Bot` provides deterministic first-match dispatch for commands, text, event names, exact event payloads, and regular-expression payload filters.

## Intentional exclusion and known parity limits

The C++ port intentionally rejects lazygram native language blocks and their language-target references:

```text
@language name { ... }
/buy lua:purchase
```

They fail with `native @language blocks are not supported by the C++ runner` or `foreign-language references are not supported by the C++ runner`. Lua policy files, Go/Rust runners, and lazygram's language-process isolation are not part of the C++-only product. The native policy hook is not a Lua-policy engine: transform/route hooks, principal/capability ACL integration, shared cluster quotas, and the reference outbound request-rate controls are still absent. Other verified differences remain: the C++ durable queue is single-process rather than cluster-coordinated; injected `Storage` exposes get/put/erase/close and has runtime ownership/lifecycle integration, but does not back queue or application persistence; and the C++ configuration/runtime does not implement lazygram's cluster leases/shared queues, polling offset/limit settings, or TLS certificate auto-reload. See the CONFORMANCE-MATRIX.md for the scoped comparison. These omissions are not covered by the language-block exclusion and mean the ports are not fully equivalent.

## Tests and audits

```sh
rm -rf build
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug -DBUILD_TESTING=ON
cmake --build build --parallel
ctest --test-dir build --output-on-failure
c++ -std=c++17 -Wall -Wextra -Wpedantic -Werror -Ilib -fsyntax-only src/dsl.cpp src/llcpp.cpp src/launcher/main.cpp
find . -path './.git' -prune -o -path './build' -prune -o \( -name '*.go' -o -name '*.rs' -o -name '*.lua' -o -name '*.py' -o -name '*.js' -o -name '*.ts' -o -name '*.lz' -o -name 'Makefile' \) -print
```

The permanent test executable covers shortest syntax and invalid forms, language-block rejection, aliases, API required-field and range validation, one-pass placeholders, dispatch, queue persistence, webhook JSON validation, configuration, and live schema fetching. See Shortest-Syntax.md, API.md, CONFORMANCE-MATRIX.md, and SECURITY-DEPLOYMENT.md.
