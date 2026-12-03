# Native C++ API

Include `<llcpp.hpp>` and link `llcpp`, OpenSSL, and pthreads. `Config` contains token, mode, listener, webhook, schema, queue, retry, upload, and TLS settings. `Schema::fetch` downloads and validates the live API catalog; it never reads a checked-in JSON snapshot.

`Api::call(method, form)` is the generic transport entrypoint. `canonical_method` accepts camelCase, snake_case, and kebab-case spellings plus lazygram compatibility aliases such as `poll`, `webhook`, `unwebhook`, `kickChatMember`, and `getChatMembersCount`. Typed helpers cover text, media, albums, replies, forwards, copies, edits, keyboards, polls, locations, callback answers, and inline-query answers. Every call validates required fields, scalar/container types, enums, Telegram bounds, edit targets, media groups, file references, and upload-root policy before transport.

`Context` exposes `update()`, `text()`, `chat_id()`, `placeholder()`, `expand()`, `reply`, `send`, `send_keyboard`, `photo`, `document`, `location`, `poll`, `album`, `edit`, `forward`, `copy`, `action`, and `call`. `Bot` provides deterministic first-match command, text, event, exact payload, and regex-payload dispatch. `Runtime` provides schema startup, bounded workers, webhook/polling, health/readiness, metrics, reload, durable queue, retry, and dead-letter handling.

No C++ API executes foreign-language blocks. The language-block boundary is explicit and intentional.
