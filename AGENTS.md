# AGENTS.md

Guidance for AI coding agents working in **wolfram**.

## Project overview

Primarily C AT Protocol SDK: client-side, wire-level implementation (XRPC, OAuth/DPoP, identity, repos/MST/CAR, firehose/Jetstream, moderation, CLI, generated clients). Not a port of the PDS/AppView/Ozone backends.

- Language: C
- Default branch: main

## Working rules

- Inspect the README, manifests, CI workflows, and nearby code before editing.
- Preserve existing architecture, naming, formatting, and error-handling conventions.
- Use project scripts for validation; never claim checks you did not run.
- Build incrementally: keep the build directory and use compile and build caching, so only what changed is rebuilt. A failed step never restarts the whole build from scratch: fix that step and resume.
- Keep changes scoped and update tests or documentation when behavior changes.
- Use feature branches and pull requests.
- Treat generated files, credentials, deployment configuration, and release metadata as sensitive.

<!-- flow:begin -->
## Unified flow (canonical: ewanc26/wolfram, docs/flow.md)

This block is byte-identical in every repo of the stack and is drift-checked by CI. Do not edit a copy; change it by PR to wolfram, then copy it out.

- Branch from main as `<type>/<slug>`. Types: feat fix docs ci chore refactor test perf build ui release (titles and commits also allow revert). Slug: lowercase `a-z 0-9 . _ -`.
- Commit subjects and PR titles are Conventional Commits: `type(scope): summary`. Keep commits focused. Never push an empty commit.
- Agent commits end with the `Co-Authored-By:` and `Claude-Session:` trailers the session supplies. PR descriptions use `.github/PULL_REQUEST_TEMPLATE.md` (What this changes, Verification, Docs) and end with the session link.
- Nothing goes straight to main. Branch, open a PR, wait for green CI, merge the PR with a rebase merge (never squash, never a merge commit). Required checks: `CI gate` and `flow / conventions`.
- A rebase merge lands every commit on main as written, so each commit stands alone: a conventional subject, builds, passes tests. Write review fixes as real conventional commits (`fix(scope): ...`), never "address review".
- Never force-push, so a PR branch is never rebased locally, and never merge main into a PR branch (a merge commit breaks the rebase merge; the flow check fails it). If a PR is behind or conflicted and GitHub can still rebase-merge it cleanly, merge it once CI is green on the current head. Otherwise cut a fresh branch from main, cherry-pick the commits, open a new PR linking the old one, and close the old one with a comment.
- Never merge red. Never force-push. Never skip, disable or delete a test to get green: read the job log, reproduce, fix the root cause, wait, repeat. A red main is fixed before anything else.
- Keep `CHANGELOG.md` current in every PR: a change outside docs/, .github/, test/, tests/ and *.md adds or edits a line under `## [Unreleased]` (Added, Changed, Fixed, Removed, Security), in the owner's voice, linking its PR or issue. A change no user can see says `Changelog: none — <reason>` in the PR body instead. `flow / changelog` enforces both, and that every tag has a section. Never hand-edit a released section; `tools/release.sh prepare` moves Unreleased.
- Update AGENTS.md, README and docs/ in the same PR as the change. AGENTS.md is imperative and exact; README and docs are user-facing prose.
- File issues through the forms in `.github/ISSUE_TEMPLATE/` (bug, enhancement, documentation, refactor, test, chore, parity gap, duplication, needs-owner); blank issues are off and security reports go through the private advisory link in `config.yml`. The forms are canonical in wolfram and drift-checked; only the area options differ per repo, and `python3 tools/repo_sync.py forms apply` writes them.
- Label every issue: exactly one kind (bug, enhancement, documentation, refactor, test, chore, question) and at least one `area: <x>`. The taxonomy is `.github/labels.yml` (canonical in wolfram, drift-checked as `flow / labels and metadata`); add a label there, never ad hoc. Repository description, homepage, topics and features are `.github/repo-metadata.yml`; the owner applies it with `tools/apply-repo-metadata.sh`, because agents cannot write repository metadata.
- State exactly what was verified and where (host, emulator, hardware). Never claim hardware you did not use.
- Releases go through the repo's own release script only, and only after every consumer in the stack has been verified against the change.
- Anything only the owner can supply (credentials, hardware results, money, irreversible actions): file an issue labelled `needs-owner` and move on.
- READMEs and logos follow `docs/house-style.md` (wolfram), checked by `flow / style`.
- No secrets in the repo or its CI. No Vercel. No registry publishing.
<!-- flow:end -->

