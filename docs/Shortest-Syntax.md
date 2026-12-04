# C++ shortest syntax

This document describes the import-free route source accepted by `ll-cpp`. Source may use a `.cpp` filename for launcher compatibility, but it is not C++ until the launcher detects a native entrypoint. The parser accepts routes, direct Telegram event names, quoted replies, positional API values, JSON values, modifiers, placeholders, media sequences, and the documented compact actions.

## Routes

Use `/command "reply"`, `text "reply"`, or a Telegram update event such as `poll_answer "received"`. Event filters use `callback_query:approve`; `event:` prefixes, `route`, `handle`, `on`, `>`, and `=>` are invalid. Slash routes infer the API method and positional schema fields. Every generated method has one canonical method-free route: preferred compact actions keep names such as `/photo`, while other routes omit a unique leading API verb (for example `/available-gifts` for `getAvailableGifts`); collisions retain the full lowercase kebab-case method name. The route catalog is resolved against the live API schema at startup. `/send "Choose" [Yes:yes]` is the inline-keyboard shorthand. `/photo "caption" media`, `/document`, `/video`, `/audio`, and `/voice` require caption before media. `/location` takes latitude then longitude, `/poll` takes question then options, and `/album` takes 2–10 typed entries.

Supported compact actions include send, pin, help, photo, document, video, audio, voice, location, poll, album, edit, reply, forward, copy, updates, webhook, off, ban, count, callback_query, and inline_query. Every other route is resolved from the live API schema at startup. Unknown methods, missing required values, excess values, wrong scalar/container types, invalid Telegram ranges, malformed JSON, named `name=value` arguments, and method-call wrappers are rejected.

## Values, modifiers, and placeholders

Quoted strings support escapes and multiline text. Bare atoms, numbers, booleans, URLs, local upload paths, and JSON arrays/objects are accepted. `HTML`, `MARKDOWN`, `MARKDOWNV2`, `mute`/`silent`/`quiet`, `notify`/`unmute`, `pin`, and `alert` are order-independent where valid. A local upload must resolve below `Config::upload_root` and must be a regular file of at most 16 MiB.

Placeholders include `{text}`, `{chat_id}`, `{update_id}`, `{user_id}`, `{message_id}`, `{event_id}`, event-specific IDs, `{data}`, `{query}`, and `{invoice_payload}` when present. Expansion is exactly one pass. Inserted text is not scanned again, and a missing placeholder raises an error.

## Intentional language exception

The C++ runner rejects every embedded foreign-language block and target reference. `@lua bot { ... }`, `@language name { ... }`, and `/buy lua:purchase` fail with an explicit diagnostic. This language-runtime exclusion is intentional. It is not the only implementation difference: see the [conformance matrix](CONFORMANCE-MATRIX.md) for configuration, storage, cluster-coordination, and policy limitations.