## Recent history

test(xrpc-server): cover AppView-forwarding request headers

## Rate limits and retries

- `rate_limit.h` owns parsing of the RateLimit-* response headers. Do not re-parse them in a client or a transport; add the field there and the vectors in `test/test_rate_limit.c`.
- `retry.h` owns the bounded retry decision and delay. Keep it pure: no sleeps, threads, clocks or allocation. The caller supplies the attempt count, Reset window and jitter seed.
- The libcurl transport parses the headers and updates the client readback. Async workers must not write that readback, because their client may already be freed; async callers read `wf_response.rate_limit` from the pending result.

## Response headers

- Header capture is opt-in per client; keep it off by default, so code that releases a response field by field does not start leaking.
- A transport that fills a `wf_response` without zeroing it first must set `header_block`, and its `wf_response_free` must release it.
- `src/response_headers.c` is strict C89 and links into every transport, Mac OS 9 included. Do not store headers anywhere else.
- If any header of a response cannot be kept, keep none: a partial set can hide a repeated field from a signature check.

## Service proxying and service auth

- `src/transport/proxy_id.h` owns the atproto-proxy value check. Every way a value reaches the wire (`wf_xrpc_client_set_proxy`, the `_via` calls, `wf_xrpc_proxy_identifier`) goes through it on all three transports. Do not put a proxy header on a request any other way.
- `src/transport/proxy_id.c` is strict C89, in the Mac OS 9 target, `tools/macos9-c89-check.sh` and `tools/embedded-sources.txt`. Keep it libc-only.
- `wf_xrpc_audience_valid` (`proxy_id.c`) owns the service-auth `aud` check; the accepted forms are in `docs/service-proxying.md`. Never default an `aud`, and do not stop accepting a bare DID or `did#service` without an upstream specification.
- `com.atproto.server.getServiceAuth` is answered by the PDS. Send it with no atproto-proxy, never through the client's default proxy: use `wf_agent_query_unproxied` (`src/agent/_internal.h`). `wf_xrpc_query_params_via` with NULL keeps the client's proxy.
- A service-auth token is a bearer credential. Never log it. `wf_agent_service_client_new` returns no client on any error, so a refused exchange sends nothing to the service.
- In the libcurl transport a per-request override must be reapplied to the snapshot taken after a token refresh, or the retry goes to the client's default service. `test_xrpc` checks this.

## Spaces (experimental)

- The `at-uri` and `space-ref` checks in `cpp/wolfram/validate.cpp` parse `at:space/` URIs with `wf_space_uri_parse`.
- Everything under `include/wolfram/spaces/` and `src/spaces/` is experimental. Say so in every new header; `docs/spaces.md` records the upstream revisions it follows. Move the revisions and the code together.
- `src/spaces/uri.c` is console-buildable and listed in `tools/embedded-sources.txt`. Keep it free of OpenSSL, cJSON and POSIX.
- Vectors in `test/vectors/spaces/` come from the field guide or the reference `@atproto/space` package. Never regenerate an expected value from Wolfram's own output.
- `wf_syntax_aturi_parse` is for public `at://` URIs. Do not teach it `at:space/`: the first DID means something else there.

## Identity lookups

- Handle, DID document and PLC log reads go through `wf_http_get_lookup` (`src/transport/lookup.h`), which sends none of the client's credentials. Keep it that way.

## Blob downloads

- Bytes handed to a `wf_blob_download_run` callback are unverified until it returns `WF_OK`. Never treat them as the blob earlier.
- The request carries no credentials, proxy or labeler header: getBlob needs no auth.
- `wf_http_get_stream` (`src/transport/stream.h`) is the only streaming path. Do not add a second curl setup for one.
- The Wii and Windows transports return `WF_ERR_UNSUPPORTED` for it. Never fake streaming there by buffering the blob.
- Keep the loopback tests in `test/test_blob_download.c` generating the blob as they send it; the memory check depends on it.
- The remove-then-rename fallback lives in `src/repo/blob_replace.h` with the rename passed in, so hosts can test it. Keep it that way.

## Recovery rotation keys

- `plc_recovery.h` owns recovery rotation keys: the secret encoding, the registration check and the rotationKeys update. Consumers (MetalBear first) call it; do not rebuild the rotationKeys array or the update op in a consumer.
- The secret is goat/indigo's private multibase (`z` + base58btc of varint 0x1301 or 0x1306 and the scalar). Do not change it or add a word-phrase form without an owner decision: users write these down, so a format cannot be withdrawn.
- base58 has no checksum. Keep `wf_plc_recovery_key_decode`'s expected-did:key comparison; it is the only thing that catches a typo.
- Validate an update against the previous operation's rotationKeys (`wf_plc_operation_verify_with_keys`), never against its own.
- Vectors: `test/test_key_multibase.c` uses indigo atcrypto's; `test/vectors/plc/rotation_keys.json` holds recorded plc.directory operations. Never take an expected value from Wolfram's own output, and never commit a real private key.
- Do not write `atproto_kem` entries or describe a KEM scheme as implemented. The scheme enum reserves the slot; the semantics are the owner's to decide.
- Do not claim a live PLC directory test until one has been run.

## Fuzzing

- The harnesses are `test/fuzz/fuzz_*.c`, one `LLVMFuzzerTestOneInput` per public decoder, built only with `-DWOLFRAM_BUILD_FUZZ=ON`; `docs/fuzzing.md` is the specification. Keep the option off by default and host-only: never add a fuzz source to `tools/embedded-sources.txt` or a console build.
- Adding a decoder that reads network bytes: add a harness, list it in `test/fuzz/CMakeLists.txt`, add seeds to `test/fuzz/make_seeds.py` and run it. The `fuzz` CI job picks up every `test/fuzz/fuzz_*.c`.
- `fuzz_lex_decode` reads its decoder list from `atproto_lex.h` at configure time. Do not replace that with a hand-written table.
- Seeds come from `test/fixtures/` through the script's own stdlib CBOR encoder. Never write seeds with Wolfram's encoder.
- A finding gets a `fix(<scope>)` commit with a regression test in the decoder's existing test file, its input committed as `test/fuzz/corpus/<harness>/crash-<what>`, and a row in the findings table of `docs/fuzzing.md`. Never delete a `crash-*` input.
- A harness that asserts with `wf_fuzz_check` checks only what the decoder promises. Do not loosen a check to get green; fix the decoder.

## Classic Mac OS 9

- The Mac OS 9 transport uses Open Transport through the external macTLS async stream API.
- Keep the transport cooperative: never add pthreads, blocking socket calls, libcurl, OpenSSL, or modern POSIX APIs to the Mac OS 9 path.
- macTLS owns TLS, certificate validation, entropy, and the Open Transport endpoint; Wolfram owns HTTP/XRPC framing and response parsing.
- Use the application-provided `wf_macos9_set_yield_callback()` hook when a synchronous Wolfram operation must yield to the Mac event loop.
- Do not silently introduce a local OAuth/DPoP dependency into the Mac OS 9 transport. Platinum authenticates through its bridge.
- The transport is strict C89 for CodeWarrior, and CMake enforces it (`C_STANDARD 90`, `C_EXTENSIONS OFF`, `-Wdeclaration-after-statement -Wstrict-prototypes -Wvla`). Keep it that way: no `//` comments, no mid-block declarations, no `snprintf`, `strdup`, `%zu`, VLAs, or C99/POSIX libc.
- Do not reintroduce a cJSON dependency into this target. cJSON is C99 and cannot compile under those settings; the bounded JSON scanner in `xrpc_mac9.c` replaces it.
- Transport-level limits are policies, not conveniences: `https_only` and the response-size cap are checked before any I/O and before the `wf_xrpc_set_handler()` test seam, so neither can be switched off by a handler.
- The public macTLS surface lives in `include/wolfram/macos9_tls.h`; keep `<wolfram/xrpc.h>` free of Mac-specific types.
- Test the transport offline via `wf_xrpc_set_handler()` and the stubs in `test/macos9_mactls_stub.c`. The suite asserts no macTLS entry point is ever called, so a test cannot pass by reaching the network.

## OAuth client

- The client is built on hosted targets, the Wii U and the 3DS (`WOLFRAM_BUILD_OAUTH_CLIENT`); `docs/oauth.md` is its specification for consumers. Keep `test/console_oauth_link.c` referring to every console entry point, and reading each one, or `--gc-sections` drops the check.
- Keys and randomness go through `src/session/oauth/keys.h`. Change both backends together, and keep `test_oauth_keys_mbedtls` passing. Never add an OpenSSL call elsewhere under `src/session/oauth/`: consoles have no OpenSSL.
- Never fall back to `rand()`, a timer or an address when the console CSPRNG is unavailable; fail.
- A refresh token is single use. Do every check that can fail for a passing reason before sending it, allocate nothing that can fail after the reply, and hand rotated sessions to the persist callback before use.
- Pass `wf_oauth_now()`, not `time()`, as `now` to OAuth functions.
- A public client's `wf_oauth_client_auth` sets no `authorization_server_issuer`: without a signing key the pair is refused.
- The hosted node's `test/test_oauth_node.c` runs only in the `Hosted OAuth node` CI job (`WOLFRAM_BUILD_OAUTH_NODE=ON`). Its transport seam in `src/node/oauth_node_internal.h` is for tests alone.
- Console sign-in never asks for `transition:generic`.
- Never call `curl_easy_escape` in code a console builds; the Wii U libcurl returns NULL for some short input. Use `src/transport/percent.h`.

## OAuth relay

- `include/wolfram/oauth/relay.h` owns the console side of the callback relay: the match code, the typed `<code>.<check>`, `takeCallback` and the wait. Clients call it and keep only UI and storage.
- The contract is `docs/oauth.md` in ewanc26/murmur. Change `test/vectors/oauth_relay.json`, this client and that page together; never take an expected value from Wolfram's own output.
- The wait reports `RATE_LIMITED` and `UNREACHABLE` once each until a poll is read, never on every poll, and neither ends it. Append new events; never renumber them.
- `takeCallback` reads once. Keep a failing or unreadable relay non-terminal, so the typed code still works, and never fail a `complete` reply over its `error_description`.
- Never log a state, a code, a typed string or a reply. Keep the stderr-capture test passing.
- Do not claim the relay works: it has not been deployed. Say what was run against.

## OAuth pairing

- The console sign-in contract (`uk.ewancroft.oauth.begin` / `.poll`) is specified once in `docs/oauth-pairing.md` and implemented client-side in `include/wolfram/oauth_pairing.h`. Clients must call it; do not hand-roll the cJSON walk or the poll loop in a consumer.
- Change the contract by changing `test/vectors/oauth_pairing.json` and the doc in the same PR as the node and the client. The vectors are shared with consumers.
- The poll `token` is a bearer credential. Never log it, the pair code, a poll URL or a raw reply. Keep the stderr-capture test passing.
- A 404 on poll is terminal. Do not make the driver retry it.
- A source that console targets must link goes in `tools/embedded-sources.txt` and outside every `NOT:BOOL:WOLFRAM_BUILD_EMBEDDED` block of `CMakeLists.txt`; `tools/embedded-check.sh` enforces it in CI. A header that says it builds on consoles while its source is excluded compiles and then fails to link in the client.

## Client self-update

- Manifest parsing, version comparison and SHA-256 verification live in `include/wolfram/update.h` and are specified in `docs/update.md`. Clients call them; do not re-implement in a consumer.
- `src/update/update_core.c` is strict C89 with no `stdint.h` and is part of the Mac OS 9 target; CI compiles it with `-std=c89 -pedantic-errors`. Keep it that way. `manifest.c` needs cJSON and stays out of that target.
- Change the manifest or version rules by changing `test/vectors/update/*.json` and `docs/update.md` in the same PR. Consumers, including Platinum's TypeScript port, run those vectors.
- Never describe a SHA-256 from the same release as authentication. `signature` is reserved and unverified; do not add a public key to the repo, the owner supplies it.

## Language bindings

- Companion language bindings (`cpp/`, `dotnet/`, `node/`, `rust/`) are wrappers over libwolfram, never reimplementations; the contract for all of them is `docs/bindings-cpp-csharp.md`.
- The Node addon (`node/wolfram_core.c`, built with `-DWOLFRAM_BUILD_NODE=ON`) exposes the update contract, the OAuth pairing parsers (`buildPairBegin`, `parsePairBegin`, `parsePairPoll`; the begin/poll loop stays with the consumer), `postDisplay` over `post_display.h` (the display model of a post from its raw record/embed JSON; fetching, which is network, stays with the consumer), and the offline typed contracts `chatConvoIsGroup`/`chatJoinLinkUrl`/`chatJoinLinkIsEnabled` (`chat_group.h`), `ageassuranceParseBegin`/`ageassuranceParseConfig`/`ageassuranceParseState` (`ageassurance_typed.h`) and `notifV2PreferencesParse`/`notifV2PreferencesBuild`/`notifV2ParsePutActivitySubscription`/`notifV2ParseListActivitySubscriptions` (`notification_v2_typed.h`) to Node. Errors surface as thrown `Error`s whose `code` is the `wf_status` name; it never writes user-facing prose, and it stays synchronous on the JS thread. Every contract it exposes runs its shared vectors through the binding in `node/test/` and in CI, the pairing and display ones included.
- The Rust binding lives in `rust/`: `wolfram-sys` generates the raw declarations with bindgen from `rust/wolfram-sys/wrapper.h`, and `wolfram` is the safe layer. Do not hand-write C signatures in either crate; add a header to `wrapper.h` and a safe function beside it. Build libwolfram first (`cmake -S . -B build && cmake --build build --target wolfram`); `WOLFRAM_LIB_DIR` and `WOLFRAM_INCLUDE_DIR` override the defaults. Run `cargo clippy --all-targets -- -D warnings` and `cargo test --locked` in `rust/`; the `rust` job in `ci.yml` runs both and is in `CI gate`.
- A binding may assert nothing about a status it maps: run the shared vectors it consumes through the binding itself in CI, so a status that changes meaning breaks the binding's tests, not just the C suite's.

## Windows

- `WOLFRAM_BUILD_WINDOWS` is on the embedded axis: it builds the console subset with `crypto_wii.c` on mbedTLS, static only. `docs/windows.md` is the specification of what is in and out; change it in the same PR as the build.
- The Windows build has no network transport. `src/transport/windows_tls.c` implements `wii_tls.h` by opening no connections, on purpose. Do not describe Windows as networked, complete or "fully implemented" anywhere until a real backend replaces it.
- Do not make the Windows build find curl, OpenSSL or anything else through pkg-config or `find_package`: on a cross-build those find the build machine's libraries. Dependencies are fetched and pinned by commit in `CMakeLists.txt`, mbedTLS included.
- Keep `test/windows_smoke.c` linking against every Windows-specific source. The archive cannot show a missing symbol and the test suite is off on the embedded axis, so that program is the only thing in CI that can. Add a call there when adding a Windows backend.
- CI cross-compiles Windows and runs nothing. Say "cross-compiled" or "under Wine" when that is what was done; do not claim a Windows run that did not happen.
- A signature that leaves `crypto_wii.c` must be low-S, because `wf_verify` and the network reject the other form. `wii_normalize_low_s` does it; keep new signing paths going through it.

<!-- allowed-agents -->
## Allowed agents

Only **Claude** (Anthropic) and **Mistral** (Mistral AI) may be used as coding agents in this repository. This rule supersedes any earlier agent-attribution guidance in this file. This limit keeps the repository's contributor list clean: every agent credited in a commit trailer appears as a contributor. It governs commit metadata only, so outside contributors may use any tool, as long as their commits credit only the agents listed here.

- Agent-assisted commits must credit only one of those agents:
  - `Co-Authored-By: Claude <noreply@anthropic.com>`
  - `Co-Authored-By: Mistral Vibe <vibe@mistral.ai>`
- Allowed agent footers are `🤖 Generated with [Claude Code](https://claude.com/claude-code)` and `🤖 Generated with [Mistral Vibe](https://mistral.ai)`.
- Do not add `Co-Authored-By:` trailers, `Generated with` footers, author names, or committer identities for any other agent or AI tool.
- Do not credit another agent in commit metadata.
