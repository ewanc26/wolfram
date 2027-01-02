# Changelog

Everything that changes for someone using Wolfram goes here, newest first, in the [Keep a Changelog](https://keepachangelog.com/en/1.1.0/) shape. Versions follow [semver](https://semver.org/); while the major version is 0, a breaking change bumps the minor. Every pull request that changes code adds a line under Unreleased (the flow check fails it otherwise), and `tools/release.sh` moves Unreleased into a dated section when I cut a release.

## [Unreleased]

## [0.62.0] - 2027-01-02

### Added

- `wf_agent_session_http_status` gives the HTTP status of an agent's last login, resume or restore, so a client can keep a saved session through a server error and still drop it after a refusal ([#466](https://github.com/ewanc26/wolfram/pull/466)).

## [0.61.0] - 2027-01-01

### Added

- A method the server does not implement (501 `MethodNotImplemented`) is now its own failure kind, `WF_FAIL_NO_ENDPOINT`, and `wf_xrpc_last_http_status` gives the status after a call so it can be classified. `docs/pds-assumptions.md` lists what relies on behaviour the protocol roadmap calls vestigial ([#454](https://github.com/ewanc26/wolfram/issues/454)).
- `wf_blob_download_run` streams a blob to a callback instead of into memory, checks it against its CID and size, and continues with a Range request after a broken connection; give it the declared size so that a reply ended only by a close is recognised as cut. `wf_sync_get_blob_to_file` writes one to a file that appears only once verified. The Wii and Windows transports cannot stream yet ([#273](https://github.com/ewanc26/wolfram/issues/273)).
- `wf_agent_post_view` carries `author_following`, the URI of your follow of the post's author, so feed and search results can honour muted words that exclude followed accounts. The struct has grown, so rebuild against the new header ([#448](https://github.com/ewanc26/wolfram/pull/448)).
- The Rust binding gains `update::verify_signature`, the check of an update manifest against its detached Ed25519 signature. The caller supplies the public key ([#387](https://github.com/ewanc26/wolfram/issues/387)).
- The Rust binding's `Session` gains `refresh`, and its XRPC client and sessions are now tested over a real socket as well as the test seam ([#386](https://github.com/ewanc26/wolfram/issues/386)).
- `wf_xrpc_server_set_gzip` lets a server gzip CAR, JSON and text responses for clients that accept it. It is off by default, needs zlib at build time and weakens a handler's strong `ETag` on the responses it compresses. Bodies over 256 KiB are compressed as they are sent ([#283](https://github.com/ewanc26/wolfram/issues/283)).
- `wf_mod_opts_from_json` builds moderation options from saved `getPreferences` and labeler record replies, so a client can keep moderating offline, and `wf_mod_opts_free` frees them ([#381](https://github.com/ewanc26/wolfram/issues/381)).
- `wf_oauth_relay_wait` now reports a rate-limited or unreachable relay as an event, so a client can offer the typed code. The relay is still not deployed, so this has only run against a stand-in on the host ([#419](https://github.com/ewanc26/wolfram/issues/419)).
- `wolfram/oauth/relay.h`: the shared console side of the croft.click OAuth relay, so clients no longer write their own. It gives the match code, checks a typed `<code>.<check>`, polls `takeCallback` and waits for whichever arrives first. The relay is not deployed yet, so this has only run against a stand-in on the host ([#417](https://github.com/ewanc26/wolfram/issues/417)).
- `wf_oauth_scope_allows` (`wolfram/oauth/scope.h`) says whether a granted OAuth scope allows what a client needs, comparing permissions by meaning rather than as strings ([#413](https://github.com/ewanc26/wolfram/issues/413)).
- The Rust binding gains the network OAuth steps (`oauth_net`): discovery of the protected resource and authorization server, the PAR push, the authorization-code exchange, and the refresh grant. PAR, the code exchange and the refresh grant each take a `private_key_jwt` client assertion (`ClientAuth`), so confidential clients can use them. Tokens are redacted in `Debug` ([#386](https://github.com/ewanc26/wolfram/issues/386)).
- The Rust binding gains DPoP keys and proofs (`DpopKey`): ES256 key generate and import, the RFC 7638 thumbprint, the public JWK, and the signed proof JWT. The thumbprint is checked against the RFC 7638 definition ([#386](https://github.com/ewanc26/wolfram/issues/386)).
- The Rust binding gains the offline OAuth pieces: PKCE (`Pkce::generate`, `Pkce::from_verifier`, checked against RFC 7636's own example) and callback validation (`validate_callback`), which checks the one-time state and the issuer ([#386](https://github.com/ewanc26/wolfram/issues/386)).
- The Rust binding gains sessions (`Session`: login, restore, and the JSON form of the credentials) and XRPC procedures (`XrpcClient::procedure`, `Session::procedure`). Restore checks the access token with `getSession` and refreshes only if the server refuses it ([#386](https://github.com/ewanc26/wolfram/issues/386)).
- The Rust binding gains `XrpcClient` with `query`, which issues an `xrpc/{nsid}` GET with parameters and returns the status and body. A non-2xx status is an error with code `WF_ERR_HTTP`. `Session::query` sends one with the session's access token ([#386](https://github.com/ewanc26/wolfram/issues/386)).
- The OAuth client, DPoP and `wf_auth_client` now build on the Wii U and 3DS, with P-256 keys and randomness on mbedTLS. They were in the headers but in no console library ([#404](https://github.com/ewanc26/wolfram/issues/404)).
- OAuth corrects for a wrong console clock: it learns the offset from the server's `Date` header, dates DPoP proofs and expiry with it, and retries a proof refused for being stale (`wolfram/oauth/clock.h`, `wf_response.server_date`; [#404](https://github.com/ewanc26/wolfram/issues/404)).
- `wf_auth_client_set_persist` hands a client every rotated session before the new token is used, and blocks requests until it is stored ([#404](https://github.com/ewanc26/wolfram/issues/404)).
- OAuth sign-in can be bound to the DID the user asked for (`expected_subject`), and the begin result says how long the authorization URL lasts ([#404](https://github.com/ewanc26/wolfram/issues/404)).
- `wolfram/oauth/signin.h`: handle-first sign-in for a console (begin, complete, sign out). It checks the handle against the DID document, binds the session to that DID and refuses `transition:generic` ([#404](https://github.com/ewanc26/wolfram/issues/404)).
- `wf_oauth_signin` carries the authorization server's `issuer`, to compare with the callback's `iss` ([#404](https://github.com/ewanc26/wolfram/issues/404)).
- OAuth sign-in can ask for the callback in the URL fragment (`prefer_fragment`), which keeps the code out of web server logs where the authorization server offers it ([#404](https://github.com/ewanc26/wolfram/issues/404)).
- `wf_agent_set_oauth` runs a `wf_agent` on an OAuth session: its calls, chat included, carry DPoP proofs, tokens are refreshed and stored, and the token is sent only to the account's PDS ([#412](https://github.com/ewanc26/wolfram/issues/412)).
- `wf_wiiu_apply_xrpc_tls_rng` seeds TLS for a plain XRPC client on the Wii U, such as the one OAuth sign-in uses ([#404](https://github.com/ewanc26/wolfram/issues/404)).

### Changed

- A 501 classifies as `no-endpoint` instead of `server`, so `wf_retry_should_retry` no longer retries it. A `switch` over `wf_failure_kind` needs a case for the new value ([#454](https://github.com/ewanc26/wolfram/issues/454)).
- `wf_response` and the OAuth structs have grown, so rebuild everything against the new headers: `wf_response` gains `server_date`; `wf_oauth_authorization_begin_options` gains `prefer_fragment` and `expected_subject`; `wf_oauth_authorization_begin_result` gains `url_expires_in`; `wf_oauth_authorization_state` gains `expected_subject`; `wf_oauth_par_request` gains `response_mode`; and `wf_oauth_server_metadata` gains `response_modes_supported` ([#404](https://github.com/ewanc26/wolfram/issues/404)).
- cJSON is now v1.7.19, from v1.7.18. It reads numbers of any length where it stopped at 63 characters, and refuses to copy an overlapping string or a circular tree. It also drops the test that made the AddressSanitizer run fail ([#409](https://github.com/ewanc26/wolfram/issues/409)).
- A refused refresh token (`invalid_grant`) is now `WF_ERR_AUTH` from `wf_oauth_session_refresh` and `wf_auth_client`, as is a `wf_auth_client` session with no refresh token, so a client can tell a dead session from a passing failure ([#407](https://github.com/ewanc26/wolfram/issues/407)).
- The 3DS build vendors libcurl 8.12.1 instead of using devkitPro's `3ds-curl`, which is 8.4.0. One patch (`tools/patches/`) gives libctru's missing `SO_KEEPALIVE` a no-op fallback. Checked by cross-building the 3DS libwolfram and libcurl with the devkitARM toolchain; not run on hardware. The Wii U still uses devkitPro's 8.7.1 ([#398](https://github.com/ewanc26/wolfram/pull/398)).

### Fixed

- `wf_mst_delete` could leave a tree that differs from one built from the same remaining keys, so the next commit failed Sync 1.1 inversion. Trees already stored in that shape are not repaired ([#460](https://github.com/ewanc26/wolfram/issues/460)).
- `wf_agent_get_service_auth_typed` and `wf_agent_service_client_new` refuse a malformed `aud` with `WF_ERR_INVALID_ARG` instead of sending it. Only a DID or `did#service` is accepted, `#` written raw; `wf_xrpc_audience_valid` checks one and `docs/service-proxying.md` lists the forms ([#453](https://github.com/ewanc26/wolfram/issues/453)).
- A chat DID advertised by a PDS that cannot be addressed is now `WF_ERR_PARSE`. Chat requests went to the default chat service instead ([#453](https://github.com/ewanc26/wolfram/issues/453)).
- On the Wii, mbedTLS is built with its own locking, so connections on several threads no longer fill a shared key cache unguarded. Wolfram now also compiles against the same mbedTLS config as the library. Rebuild it with `tools/build_wii_mbedtls.sh`, and define `MBEDTLS_CONFIG_FILE` to `"mbedtls/wii_config.h"` if your own code uses it. Cross-compiled only; not run on a console ([#444](https://github.com/ewanc26/wolfram/pull/444)).
- On the Wii, `wii_tls_add_ca_pem` can be called while other threads are connecting. It added the certificate to the trust store in place, where a handshake could read it half built ([#442](https://github.com/ewanc26/wolfram/pull/442)).
- The Wii build can verify certificates signed with SHA-384, as P-384 issuers usually are. Its mbedTLS had SHA-384 off, so TLS to such a server failed; rebuild the library with `tools/build_wii_mbedtls.sh` ([#438](https://github.com/ewanc26/wolfram/issues/438)).
- Moderation now reads content-label preferences, muted words and hidden posts in the shapes `getPreferences` really sends. `wf_mod_prefs_from_json` returned `WF_OK` and dropped all three, so `wf_agent_moderate_*` decided with default settings. A preference for a labeler you do not subscribe to is kept in `wf_mod_prefs.other_labelers` and applies if the client adds that labeler, such as Bluesky's own. The struct has grown, so rebuild against the new header ([#429](https://github.com/ewanc26/wolfram/issues/429)).
- Running out of memory while reading global label preferences no longer frees the same block twice ([#429](https://github.com/ewanc26/wolfram/issues/429)).
- `wf_agent_get_record` and `wf_agent_get_feed_generators` are sent as queries; as POSTs a server refused them ([#431](https://github.com/ewanc26/wolfram/issues/431)).
- `wf_agent_moderate_*` fetches each labeler's definitions from the labeler's own repo. It asked for them in the signed-in user's, so custom labels had none ([#431](https://github.com/ewanc26/wolfram/issues/431)).
- The Wii and Wii U random generators now serialise draws from their CTR_DRBG, so TLS handshakes and DPoP signing can run on different threads. Neither was locked before, unlike the 3DS one. The Wii U lock is tested on the host; the Wii one has only been compiled and linked. Neither has run on a console ([#408](https://github.com/ewanc26/wolfram/issues/408)).
- The hosted OAuth node could not finish a sign-in or refresh a session: it gave the request builder an authorization-server issuer with no signing key, which is refused. A refresh that is refused before anything is sent upstream now answers 401 instead of 502, so the client knows to sign in again. The `oauth_session` example now stores rotated tokens. Tested against a stand-in on the host only, not a real server or console ([#414](https://github.com/ewanc26/wolfram/issues/414)).
- An account moved to a data server with another authorization server now fails to refresh with `WF_ERR_AUTH`, not `WF_ERR_PARSE`, so a client can ask the person to sign in again ([#407](https://github.com/ewanc26/wolfram/issues/407)).
- A token reply that cannot be used but carries the new refresh token no longer loses it: `wf_oauth_session_refresh` keeps it, and `wf_auth_client` stores it. Callers that store sessions themselves must do so whenever `refresh_token` changes, even on failure ([#407](https://github.com/ewanc26/wolfram/issues/407)).
- A retried OAuth request now signs a new `private_key_jwt` client assertion instead of sending the same one again ([#407](https://github.com/ewanc26/wolfram/issues/407)).
- A token refresh that finds the account moved to another data server no longer sends the new token to the old one ([#404](https://github.com/ewanc26/wolfram/issues/404)).
- Signing in again with the session's own handle or DID no longer reads freed memory ([#404](https://github.com/ewanc26/wolfram/issues/404)).
- An OAuth session refresh no longer loses the session when the network fails part way: the issuer is checked before the single-use refresh token is spent. A reply that omits a new refresh token keeps the old one ([#404](https://github.com/ewanc26/wolfram/issues/404)).
- The Wii and Wii U random generators no longer stop working after 10,000 draws: the periodic reseed could not succeed because the provisioned seed is used once ([#404](https://github.com/ewanc26/wolfram/issues/404)).
- A 3DS program linking the vendored libcurl no longer fails on an undefined `basename` ([#404](https://github.com/ewanc26/wolfram/issues/404)).
- `wf_auth_client_query_params` no longer writes one byte past the end of the query string it builds ([#404](https://github.com/ewanc26/wolfram/issues/404)).

### Security

- `wf_handle_resolve` refuses anything that is not a handle, returning `WF_ERR_INVALID_ARG` before any lookup ([#446](https://github.com/ewanc26/wolfram/pull/446)).
- Handle, DID document and PLC log lookups send none of the client's access token, proxy or labeler headers. An HTTPS lookup stays on HTTPS through at most 3 redirects, and a plain HTTP lookup follows none. A PLC directory that requires a token on reads will no longer receive one ([#446](https://github.com/ewanc26/wolfram/pull/446)).

## [0.60.0] - 2026-12-21

### Added

- `wf_colibri_space_unserved` reports a stock PDS `InvalidRequest` that says `com.atproto.space.*` is not served, so a Colibri client can treat it as a host mismatch and retry on the other host (the same rule as `isSpaceMethodUnserved` in Colibri's web client). ([#391](https://github.com/ewanc26/wolfram/pull/391))
- `wf_media_url_key` reads the blob identity (`did` and `cid`) from a signed media link as the stable cache key, so callers do not parse the query by hand. ([#391](https://github.com/ewanc26/wolfram/pull/391))
- A Rust binding, in `rust/`: `wolfram-sys` (bindgen over the public headers) and `wolfram`, a safe crate whose errors carry the `wf_status` name. It wraps TIDs and the offline update contract (version comparison, SHA-256, manifest parsing, streaming asset verification), and runs the shared vectors through the crate in CI. Build the C library first; see `docs/bindings-cpp-csharp.md`. ([#385](https://github.com/ewanc26/wolfram/pull/385))
- `wf_handle_set_dns_txt_resolver` replaces the DNS TXT lookup that `wf_handle_resolve` makes first, so an embedding application or a test can supply the `_atproto.<handle>` answer without network access. With NULL the built-in resolver is restored. The setting is process-wide ([#373](https://github.com/ewanc26/wolfram/issues/373)).
- `wf_session_last_http_status` and `wf_session_last_xrpc_error` report the HTTP status and the XRPC error name of the last login or refresh response, so a client can tell a server error or a rate limit from a refusal. The status is 0 when the call got no response. The error name is always the name, where `wf_xrpc_last_error` keeps the server's message when it sends one. ([#371](https://github.com/ewanc26/wolfram/pull/371))
- `wf_session_restore` resumes persisted credentials without rotating the refresh token. It checks the access JWT with `com.atproto.server.getSession` and refreshes only when the server refuses it, so a second process holding the same credentials keeps a valid refresh token. `wf_session_resume` is unchanged and still always refreshes. Clients that run more than one process on one session should use the new call ([#368](https://github.com/ewanc26/wolfram/issues/368)).
- `wf_richtext_grapheme_clusters` counts extended grapheme clusters (UAX #29, revision 49 for Unicode 18.0), so an emoji with a skin tone, a ZWJ family, a flag or a combining accent is one character. It passes Unicode's own GraphemeBreakTest, all 853 cases at every prefix. Invalid UTF-8 counts each bad byte as one cluster. `wf_richtext_grapheme_len` is unchanged: it counts code points, and its callers rely on that. Generated tables come from `tools/gen_grapheme_tables.py`.
- `wf_agent_restore` resumes a saved agent session the way `wf_session_restore` does: no refresh unless the server refuses the access JWT. `wf_agent_resume` is unchanged and still always refreshes. Use the new call for repeated use from one process ([#368](https://github.com/ewanc26/wolfram/issues/368)).

### Changed

- `wf_session_login` returns `WF_ERR_AUTH` for an HTTP 400 or 403 whose XRPC error is a credential error, such as `AuthFactorTokenRequired` (the two-factor prompt), where it returned `WF_ERR_HTTP`. A 5xx and other refusals still return `WF_ERR_HTTP`, now with the status readable. ([#371](https://github.com/ewanc26/wolfram/pull/371))
- `wf_session_refresh` returns `WF_ERR_AUTH` only when it has dropped the session. A 429 now returns `WF_ERR_RATE_LIMIT` (it was `WF_ERR_HTTP`), and any other failure keeps the session. ([#371](https://github.com/ewanc26/wolfram/pull/371))

### Fixed

- `wf_agent_moderate_init_opts` includes the protocol's global label definitions (`!hide`, `!warn`, `graphic-media`, `porn`, ...), which every client knows and which no labeler declares. Without them a label had no definition and was ignored, so a subscribed labeler's `!hide` never filtered anything. Labels from a labeler the user has not subscribed to are still ignored. ([#380](https://github.com/ewanc26/wolfram/pull/380))
- `wf_actor_parse_preferences` reads the labelers preference as the lexicon gives it, an array of objects with a `did` (`app.bsky.actor.defs#labelerPrefItem`). It read only bare DID strings, so an account with a labelers preference failed to parse, and every preference that reads from the same reply (muted words included) failed with it. Bare strings are still read, and the serializer now writes the lexicon shape. ([#379](https://github.com/ewanc26/wolfram/pull/379))
- A muted word now matches a word followed by punctuation and a space, as the header of `muted_words.h` documents: `cat` and `cat.` both match "a cat, sat" and "a cat. sat". Before, only a word at the end of the text matched when punctuation followed it, because the punctuation check measured the rest of the text instead of the word. ([#374](https://github.com/ewanc26/wolfram/pull/374))

## [0.59.0] - 2026-12-16

### Security

- The Wii build's mbedTLS config no longer enables static RSA key exchange. A session key sent under the server's RSA key can be read later if that key is ever broken. The ECDHE suites stay on. ([#319](https://github.com/ewanc26/wolfram/issues/319))
- Every connection that libcurl opens (XRPC, the OAuth and auth clients, and the WebSocket transport) now refuses TLS below 1.2. Before, the floor was whatever libcurl and its TLS library defaulted to, which on the console builds included TLS 1.1. TLS 1.3 is negotiated when the TLS library supports it. ([#318](https://github.com/ewanc26/wolfram/issues/318))

### Added

- `cmake --install` installs libwolfram, its headers and a `wolfram.pc` for pkg-config, and the shared library is versioned by major and minor. Before, it installed only the bundled cJSON. ([#362](https://github.com/ewanc26/wolfram/issues/362), [#365](https://github.com/ewanc26/wolfram/pull/365))
- `wf_did_resolve_raw_status` is `wf_did_resolve_raw` that also gives the HTTP status of a refusal, so a did:plc tombstone can be told from a server fault. ([#364](https://github.com/ewanc26/wolfram/pull/365))
- `wf_did_set_plc_directory` sets the base URL that did:plc documents are fetched from, for a PLC other than the public directory (a sandbox or self-hosted PLC). It defaults to `https://plc.directory`, and `wf_did_plc_directory` returns a heap copy of it (the caller frees it), so it is safe to read while another thread changes it. The setting is process-wide.
- `-DWOLFRAM_BUILD_FUZZ=ON` builds libFuzzer harnesses, under AddressSanitizer and UndefinedBehaviorSanitizer, for every decoder that reads untrusted bytes: firehose, label and chat moderation frames, CAR files, MST and commit blocks, Jetstream messages and all 280 generated lexicon response decoders. A seed corpus built from the existing fixtures is committed and replays on every pull request, and CI fuzzes each harness for a bounded time. It is host-only and off by default. See `docs/fuzzing.md`. ([#274](https://github.com/ewanc26/wolfram/issues/274))
- `wf_xrpc_proxy_identifier` builds the `<did>#<service id>` value of an `atproto-proxy` header, with `WF_PROXY_SERVICE_CHAT` (`bsky_chat`) and `WF_PROXY_SERVICE_LABELER` (`atproto_labeler`) for the two services clients reach that way. It builds on every target, consoles and Mac OS 9 included. ([#271](https://github.com/ewanc26/wolfram/issues/271))
- `wf_xrpc_query_params_via` and `wf_xrpc_procedure_via` send one request to a proxied service, such as a labeler's `<did>#atproto_labeler`, without changing the client's own `atproto-proxy` setting, on all three transports. A NULL proxy sends the request to the PDS itself even through a client that proxies everything, and a retry after a token refresh goes to the same service as the first attempt. ([#271](https://github.com/ewanc26/wolfram/issues/271))
- `wf_agent_query_via` and `wf_agent_procedure_via` send one authenticated agent request through the PDS to a proxied service, such as the chat service or a labeler. ([#271](https://github.com/ewanc26/wolfram/issues/271))
- `wf_agent_service_client_new` asks the PDS for a service-auth token (`com.atproto.server.getServiceAuth`, bound to the service's DID and optionally one method) and returns a client that calls that service directly with it as the Bearer. If the PDS refuses, or replies without a token, you get an error and no client, and nothing is sent to the service. ([#271](https://github.com/ewanc26/wolfram/issues/271))

### Fixed

- An OAuth session (`wf_auth_client`) now sends `Authorization: DPoP <token>` and puts the access token's hash (`ath`) in the DPoP proof, as atproto OAuth requires. It sent `Bearer` with no `ath`, which a conforming PDS rejects. It also re-issues on a nonce only when the nonce changed, so an expired token on a server that repeats its nonce is refreshed instead of failing, and keeps the nonce between calls. `wf_auth_client_query_params` no longer sends `??`, which spoiled the first parameter of every parameterised query. ([#366](https://github.com/ewanc26/wolfram/pull/366))
- `wf_jetstream_event_parse_typed` no longer crashes on an `info` message, which carries no `seq` or `time_us`, and it rejects a `seq` that is not a whole number from 0 to 2^53 instead of converting it with undefined behaviour; a sync-family payload's `seq` gets the same check. Fuzzing found both. ([#274](https://github.com/ewanc26/wolfram/issues/274))
- An OAuth session (`wf_auth_client`) now sends `atproto-accept-labelers` too. 0.48.0 sent it from the plain XRPC client only, so the labels of a subscribed labeler still never reached a client signed in with OAuth. ([#271](https://github.com/ewanc26/wolfram/issues/271))
- `wf_agent_get_service_auth_typed` always sends `getServiceAuth` to the PDS itself. With a session-wide `atproto-proxy` set on the agent's client, the token request used to be forwarded to the proxied service along with everything else. A 200 reply with no `token` is now `WF_ERR_PARSE` instead of an empty token. ([#271](https://github.com/ewanc26/wolfram/issues/271))

### Security

- `wf_xrpc_client_set_proxy` refuses a value that is not `<did>#<service id>`, on all three transports. It used to put any string on the wire, so one holding CR/LF could inject a request header. ([#271](https://github.com/ewanc26/wolfram/issues/271))

## [0.58.0] - 2026-12-08

### Added

- `wf_xrpc_request` carries the request's `Origin` and `Sec-Fetch-Site` headers as `origin_header` and `sec_fetch_site_header`, so a server can refuse a cookie-authorised state change that came from another site. Both are NULL when the client did not send them, which a non-browser client usually does not. ([#344](https://github.com/ewanc26/metalbear/issues/344))
- `wf_colibri_parse_messages`: the typed parse of Colibri's `listMessages` body: attachments, forwards, link cards, labels and suppressed embeds as owned data. The rules about what to show stay with the client. Murmur parses it by hand today. ([#339](https://github.com/ewanc26/wolfram/pull/339))
- `wf_colibri_parse_unread_statuses`: the typed parse of Colibri's `listUnreadStatus` body, with each channel canonicalised. Murmur does not read unread state yet. ([#341](https://github.com/ewanc26/wolfram/pull/341))

## [0.57.0] - 2026-12-08

### Added

- `wf_colibri_parse_communities` (`wolfram/colibri_typed.h`): the typed parse of Colibri's `listCommunities` body, owned and unbounded, with joined Spaces whose AppView did not answer kept as DID-only entries. Murmur parses it by hand today. ([#336](https://github.com/ewanc26/wolfram/pull/336))
- `wf_colibri_parse_channels`: the typed parse of Colibri's `listChannels` body, with each `space` canonicalised. Murmur parses it by hand today. ([#337](https://github.com/ewanc26/wolfram/pull/337))

## [0.56.0] - 2026-12-08

### Changed

- A server with a rate limiter attached now writes `RateLimit-Limit`, `RateLimit-Remaining`, `RateLimit-Reset` and `RateLimit-Policy` on every response that limiter admits, not only on a 429. The response carries the bucket status in a new `wf_xrpc_response` field, `has_rate_status` and `rate_status`, and the server writes the headers just before the response is sent, so they reach the response finalizer too. A 429 still carries `Retry-After`. Code that builds `wf_xrpc_response` by hand should start from `WF_XRPC_RESPONSE_INIT`. ([#256](https://github.com/ewanc26/metalbear/issues/256))

## [0.55.0] - 2026-12-08

### Added

- `wf_colibri_parse_host_mode`, `wf_colibri_write_via_pds`, `wf_colibri_host_mismatch` and `wf_colibri_canonical_space` (`wolfram/colibri_host.h`): the Colibri write-routing rule and the canonical `at:space/...` reference, so clients stop copying them. Murmur carries its own copy until it moves to these. ([#328](https://github.com/ewanc26/wolfram/pull/330))

## [0.54.0] - 2026-12-04

### Changed

- Dependabot branches (`dependabot/...`) are exempt from the `type/slug` branch rule, so `flow / conventions` no longer fails every dependabot PR. Every other branch still has to be `type/slug`. ([#326](https://github.com/ewanc26/wolfram/pull/326))

### Added

- A client can keep response headers: turn on `wf_xrpc_client_set_capture_headers` and read them with `wf_response_header`, which joins a repeated field the way HTTP message signatures expect. Off by default; the Wii, Windows and Mac OS 9 socket transports report it unsupported. `wf_response` gains a field, so rebuild code compiled against the previous header. ([#35](https://github.com/ewanc26/wolfram/issues/35))
- `wf_sha384`, a streaming SHA-384 (FIPS 180-4). CNSA 1.0 and 2.0 approve it, and Murmur needs it for its first-run seed. ([#325](https://github.com/ewanc26/wolfram/pull/325))
- `wolfram/plc_recovery.h` helps you register a rotation key of your own on a did:plc account, as the atproto account-recovery guide recommends. It generates the key and prints its secret in the form `goat key generate` prints. It reads the secret back and refuses one that does not match the did:key you expect, so a mistyped character is caught. It reports whether and at what priority a key is registered. It builds or checks the update that adds or replaces the key, copying every other field forward and refusing an update not signed by a key of the operation before it. `wf_signing_key_to_multibase`/`wf_signing_key_from_multibase` and `wf_plc_operation_verify_with_keys` are the pieces underneath. ([#272](https://github.com/ewanc26/wolfram/issues/272))

### Added

- `wf_media_url_set_variant` rewrites the `variant` of a signed media link, and `wf_media_url_expiry` reads its `exp`. Murmur parses these by hand today. ([#324](https://github.com/ewanc26/wolfram/pull/324))

### Fixed

- A request that carries its own `Authorization` header no longer also sends the client's session: `wf_http_get_with_headers` and the blob upload with headers sent both, and `wf_http_post` only left the session off for that exact capitalisation. ([#35](https://github.com/ewanc26/wolfram/issues/35))

## [0.53.0] - 2026-12-04

### Added

- `wf_agent_new_from_pairing` builds an agent for a completed OAuth-node pairing: pointed at the node, with the CA bundle and TLS RNG if given, and the bearer set. Returns NULL rather than a half-configured agent. Murmur builds this by hand today. ([#322](https://github.com/ewanc26/wolfram/pull/322))

### Added

- Every generated JSON endpoint wrapper also has a `_call_via` variant (`wf_lex_<nsid>_call_via(client, proxy_did, ...)`) that sends the one call through a named service with `wf_xrpc_*_via`, so typed Colibri AppView calls need no hand-built routing. Regenerated `atproto_lex.h` and `atproto_lex.c` with the current generator. ([#321](https://github.com/ewanc26/wolfram/pull/321))

## [0.52.0] - 2026-12-04

### Added

- Colibri's `social.colibri.beta.*` lexicons are vendored under `lexicons/social/colibri/` (MIT, from colibri-social/api at ca427b5), with typed wrappers in `atproto_lex.h`. Murmur reads and writes Colibri through them. ([#316](https://github.com/ewanc26/wolfram/pull/316))
- `wf_xrpc_query_params_via` and `wf_xrpc_procedure_via` send one XRPC request through a named service and restore the client's own proxy afterwards on every path, so a later call cannot inherit the route. Murmur needs this for Colibri's AppView reads and writes ([#315](https://github.com/ewanc26/wolfram/pull/315)) (Murmur, pending its PR)

### Fixed

- `wf_agent_login_discovered` now sends the login to the account's own PDS. It used to send it to the host the agent was created with, which refused accounts living anywhere else. ([#314](https://github.com/ewanc26/wolfram/pull/314))

## [0.51.0] - 2026-12-01

### Added

- The vendored lexicons and generated wrappers now follow `bluesky-social/atproto@fe4a2fe`, which has the Spaces beta: `com.atproto.space.*`, `memberspace.*`, `managedspace.*`, `personalspace.*` and `com.atproto.server.reserveKemKey` gain generated types. These wrappers send ordinary XRPC requests: they do not add space credential signatures or check response MACs. `importRepo` and `importSpaceMeta` take STAR archives and have no wrapper yet. ([#35](https://github.com/ewanc26/wolfram/issues/35))
- Lexicon validation checks the `space-ref` string format, and `at-uri` accepts `at:space/` URIs, as upstream does. A space URI with a fragment is still refused. ([#35](https://github.com/ewanc26/wolfram/issues/35))

### Changed

- Regenerating the wrappers picks up other upstream lexicon changes since the last bump, so generated types outside Spaces changed too. ([#35](https://github.com/ewanc26/wolfram/issues/35))

### Removed

- Breaking: upstream dropped `accountStats` and `recordsStats` from `tools.ozone.moderation.defs`, so `wf_lex_tools_ozone_moderation_defs_account_stats` and `wf_lex_tools_ozone_moderation_defs_records_stats` are gone. ([#35](https://github.com/ewanc26/wolfram/issues/35))

### Fixed

- XRPC query parameters are percent-encoded without `curl_easy_escape`. On the Wii U libcurl build that call returned NULL for some short inputs, which surfaced as `WF_ERR_ALLOC` (out of memory) and failed list loads. The encoder gives the same output for the inputs checked, and the per-query `curl_easy_init` is gone. ([#311](https://github.com/ewanc26/wolfram/pull/311))

### Fixed

- `wf_image_decode_rgba` no longer allocates the full-size RGBA image for a JPEG that is downscaled. The JPEG is resampled and converted one source row at a time into the destination box sums, so the transient falls from the full source to the component planes plus the thumbnail: a 1920x1080 JPEG to 360 px peaked at 11.5 MB and now peaks at 3.5 MB on the host. Output is bit-identical to decoding then downscaling. PNG and other formats still decode whole. ([#308](https://github.com/ewanc26/wolfram/issues/308))
- `wf_xrpc_client_set_ca_bundle` now clears libcurl's default CA directory (`CURLOPT_CAPATH`) for XRPC requests. A libcurl build that compiles in a default directory, such as the Wii U build with mbedTLS, loads that directory whenever verification is on, and fails the whole TLS setup with `CURLE_SSL_CACERT_BADFILE` when it is missing, even when the custom bundle is valid. Verification stays on, and the custom bundle is the only trust store in use. ([#307](https://github.com/ewanc26/wolfram/pull/307))

## [0.50.1] - 2026-11-29

### Fixed

- Jetstream no longer fails to link on the Wii U. Its reconnect clock called `timespec_get`, which devkitPPC's C library does not provide, so a Wii U program that used Jetstream (0.50.0's live-update stream) could not link. The Wii U now reads the same platform clock as Windows. ([cobalt#299](https://github.com/ewanc26/cobalt/issues/299))

## [0.50.0] - 2026-11-29

### Added

- `wf_websocket_connect_with_tls` connects a WebSocket with the trust store and, on the Wii U, the handshake RNG that the XRPC transport already takes. `wf_jetstream_options` gains `ca_bundle`, `tls_rng` and `tls_rng_userdata`, which every reconnect uses. Without them a `wss://` connection on a console with no system trust store fails verification, and its handshake draws from libcurl's own entropy. ([cobalt#299](https://github.com/ewanc26/cobalt/issues/299))
- `wf_xrpc_server_set_response_finalizer` runs once on every HTTP XRPC response just before it is queued (handler, fallback, framework 400/401/404/429/501 and streaming responses), so a server-wide header is written from one place. A failing finalizer turns the response into a 500 with no headers. WebSocket upgrades, SSE streams and CORS preflights are not finalized. ([#284](https://github.com/ewanc26/wolfram/issues/284))

## [0.49.0] - 2026-11-28

### Added

- `wf_agent_profile` keeps the profile's own `labels` array (`cJSON *labels`, owned, NULL when absent), as the post views already did. A client reads it with `wf_mod_labels_from_cjson` to decide whether to blur an avatar or banner the labeler marked. A non-array `labels` is dropped. ([cobalt#275](https://github.com/ewanc26/cobalt/issues/275))

## [0.48.0] - 2026-11-27

### Added

- `wf_xrpc_client_set_accept_labelers` sends `atproto-accept-labelers` on every XRPC request, on all three transports (curl, the Wii socket transport and Mac OS 9). Without it the AppView attaches only its default labels, so a client could never see labels from a labeler the account subscribes to. A value with a control character is refused, so it cannot inject a header. `wf_http_get_public` never sends it. ([cobalt#275](https://github.com/ewanc26/cobalt/issues/275))

## [0.47.0] - 2026-11-27

### Added

- Experimental support for AT Protocol Spaces, starting with `wolfram/spaces/uri.h`: it parses and builds `at:space/` references and record URIs, on console targets too. In those URIs the first DID is the space authority rather than the author, so `wf_syntax_aturi_parse` keeps handling public `at://` URIs only. See `docs/spaces.md`. ([#35](https://github.com/ewanc26/wolfram/issues/35))
- `-DWOLFRAM_BUILD_SPACES=ON` (hosted builds, off by default) adds the experimental Spaces protocol code. It starts with `wolfram/spaces/lthash.h`, the set hash a space repo's commit summarises its records with. ([#35](https://github.com/ewanc26/wolfram/issues/35))

### Added

- The Windows cross-build now configures and builds, and is in CI: `-DCMAKE_TOOLCHAIN_FILE=.devdeps/windows.cmake -DWOLFRAM_BUILD_WINDOWS=ON` configures and builds with nothing installed but MinGW-w64, as a required `cross-build windows` job. It is the console subset of the library as a static archive, with P-256 and secp256k1 on mbedTLS (fetched and pinned by CMake) randomness from `BCryptGenRandom`, and a platform clock that returns UNIX time, which TIDs are built from. It has no network transport yet: XRPC and WebSocket calls return `WF_ERR_NETWORK` unless the consumer supplies HTTP through `wf_xrpc_set_handler()`, and `-DBUILD_SHARED_LIBS=ON` is refused. `docs/windows.md` lists what is in and out; `test/windows_smoke.c` is linked on every build so a missing Windows backend fails at link time. ([#248](https://github.com/ewanc26/wolfram/issues/248))
- `wf_mod_global_label_defs` builds the protocol's own label definitions (`!hide`, `!warn`, `porn`, `sexual`, `nudity`, `graphic-media`, `gore`), and `WF_MOD_BSKY_LABELER_DID` names Bluesky's moderation labeler. Without them the moderation engine had no definition for the commonest labels and ignored them, so a client got no warning for content those labels mark. `moderation.c` is now on the console must-link list. ([cobalt#275](https://github.com/ewanc26/cobalt/issues/275))
- `wf_agent_post_view` keeps the post's and its author's `labels` arrays (`labels`, `author_labels`), which the typed feed parser used to throw away, as does `wf_agent_thread_post`; and `wf_mod_labels_from_cjson` reads them without a round trip through text. ([cobalt#275](https://github.com/ewanc26/cobalt/issues/275))
- `include/wolfram/repo/block_pager.h`: a bounded LRU pager in front of a consumer-supplied block store — resident under block-count and byte ceilings, fetched by `wf_cid`, writing through on put — so a consumer whose blocks are already durable (MetalBear's SQLite block store is the first customer) can let memory track the working set instead of the repo. Host builds link it; embedded builds do not yet. ([#276](https://github.com/ewanc26/wolfram/issues/276))

### Fixed

- The moderation engine treated a label as self-applied only when the viewer had applied it, so an author's own `porn`, `sexual`, `nudity` or `graphic-media` label on their post was ignored unless the author happened to be a subscribed labeler. Self-labels are now matched against the subject's DID, as upstream does, and `no-self` labels such as `!hide` stay ignored when an author applies them. ([cobalt#275](https://github.com/ewanc26/cobalt/issues/275))
- Signatures from the console crypto backend (`src/crypto/crypto_wii.c`: Wii, Wii U, 3DS and now Windows) are low-S. `wf_sign` returned whichever of the two valid forms mbedTLS produced, so about half of all signatures were ones `wf_verify`, the OpenSSL backend and the network reject. ([#248](https://github.com/ewanc26/wolfram/issues/248))

### Fixed

- `wf_xrpc_server_port` returned 0 for a server started on an ephemeral port when libmicrohttpd was built without `getsockname` support, as Homebrew's 1.0.11 arm64 bottle is. The port is now read from the listening socket in that case. ([#285](https://github.com/ewanc26/wolfram/pull/285))

## [0.46.0] - 2026-11-23

### Added

- `wolfram/rate_limit.h` reads the RateLimit-Limit, Remaining, Reset and Policy headers off XRPC responses into a budget `wf_xrpc_client_get_rate_limit` returns, so a client can pace a burst instead of learning the limit from a 429. Malformed or missing headers stay unknown rather than guessing, and the existing `wf_failure_classify` still reports exhaustion as `WF_FAIL_RATE_LIMIT`. `wolfram/retry.h` adds a bounded retry policy with a caller-set attempt cap, exponential backoff, deterministic jitter and a floor at the server's Reset window; the library never sleeps, the caller does. ([#275](https://github.com/ewanc26/wolfram/issues/275))

## [0.45.0] - 2026-11-11

### Added

- The Node addon (`node/wolfram_core.c`) now exposes the offline typed contracts of `chat_group.h` (`chatConvoIsGroup`, `chatJoinLinkUrl`, `chatJoinLinkIsEnabled`), `ageassurance_typed.h` (`ageassuranceParseBegin`/`Config`/`State`) and `notification_v2_typed.h` (`notifV2PreferencesParse`/`Build`, `notifV2ParsePutActivitySubscription`, `notifV2ParseListActivitySubscriptions`), each running its new shared vectors (`test/vectors/chat_group.json`, `ageassurance.json`, `notification_v2.json`) through the binding in `node/test/` and CI. ([#242](https://github.com/ewanc26/wolfram/issues/242))
- Vendored 16 newer `tools.ozone.*` lexicon documents (all of `tools.ozone.inbox.*` plus `moderation.getAccountPreferences`, `safelink.syncSource`, `server.getCapabilities` and `team.listOnlineMembers`) from upstream atproto and regenerated `atproto_lex.{h,c}`: the corpus now covers 419 lexicons and 334 query/procedure endpoints, with generated wrappers and output decoders for the new JSON bodies. ([#240](https://github.com/ewanc26/wolfram/issues/240))
- Vendored lexicon lookup by NSID: `wf_lexicon_registry_document` returns a loaded document's raw JSON from a registry, and `wf_lexicon_resolve(nsid, corpus_dir, ...)` resolves an NSID against the vendored `lexicons/` tree (env `WF_ATPROTO_LEXICONS` or the compile-time define), returning an owned copy; unknown NSIDs return `WF_ERR_NOT_FOUND`, an unusable corpus `WF_ERR_INVALID_ARG`. Host-only directory loading; console targets load documents from embedded strings and read them back via the registry. Tests cover lookup, replacement and the corpus vectors. ([#238](https://github.com/ewanc26/wolfram/issues/238))

### Changed

- CI installs dependencies through `tools/apt-install.sh`, which skips packages the runner image already provides (the toolchain, clang-18/clang-format-18, libssl-dev, ...) and retries apt for the rest, and the ubuntu jobs are pinned to `ubuntu-24.04`: `ubuntu-latest` moved to Ubuntu 26.04 whose runner DNS cannot reach the Ubuntu archives, so every apt step failed on 2026-11-11. ([#251](https://github.com/ewanc26/wolfram/pull/251))

## [0.44.2] - 2026-10-30

### Added

- The reusable release check takes a `sha` input, defaulting to the commit that triggered the run, and checks that commit's changelog, ancestry and check runs. A repository that repairs a release by dispatch runs from `main` while its tag points at an earlier commit, so without it the shared check would validate the wrong tree. ([#100](https://github.com/ewanc26/wolfram/issues/100))

## [0.44.1] - 2026-10-30

### Added

- The flow now has a reusable release check: `.github/workflows/release-check-reusable.yml` calls `tools/release-check.py` to validate a tag, a non-empty changelog section, that the tagged commit is on `main`, and that named check runs succeeded. Consumers pin the workflow and checker to the same Wolfram tag instead of carrying their own equivalent. ([#100](https://github.com/ewanc26/wolfram/issues/100))

- The hosted OAuth node serves its privacy notice at `/` and `/privacy`, and ships a Docker Compose deployment with a read-only root filesystem, no capabilities, a memory-backed `/tmp` and no state volume. The node disables core dumps, marks itself non-dumpable on Linux and turns the library logger off, so credentials cannot be written to disk or logged. ([#231](https://github.com/ewanc26/wolfram/pull/231))

### Fixed

- Handle resolution waits for both the DNS and well-known lookups before returning. Both threads borrow the caller's client, so the old early return let a caller destroy it while the losing lookup still used it. ([#231](https://github.com/ewanc26/wolfram/pull/231))
- An optional OAuth metadata array may be empty: a PDS publishing `scopes_supported: []` is accepted, while a required array still needs at least one entry. ([#231](https://github.com/ewanc26/wolfram/pull/231))

## [0.44.0] - 2026-10-30

### Added

- `wf_chat_convo` carries a group conversation's name, member counts and join link from its `kind`, and `wolfram/chat_group.h` turns them into what a client draws: `wf_chat_convo_is_group`, `wf_chat_join_link_url`, `wf_chat_join_link_is_enabled` and the `WF_CHAT_JOIN_RULE_*` values. `wf_agent_chat_resolve_member_list` resolves a typed list of handles and DIDs into the member DIDs a group call needs, dropping duplicates and the signed-in account, so every client no longer carries its own splitter and resolver. ([cobalt#107](https://github.com/ewanc26/cobalt/issues/107))

## [0.43.2] - 2026-10-30

### Fixed

- Every source and header ends with a newline. Nine public headers did not, and Clang 16 and older reports that as `-Wnewline-eof`, which `-Wpedantic` promotes, so a consumer built with `-Wpedantic -Werror` failed inside Wolfram's headers. ([#226](https://github.com/ewanc26/wolfram/pull/226))

## [0.43.1] - 2026-10-30

### Fixed

- `wf_agent_get_follows` and `wf_agent_get_followers` read the `follows` and `followers` arrays the endpoints actually send, falling back to `actors`. Every caller saw an empty list with no error, so Cobalt, Indigo and Platinum showed blank follower and following screens. ([#224](https://github.com/ewanc26/wolfram/pull/224))

## [0.43.0] - 2026-10-28

### Added

- The Node addon exposes `postDisplay(recordText?, embedText?)` over `post_display.h`, filling a post's display model (text, createdAt, validated facets, images, embed kind, reply flag, external, video, quote) from raw record/embed JSON text, with `test/vectors/post_display.json` emitted from the C and run through the addon in `node/test/post_display.test.mjs`. `wf_agent_fetch_public` stays out: it is a network call, and the addon is synchronous. ([#222](https://github.com/ewanc26/wolfram/pull/222))

- The Node addon also exposes the OAuth pairing parsers (`buildPairBegin`, `parsePairBegin`, `parsePairPoll` over `oauth_pairing.h`), so a Node consumer drops its port of the pairing contract the way it can already drop the update contract; the begin/poll loop stays with the consumer, and `node/test/oauth_pairing.test.mjs` runs the shared pairing vectors through the addon. ([#221](https://github.com/ewanc26/wolfram/pull/221))

- A Node addon (`node/wolfram_core.c`, built with `-DWOLFRAM_BUILD_NODE=ON`) that compiles libwolfram's update contract (`wf_update_compare_versions`, `wf_update_version_valid`, SHA-256, `wf_update_parse_manifest`, `wf_update_verify_signature`) into a loadable `build/wolfram_core.node`, so a Node consumer runs Wolfram's C instead of carrying a port of it. Every error throws with a `code` holding the `wf_status` name, and `node --test node/test/` drives the update and Ed25519 vectors through the addon itself. Companion-language conventions are in [docs/bindings-cpp-csharp.md](docs/bindings-cpp-csharp.md). ([#219](https://github.com/ewanc26/wolfram/issues/219))

## [0.42.0] - 2026-10-21

### Added

- `wf_embed_video_playlist_duration` returns a video's length in seconds from its HLS playlist body. ([#217](https://github.com/ewanc26/wolfram/pull/217)) The video view carries no duration, so a client fetches the view's `playlist` URI and passes the m3u8 in; the parser sums the `#EXTINF` durations of a finished playlist and does no I/O. A live or empty playlist returns `WF_ERR_NOT_FOUND`.
- `wf_post_embed` now carries a video embed's HLS playlist URI (`video_playlist`), so a client can fetch the playlist and get the duration. Previously the playlist was dropped on the post-view path. ([#217](https://github.com/ewanc26/wolfram/pull/217))

## [0.41.0] - 2026-10-20

### Changed

- The libmicrohttpd shim (used by the Wii U, Wii and 3DS builds) raises its listen backlog from 16 to 128, so a burst of connections waits in the kernel queue rather than being refused. Loopback runs did not drop connections at 16, so the effect on a real network is not measured; [docs/xrpc-shim-benchmark.md](docs/xrpc-shim-benchmark.md) records what was measured. ([#214](https://github.com/ewanc26/wolfram/issues/214))

## [0.40.0] - 2026-10-15

### Fixed

- `wf_agent_create_threadgate` and `wf_agent_create_postgate` wrote the gate under a fresh TID, so the AppView never linked it to its post and the reply controls were not applied. Each gate now takes the post's record key and is written with `putRecord`, as the Bluesky client does. A post in another repo is refused with `WF_ERR_INVALID_ARG`, since the gate is written to the signed-in repo. `wf_agent_set_reply_gate` gets the same fix. ([#203](https://github.com/ewanc26/wolfram/issues/203))
- The hosted OAuth node sends `atproto-proxy: <chat did>#bsky_chat` on `chat.bsky.*` calls, so a console paired through the node can reach DMs. The auth client never sent that header before, so the node's requests were addressed to the PDS without the service identifier. `wf_chat_proxy_identifier`, `wf_chat_nsid_needs_proxy` and `wf_xrpc_client_get_proxy` are new public helpers; the proxy header is sent only on `chat.bsky.*` and not on uploads, which already carry it. ([#197](https://github.com/ewanc26/wolfram/issues/197))

## [0.39.1] - 2026-10-12

### Added

- `wf_xrpc_client_set_proxy` adds an `atproto-proxy` header to an XRPC client, so a client can address one service through another host (the atproto service-proxying rule). Public fetch calls never carry it. ([#196](https://github.com/ewanc26/wolfram/pull/196))

### Changed

- The vendored `base64url` dependency (used for PLC operation signature encoding) is pinned to an immutable commit rather than `master`, so clean configures resolve identical source until it is deliberately updated. ([#198](https://github.com/ewanc26/wolfram/issues/198))
- Chat (DM) calls are addressed to the account's PDS with `atproto-proxy: <chat did>#bsky_chat` rather than dialling the chat service's own host, which the public chat service does not accept. The chat service DID comes from `describeServer`, falling back to `did:web:api.bsky.chat`. The moderation WebSocket, which cannot carry the header on its upgrade, still dials the chat service directly. ([#196](https://github.com/ewanc26/wolfram/pull/196))

## [0.39.0] - 2026-10-08

### Added

- `wf_attach_scan_images_tree` lists the images in a folder and one level down, in the camera layout (`DCIM/<folder>/<image>`), so a picker can offer the console's photos as well as its own folder. Entries from a subfolder are `folder/name`. ([#193](https://github.com/ewanc26/wolfram/pull/193))

## [0.38.2] - 2026-10-08

### Fixed

- The DID document cache's TTLs are guarded by its lock rather than atomics. A 64-bit `time_t` has no lock-free atomic load on the 32-bit PowerPC Wii U, so the library failed to link there once a client resolved a DID (Cobalt's sign-in discovery). ([#191](https://github.com/ewanc26/wolfram/pull/191))

## [0.38.1] - 2026-10-07

### Fixed

- `wf_agent_login_discovered` falls back to the agent's current host when a handle or DID cannot be resolved to a PDS, instead of failing. An account that does not publish a PDS signs in as it did before discovery. ([#189](https://github.com/ewanc26/wolfram/pull/189))

## [0.38.0] - 2026-10-07

### Added

- `wf_agent_login_discovered` signs in with a handle or DID and no service: it resolves the account's PDS from its DID document (`#atproto_pds`), points the agent there, and logs in at that PDS. Clients no longer need the user to type the host their account lives on. ([#187](https://github.com/ewanc26/wolfram/pull/187))

### Fixed

- CI bounds each `apt-get` call to a timeout and retries it three times. A stuck package mirror had left jobs running for an hour, which blocked the release that waits on `CI gate`. ([#186](https://github.com/ewanc26/wolfram/pull/186))

## [0.37.0] - 2026-10-07

### Added

- `wf_post_display` and `wf_post_embed` now carry a video embed's poster frame, alt text and aspect ratio (`video_thumb`, `video_alt`, `video_width`, `video_height`), so a client that cannot play video can still draw the poster. The playlist is not kept. ([#184](https://github.com/ewanc26/wolfram/pull/184))

## [0.36.2] - 2026-10-07

### Changed

- I've split `profile_tab.c` so the tab names, filters and cycle (`wf_profile_tab_name`, `_filter`, `_next`) can be linked without the agent; `wf_agent_get_profile_tab_typed` is in `profile_tab_fetch.c`. No API change. ([#182](https://github.com/ewanc26/wolfram/pull/182))

## [0.36.0] - 2026-10-07

### Added

- I've added `wolfram/profile_tab.h`: the Posts, Replies, Media and Likes tabs of a profile (`wf_profile_tab_name`, `_filter`, `_next`) and `wf_agent_get_profile_tab_typed`, which fetches one page of a tab. Cobalt carried this alone; Indigo had only the Posts tab. ([#179](https://github.com/ewanc26/wolfram/pull/179))

## [0.35.0] - 2026-10-07

### Added

- I've added `wolfram/saved_feeds.h`: `wf_agent_get_saved_feeds` returns the account's saved custom feeds with display names, read tolerantly from the raw preferences (V2, then V1), and `wf_saved_feeds_parse` is the pure JSON half. Cobalt and Indigo each carried the same ~80 lines. ([#177](https://github.com/ewanc26/wolfram/pull/177))

### Changed

- I've replaced the 36 private copies of `strdup` and 38 of `set_string` scattered through `src/` with one `wf_str_dup` and `wf_str_set` in `wolfram/util.h`, and deleted the copies. Behaviour is the same; `wf_str_dup` is NULL-safe and `wf_str_set` leaves the destination alone on an allocation failure, as every copy did. ([#176](https://github.com/ewanc26/wolfram/pull/176))

### Removed

- I've deleted about 1,800 lines of dead code from `src/agent/agent.c` and `post.c`: six blocks under `#if 0` that said they had moved to `post.c`, `feed.c`, `graph.c` and `notification.c`, and the helpers only they used. Nothing a caller can see changes. ([#175](https://github.com/ewanc26/wolfram/pull/175))

## [0.34.0] - 2026-10-07

### Added

- I've added `wf_agent_set_reply_gate` and `wf_reply_gate` (`wolfram/threadgate_postgate.h`): the "everyone, followed and mentioned, or nobody" choice as one call, so a client does not build the threadgate rules itself. ([#173](https://github.com/ewanc26/wolfram/pull/173))

## [0.33.0] - 2026-10-07

### Added

- I've added `wolfram/attach.h`: `wf_attach_mime`, `wf_attach_scan_images` and `wf_agent_upload_image_file`, so a client can list the JPEG and PNG files in a folder (within `WF_ATTACH_MAX_BYTES`) and upload one as an image embed without carrying its own copy. ([#168](https://github.com/ewanc26/wolfram/pull/169))

## [0.32.0] - 2026-10-07

### Added

- I've added `wf_agent_post_thread` (`wolfram/agent.h`): post several texts as a thread, the first as a top-level post and each later one as a reply to the one before it with the first as root, so a client does not have to carry the root/parent bookkeeping. It stops at the first failure and says how many posts went through. ([#166](https://github.com/ewanc26/wolfram/pull/166))

### Fixed

- I've fixed a use-after-free in `wf_xrpc_server_stop`: a WebSocket worker that had already left the stream list could still be about to call `MHD_upgrade_action` when the daemon was stopped and its upgrade handle freed. That was the intermittent `relay_server` segfault on macOS. `stop()` now waits for such workers. ([#164](https://github.com/ewanc26/wolfram/pull/164))

## [0.31.0] - 2026-10-07

### Added

- I've added `wf_muted_list` (`wolfram/muted_words.h`): a fixed-size, allocation-free copy of the account's muted words with `wf_muted_list_from_prefs`, `wf_muted_list_add` and `wf_muted_list_match`, so Cobalt and Indigo stop each carrying the same struct, add function and load from the preferences. ([#161](https://github.com/ewanc26/wolfram/pull/161))

### Changed

- `wf_muted_words_match` no longer has its own matching rules: it adapts the account's mutedWord to `wf_mod_match_mute_words`, the official client's matcher, so Cobalt, Indigo and the moderation code apply the same rules. The visible difference is that punctuation at the ends of a word is ignored (`cat` now matches `cat.` and `(cat)`, still not `cat's`) and a single character matches as a substring. It still takes `now`, so the console's clock decides expiry. ([#159](https://github.com/ewanc26/wolfram/pull/159))
- `wf_failure_classify` reads a `WF_ERR_HTTP` with no HTTP status and no error name as a server failure rather than `other`, so a client that only has the `wf_status` (Indigo's sign-in and feeds) still says the service had a problem. ([#160](https://github.com/ewanc26/wolfram/pull/160))

## [0.30.0] - 2026-10-07

### Added

- I've added `wolfram/drag.h`: `wf_drag_begin`, `wf_drag_move` and `wf_drag_end` turn a finger dragged along a list into whole rows to scroll, with the slop that separates a tap from a drag and the carry between frames, so Indigo and Cobalt scroll their feeds by touch with one implementation. Strict C89. ([#157](https://github.com/ewanc26/wolfram/pull/157))

## [0.29.0] - 2026-10-07

### Added

- I've added `wolfram/cdn.h`: `wf_bsky_cdn_url()` rewrites a `cdn.bsky.app` image URL to another preset (`avatar_thumbnail` is 128 px) and to `@jpeg` or `@png`. A URL with no format comes back as WebP, which `wolfram/image.h` cannot decode, and the full-size presets are far larger than a console can draw; Indigo's avatars failed on both counts. Strict C89, with vectors. ([#152](https://github.com/ewanc26/wolfram/pull/152))

### Fixed

- Decoding a JPEG on a thread made with libctru's `threadCreate` no longer crashes the 3DS build. stb_image's thread-local failure reason corrupted memory there, so Indigo's avatar loader died a moment after its first successful decode. `wf_image_decode_rgba` now builds stb without thread-local storage. Found by running Indigo in Azahar. ([#154](https://github.com/ewanc26/wolfram/pull/154))

## [0.28.0] - 2026-10-06

### Added

- I've added `wolfram/failure.h`: `wf_failure_classify(status, http_status, xrpc_error)` gives one failure kind (bad credentials, network, timeout, TLS, rate limit, server, bad response, not ready, other) and `wf_failure_tag()` a stable tag for it, so Cobalt, Indigo and the rest stop deriving it separately. The mapping is in `docs/failure.md` and pinned by `test/vectors/failure.json`; message text stays in each client. It builds as C89, so the Mac OS 9 target compiles it. ([#145](https://github.com/ewanc26/wolfram/pull/145), [#114](https://github.com/ewanc26/wolfram/issues/114))
- I've added `wf_update_verify_signature()` and `wolfram/ed25519.h`: Ed25519 verification (with its own SHA-512, no OpenSSL or mbedTLS behind it, so the consoles can use it) for a detached `update.json.sig` over the manifest, so an update can be checked against a public key compiled into the client and a replaced release refused. Checked against RFC 8032 vectors and 1500 random signatures against pyca/cryptography. Signing stays in each client's release workflow. ([#148](https://github.com/ewanc26/wolfram/pull/148), [#106](https://github.com/ewanc26/wolfram/issues/106))
- The libcurl transport now reports a failed TLS handshake or certificate check as `WF_ERR_TLS` instead of lumping it in with `WF_ERR_NETWORK`, so a client can tell "the secure connection failed" from "I can't reach it". The console and Mac OS 9 transports still say `WF_ERR_NETWORK` until I can check them on hardware. The C++ and C# status mirrors also gain `WF_ERR_AUTH`, which they were missing. ([#142](https://github.com/ewanc26/wolfram/pull/142), [#141](https://github.com/ewanc26/wolfram/issues/141))

### Fixed

- `tools/repo_sync.py labels apply` now deletes an old label that was meant to be renamed when the new name already exists, but only if no issue still carries it; otherwise it says which issue to relabel. Platinum hit this with `accessibility`. ([#139](https://github.com/ewanc26/wolfram/pull/139))

### Added

- I've added `wolfram/muted_words.h`: one implementation of muted-word matching for the account's preferences, including `actorTarget` (`exclude-following`) and `expiresAt`, which Cobalt's and Indigo's copies never read. ([#137](https://github.com/ewanc26/wolfram/pull/137), [#112](https://github.com/ewanc26/wolfram/issues/112))
- I've added `wolfram/qr.h`: a QR code encoder that returns the module matrix (byte mode, versions 1 to 10, error correction levels L to H), so a client without a browser can show a link as a code to scan. Checked by decoding every version and level with an independent decoder. ([#138](https://github.com/ewanc26/wolfram/pull/138), [#132](https://github.com/ewanc26/wolfram/issues/132))
- I've added `wolfram/time.h`: parse a lexicon `datetime` to Unix seconds (numeric offsets converted, not refused), format one back, and give a short relative age, all without `timegm` or the locale, so Cobalt and Indigo can delete their copies. ([#133](https://github.com/ewanc26/wolfram/pull/133), [#116](https://github.com/ewanc26/wolfram/issues/116))
- I've added `wf_crypto_base64url_decode_strict()`: URL alphabet only, no padding, no length of 1 mod 4, and trailing bits must be zero, so each byte string has exactly one encoding. MetalBear can drop the copy in its OAuth code. ([#134](https://github.com/ewanc26/wolfram/pull/134), [#115](https://github.com/ewanc26/wolfram/issues/115))

### Changed

- A merged release PR now publishes itself: the `release` workflow runs `tools/release.sh publish` once CI is green on the release commit, so a release no longer depends on anyone being able to create one from their own machine. ([#131](https://github.com/ewanc26/wolfram/pull/131)). The changelog drift check gives that workflow 30 minutes to tag a merged release, then fails, so a release that never got tagged turns checks red.

## [0.27.0] - 2026-10-06

### Added

- I've added a client for the sign-in pairing contract the hosted OAuth node speaks: `wolfram/oauth_pairing.h` parses the begin and poll replies and runs the whole begin/poll loop, stopping on a 404 instead of polling a dead code for nine minutes. The contract and its test vectors are in `docs/oauth-pairing.md` and `test/vectors/oauth_pairing.json`. ([#117](https://github.com/ewanc26/wolfram/pull/117), [#101](https://github.com/ewanc26/wolfram/issues/101))
- I've added `wolfram/update.h` for client self-update: release-manifest parsing with a caller policy, semver comparison that refuses malformed versions, and SHA-256 download verification, the core of it in C89 so the Mac OS 9 target can use it. ([#118](https://github.com/ewanc26/wolfram/pull/118), [#106](https://github.com/ewanc26/wolfram/issues/106))
- I've added `wf_websocket_support_detail()`, which says how `wf_websocket_supported()` reached its answer. ([#120](https://github.com/ewanc26/wolfram/pull/120))
- The shared flow for all five repos now lives here: a reusable workflow (conventions, drift, house style, labels and metadata), the PR template, `docs/flow.md`, `docs/house-style.md`, `.github/labels.yml` and `.github/repo-metadata.yml`. ([#102](https://github.com/ewanc26/wolfram/pull/102), [#110](https://github.com/ewanc26/wolfram/pull/110), [#119](https://github.com/ewanc26/wolfram/pull/119))
- I now keep this changelog, and `flow / changelog` checks it on every PR in all five repos: code changes need an Unreleased entry, and every tag needs a section. ([#121](https://github.com/ewanc26/wolfram/pull/121))
- CI now builds and tests on macOS, against both Apple's libcurl and Homebrew's. ([#108](https://github.com/ewanc26/wolfram/pull/108))

### Changed

- `tools/release.sh publish` now lets GitHub create the tag when it creates the release, instead of pushing the tag itself, so it works where `git push` of a tag is refused. ([#126](https://github.com/ewanc26/wolfram/pull/126))
- Issues are filed through nine atomic forms (one per kind, plus parity gap, duplication and needs-owner) instead of the old Markdown templates. Blank issues are off and the contact link is a private security advisory. The forms are shared by all five repos and drift-checked. ([#127](https://github.com/ewanc26/wolfram/pull/127))
- `tools/release.sh` no longer pushes to `main`. A release goes through a `release/vX.Y.Z` pull request, is tagged only on a commit whose `CI gate` is green, and takes its notes from this file. It also refuses to run without `--consumers-verified`. ([#102](https://github.com/ewanc26/wolfram/pull/102), [#121](https://github.com/ewanc26/wolfram/pull/121))

### Fixed

- `wf_agent_set_bearer()` refused every valid DID and handle: it compared the syntax validators, which return nonzero for valid input, against `WF_OK`. Sign-in through the OAuth node could never finish. Cobalt's end-to-end test of the pairing client found it. ([#124](https://github.com/ewanc26/wolfram/issues/124))
- On macOS, Apple's libcurl exports the WebSocket API without supporting it. Wolfram assumed support and the WebSocket tests failed; it now asks libcurl with a probe connect. ([#108](https://github.com/ewanc26/wolfram/pull/108))
- `chat_modevents_sub` hung with any libcurl that completes the loopback upgrade, because the test never published its subscription handle and so could never stop it. (`aabb55e`, https://github.com/ewanc26/wolfram/commit/aabb55e)
- The pairing client and the update module are now linked into console builds; the pairing client first shipped inside the non-console block and failed to link on the 3DS. ([#117](https://github.com/ewanc26/wolfram/pull/117))

## [0.26.0] - 2026-10-05

Released before this changelog existed. The notes, generated from the commit subjects of the time, are on the [release page](https://github.com/ewanc26/wolfram/releases/tag/v0.26.0).

## [0.25.0] - 2026-10-04

Released before this changelog existed. The notes, generated from the commit subjects of the time, are on the [release page](https://github.com/ewanc26/wolfram/releases/tag/v0.25.0).

## [0.24.0] - 2026-10-01

Released before this changelog existed. The notes, generated from the commit subjects of the time, are on the [release page](https://github.com/ewanc26/wolfram/releases/tag/v0.24.0).

## [0.23.1] - 2026-09-24

Released before this changelog existed. The notes, generated from the commit subjects of the time, are on the [release page](https://github.com/ewanc26/wolfram/releases/tag/v0.23.1).

## [0.23.0] - 2026-09-24

Released before this changelog existed. The notes, generated from the commit subjects of the time, are on the [release page](https://github.com/ewanc26/wolfram/releases/tag/v0.23.0).

## [0.22.0] - 2026-09-23

Released before this changelog existed. The notes, generated from the commit subjects of the time, are on the [release page](https://github.com/ewanc26/wolfram/releases/tag/v0.22.0).

## [0.21.3] - 2026-09-23

Released before this changelog existed. The notes, generated from the commit subjects of the time, are on the [release page](https://github.com/ewanc26/wolfram/releases/tag/v0.21.3).

## [0.21.2] - 2026-08-26

Released before this changelog existed. The notes, generated from the commit subjects of the time, are on the [release page](https://github.com/ewanc26/wolfram/releases/tag/v0.21.2).

## [0.21.1] - 2026-08-12

Released before this changelog existed. The notes, generated from the commit subjects of the time, are on the [release page](https://github.com/ewanc26/wolfram/releases/tag/v0.21.1).

## [0.21.0] - 2026-08-12

Released before this changelog existed. The notes, generated from the commit subjects of the time, are on the [release page](https://github.com/ewanc26/wolfram/releases/tag/v0.21.0).

## [0.20.1] - 2026-08-12

Released before this changelog existed. The notes, generated from the commit subjects of the time, are on the [release page](https://github.com/ewanc26/wolfram/releases/tag/v0.20.1).

## [0.20.0] - 2026-08-12

Released before this changelog existed. The notes, generated from the commit subjects of the time, are on the [release page](https://github.com/ewanc26/wolfram/releases/tag/v0.20.0).

## [0.19.0] - 2026-08-12

Released before this changelog existed. The notes, generated from the commit subjects of the time, are on the [release page](https://github.com/ewanc26/wolfram/releases/tag/v0.19.0).

## [0.18.4] - 2026-08-12

Released before this changelog existed. The notes, generated from the commit subjects of the time, are on the [release page](https://github.com/ewanc26/wolfram/releases/tag/v0.18.4).

## [0.18.3] - 2026-08-11

Released before this changelog existed. The notes, generated from the commit subjects of the time, are on the [release page](https://github.com/ewanc26/wolfram/releases/tag/v0.18.3).

## [0.18.2] - 2026-08-11

Released before this changelog existed. The notes, generated from the commit subjects of the time, are on the [release page](https://github.com/ewanc26/wolfram/releases/tag/v0.18.2).

## [0.18.1] - 2026-08-11

Released before this changelog existed. The notes, generated from the commit subjects of the time, are on the [release page](https://github.com/ewanc26/wolfram/releases/tag/v0.18.1).

## [0.18.0] - 2026-08-11

Released before this changelog existed. The notes, generated from the commit subjects of the time, are on the [release page](https://github.com/ewanc26/wolfram/releases/tag/v0.18.0).

## [0.17.0] - 2026-08-11

Released before this changelog existed. The notes, generated from the commit subjects of the time, are on the [release page](https://github.com/ewanc26/wolfram/releases/tag/v0.17.0).

## [0.16.0] - 2026-08-11

Released before this changelog existed. The notes, generated from the commit subjects of the time, are on the [release page](https://github.com/ewanc26/wolfram/releases/tag/v0.16.0).

## [0.15.0] - 2026-08-11

Released before this changelog existed. The notes, generated from the commit subjects of the time, are on the [release page](https://github.com/ewanc26/wolfram/releases/tag/v0.15.0).

## [0.14.3] - 2026-08-11

Released before this changelog existed. The notes, generated from the commit subjects of the time, are on the [release page](https://github.com/ewanc26/wolfram/releases/tag/v0.14.3).

## [0.14.2] - 2026-08-11

Released before this changelog existed. The notes, generated from the commit subjects of the time, are on the [release page](https://github.com/ewanc26/wolfram/releases/tag/v0.14.2).

## [0.14.1] - 2026-08-11

Released before this changelog existed. The notes, generated from the commit subjects of the time, are on the [release page](https://github.com/ewanc26/wolfram/releases/tag/v0.14.1).

## [0.14.0] - 2026-08-11

Released before this changelog existed. The notes, generated from the commit subjects of the time, are on the [release page](https://github.com/ewanc26/wolfram/releases/tag/v0.14.0).

## [0.13.1] - 2026-08-10

Released before this changelog existed. The notes, generated from the commit subjects of the time, are on the [release page](https://github.com/ewanc26/wolfram/releases/tag/v0.13.1).

## [0.13.0] - 2026-08-10

Released before this changelog existed. The notes, generated from the commit subjects of the time, are on the [release page](https://github.com/ewanc26/wolfram/releases/tag/v0.13.0).

## [0.12.2] - 2026-08-10

Released before this changelog existed. The notes, generated from the commit subjects of the time, are on the [release page](https://github.com/ewanc26/wolfram/releases/tag/v0.12.2).

## [0.12.1] - 2026-08-10

Released before this changelog existed. The notes, generated from the commit subjects of the time, are on the [release page](https://github.com/ewanc26/wolfram/releases/tag/v0.12.1).

## [0.12.0] - 2026-08-10

Released before this changelog existed. The notes, generated from the commit subjects of the time, are on the [release page](https://github.com/ewanc26/wolfram/releases/tag/v0.12.0).

## [0.11.0] - 2026-08-09

Released before this changelog existed. The notes, generated from the commit subjects of the time, are on the [release page](https://github.com/ewanc26/wolfram/releases/tag/v0.11.0).

## [0.10.1] - 2026-08-09

Released before this changelog existed. The notes, generated from the commit subjects of the time, are on the [release page](https://github.com/ewanc26/wolfram/releases/tag/v0.10.1).

## [0.10.0] - 2026-08-08

Released before this changelog existed. The notes, generated from the commit subjects of the time, are on the [release page](https://github.com/ewanc26/wolfram/releases/tag/v0.10.0).

## [0.9.0] - 2026-08-08

Released before this changelog existed. The notes, generated from the commit subjects of the time, are on the [release page](https://github.com/ewanc26/wolfram/releases/tag/v0.9.0).

## [0.8.1] - 2026-08-08

Released before this changelog existed. The notes, generated from the commit subjects of the time, are on the [release page](https://github.com/ewanc26/wolfram/releases/tag/v0.8.1).

## [0.8.0] - 2026-08-07

Released before this changelog existed. The notes, generated from the commit subjects of the time, are on the [release page](https://github.com/ewanc26/wolfram/releases/tag/v0.8.0).

## [0.7.0] - 2026-08-06

Released before this changelog existed. The notes, generated from the commit subjects of the time, are on the [release page](https://github.com/ewanc26/wolfram/releases/tag/v0.7.0).

## [0.6.12] - 2026-08-06

Released before this changelog existed. The notes, generated from the commit subjects of the time, are on the [release page](https://github.com/ewanc26/wolfram/releases/tag/v0.6.12).

## [0.6.11] - 2026-08-06

Released before this changelog existed. The notes, generated from the commit subjects of the time, are on the [release page](https://github.com/ewanc26/wolfram/releases/tag/v0.6.11).

## [0.6.10] - 2026-08-06

Released before this changelog existed. The notes, generated from the commit subjects of the time, are on the [release page](https://github.com/ewanc26/wolfram/releases/tag/v0.6.10).

## [0.6.9] - 2026-08-06

Released before this changelog existed. The notes, generated from the commit subjects of the time, are on the [release page](https://github.com/ewanc26/wolfram/releases/tag/v0.6.9).

## [0.6.8] - 2026-08-05

Released before this changelog existed. The notes, generated from the commit subjects of the time, are on the [release page](https://github.com/ewanc26/wolfram/releases/tag/v0.6.8).

## [0.6.7] - 2026-08-05

Released before this changelog existed. The notes, generated from the commit subjects of the time, are on the [release page](https://github.com/ewanc26/wolfram/releases/tag/v0.6.7).

## [0.6.6] - 2026-08-05

Released before this changelog existed. The notes, generated from the commit subjects of the time, are on the [release page](https://github.com/ewanc26/wolfram/releases/tag/v0.6.6).

## [0.6.5] - 2026-08-05

Released before this changelog existed. The notes, generated from the commit subjects of the time, are on the [release page](https://github.com/ewanc26/wolfram/releases/tag/v0.6.5).

## [0.6.4] - 2026-08-01

Released before this changelog existed. The notes, generated from the commit subjects of the time, are on the [release page](https://github.com/ewanc26/wolfram/releases/tag/v0.6.4).

## [0.6.3] - 2026-08-01

Released before this changelog existed. The notes, generated from the commit subjects of the time, are on the [release page](https://github.com/ewanc26/wolfram/releases/tag/v0.6.3).

## [0.6.2] - 2026-08-01

Released before this changelog existed. The notes, generated from the commit subjects of the time, are on the [release page](https://github.com/ewanc26/wolfram/releases/tag/v0.6.2).

## [0.6.1] - 2026-08-01

Released before this changelog existed. The notes, generated from the commit subjects of the time, are on the [release page](https://github.com/ewanc26/wolfram/releases/tag/v0.6.1).

## [0.6.0] - 2026-08-01

Released before this changelog existed. The notes, generated from the commit subjects of the time, are on the [release page](https://github.com/ewanc26/wolfram/releases/tag/v0.6.0).

## [0.5.0] - 2026-08-01

Released before this changelog existed. The notes, generated from the commit subjects of the time, are on the [release page](https://github.com/ewanc26/wolfram/releases/tag/v0.5.0).

## [0.4.0] - 2026-08-01

Released before this changelog existed. The notes, generated from the commit subjects of the time, are on the [release page](https://github.com/ewanc26/wolfram/releases/tag/v0.4.0).

## [0.3.0] - 2026-08-01

Released before this changelog existed. The notes, generated from the commit subjects of the time, are on the [release page](https://github.com/ewanc26/wolfram/releases/tag/v0.3.0).

## [0.2.6] - 2026-07-31

Released before this changelog existed. The notes, generated from the commit subjects of the time, are on the [release page](https://github.com/ewanc26/wolfram/releases/tag/v0.2.6).

## [0.2.5] - 2026-07-31

Released before this changelog existed. The notes, generated from the commit subjects of the time, are on the [release page](https://github.com/ewanc26/wolfram/releases/tag/v0.2.5).

## [0.2.4] - 2026-07-27

Released before this changelog existed. The notes, generated from the commit subjects of the time, are on the [release page](https://github.com/ewanc26/wolfram/releases/tag/v0.2.4).

## [0.2.3] - 2026-07-27

Released before this changelog existed. The notes, generated from the commit subjects of the time, are on the [release page](https://github.com/ewanc26/wolfram/releases/tag/v0.2.3).

## [0.2.2] - 2026-07-27

Released before this changelog existed. The notes, generated from the commit subjects of the time, are on the [release page](https://github.com/ewanc26/wolfram/releases/tag/v0.2.2).

## [0.2.1] - 2026-07-27

Released before this changelog existed. The notes, generated from the commit subjects of the time, are on the [release page](https://github.com/ewanc26/wolfram/releases/tag/v0.2.1).

## [0.2.0] - 2026-07-25

Released before this changelog existed. The notes, generated from the commit subjects of the time, are on the [release page](https://github.com/ewanc26/wolfram/releases/tag/v0.2.0).

## [0.1.4] - 2026-07-23

Released before this changelog existed. The notes, generated from the commit subjects of the time, are on the [release page](https://github.com/ewanc26/wolfram/releases/tag/v0.1.4).

## [0.1.3] - 2026-07-23

Released before this changelog existed. The notes, generated from the commit subjects of the time, are on the [release page](https://github.com/ewanc26/wolfram/releases/tag/v0.1.3).

## [0.1.2] - 2026-07-23

Released before this changelog existed. The notes, generated from the commit subjects of the time, are on the [release page](https://github.com/ewanc26/wolfram/releases/tag/v0.1.2).

## [0.1.1] - 2026-07-21

Released before this changelog existed. The notes, generated from the commit subjects of the time, are on the [release page](https://github.com/ewanc26/wolfram/releases/tag/v0.1.1).

## [0.1.0] - 2026-07-05

Released before this changelog existed. The notes, generated from the commit subjects of the time, are on the [release page](https://github.com/ewanc26/wolfram/releases/tag/v0.1.0).

[Unreleased]: https://github.com/ewanc26/wolfram/compare/v0.62.0...HEAD
[0.62.0]: https://github.com/ewanc26/wolfram/releases/tag/v0.62.0
[0.61.0]: https://github.com/ewanc26/wolfram/releases/tag/v0.61.0
[0.60.0]: https://github.com/ewanc26/wolfram/releases/tag/v0.60.0
[0.59.0]: https://github.com/ewanc26/wolfram/releases/tag/v0.59.0
[0.58.0]: https://github.com/ewanc26/wolfram/releases/tag/v0.58.0
[0.57.0]: https://github.com/ewanc26/wolfram/releases/tag/v0.57.0
[0.56.0]: https://github.com/ewanc26/wolfram/releases/tag/v0.56.0
[0.55.0]: https://github.com/ewanc26/wolfram/releases/tag/v0.55.0
[0.54.0]: https://github.com/ewanc26/wolfram/releases/tag/v0.54.0
[0.53.0]: https://github.com/ewanc26/wolfram/releases/tag/v0.53.0
[0.52.0]: https://github.com/ewanc26/wolfram/releases/tag/v0.52.0
[0.51.0]: https://github.com/ewanc26/wolfram/releases/tag/v0.51.0
[0.50.1]: https://github.com/ewanc26/wolfram/releases/tag/v0.50.1
[0.50.0]: https://github.com/ewanc26/wolfram/releases/tag/v0.50.0
[0.49.0]: https://github.com/ewanc26/wolfram/releases/tag/v0.49.0
[0.48.0]: https://github.com/ewanc26/wolfram/releases/tag/v0.48.0
[0.47.0]: https://github.com/ewanc26/wolfram/releases/tag/v0.47.0
[0.46.0]: https://github.com/ewanc26/wolfram/releases/tag/v0.46.0
[0.45.0]: https://github.com/ewanc26/wolfram/releases/tag/v0.45.0
[0.44.2]: https://github.com/ewanc26/wolfram/releases/tag/v0.44.2
[0.44.1]: https://github.com/ewanc26/wolfram/releases/tag/v0.44.1
[0.44.0]: https://github.com/ewanc26/wolfram/releases/tag/v0.44.0
[0.43.2]: https://github.com/ewanc26/wolfram/releases/tag/v0.43.2
[0.43.1]: https://github.com/ewanc26/wolfram/releases/tag/v0.43.1
[0.43.0]: https://github.com/ewanc26/wolfram/releases/tag/v0.43.0
[0.42.0]: https://github.com/ewanc26/wolfram/releases/tag/v0.42.0
[0.41.0]: https://github.com/ewanc26/wolfram/releases/tag/v0.41.0
[0.40.0]: https://github.com/ewanc26/wolfram/releases/tag/v0.40.0
[0.39.1]: https://github.com/ewanc26/wolfram/releases/tag/v0.39.1
[0.39.0]: https://github.com/ewanc26/wolfram/releases/tag/v0.39.0
[0.38.2]: https://github.com/ewanc26/wolfram/releases/tag/v0.38.2
[0.38.1]: https://github.com/ewanc26/wolfram/releases/tag/v0.38.1
[0.38.0]: https://github.com/ewanc26/wolfram/releases/tag/v0.38.0
[0.37.0]: https://github.com/ewanc26/wolfram/releases/tag/v0.37.0
[0.36.2]: https://github.com/ewanc26/wolfram/releases/tag/v0.36.2
[0.36.0]: https://github.com/ewanc26/wolfram/releases/tag/v0.36.0
[0.35.0]: https://github.com/ewanc26/wolfram/releases/tag/v0.35.0
[0.34.0]: https://github.com/ewanc26/wolfram/releases/tag/v0.34.0
[0.33.0]: https://github.com/ewanc26/wolfram/releases/tag/v0.33.0
[0.32.0]: https://github.com/ewanc26/wolfram/releases/tag/v0.32.0
[0.31.0]: https://github.com/ewanc26/wolfram/releases/tag/v0.31.0
[0.30.0]: https://github.com/ewanc26/wolfram/releases/tag/v0.30.0
[0.29.0]: https://github.com/ewanc26/wolfram/releases/tag/v0.29.0
[0.28.0]: https://github.com/ewanc26/wolfram/releases/tag/v0.28.0
[0.27.0]: https://github.com/ewanc26/wolfram/releases/tag/v0.27.0
[0.26.0]: https://github.com/ewanc26/wolfram/releases/tag/v0.26.0
[0.25.0]: https://github.com/ewanc26/wolfram/releases/tag/v0.25.0
[0.24.0]: https://github.com/ewanc26/wolfram/releases/tag/v0.24.0
[0.23.1]: https://github.com/ewanc26/wolfram/releases/tag/v0.23.1
[0.23.0]: https://github.com/ewanc26/wolfram/releases/tag/v0.23.0
[0.22.0]: https://github.com/ewanc26/wolfram/releases/tag/v0.22.0
[0.21.3]: https://github.com/ewanc26/wolfram/releases/tag/v0.21.3
[0.21.2]: https://github.com/ewanc26/wolfram/releases/tag/v0.21.2
[0.21.1]: https://github.com/ewanc26/wolfram/releases/tag/v0.21.1
[0.21.0]: https://github.com/ewanc26/wolfram/releases/tag/v0.21.0
[0.20.1]: https://github.com/ewanc26/wolfram/releases/tag/v0.20.1
[0.20.0]: https://github.com/ewanc26/wolfram/releases/tag/v0.20.0
[0.19.0]: https://github.com/ewanc26/wolfram/releases/tag/v0.19.0
[0.18.4]: https://github.com/ewanc26/wolfram/releases/tag/v0.18.4
[0.18.3]: https://github.com/ewanc26/wolfram/releases/tag/v0.18.3
[0.18.2]: https://github.com/ewanc26/wolfram/releases/tag/v0.18.2
[0.18.1]: https://github.com/ewanc26/wolfram/releases/tag/v0.18.1
[0.18.0]: https://github.com/ewanc26/wolfram/releases/tag/v0.18.0
[0.17.0]: https://github.com/ewanc26/wolfram/releases/tag/v0.17.0
[0.16.0]: https://github.com/ewanc26/wolfram/releases/tag/v0.16.0
[0.15.0]: https://github.com/ewanc26/wolfram/releases/tag/v0.15.0
[0.14.3]: https://github.com/ewanc26/wolfram/releases/tag/v0.14.3
[0.14.2]: https://github.com/ewanc26/wolfram/releases/tag/v0.14.2
[0.14.1]: https://github.com/ewanc26/wolfram/releases/tag/v0.14.1
[0.14.0]: https://github.com/ewanc26/wolfram/releases/tag/v0.14.0
[0.13.1]: https://github.com/ewanc26/wolfram/releases/tag/v0.13.1
[0.13.0]: https://github.com/ewanc26/wolfram/releases/tag/v0.13.0
[0.12.2]: https://github.com/ewanc26/wolfram/releases/tag/v0.12.2
[0.12.1]: https://github.com/ewanc26/wolfram/releases/tag/v0.12.1
[0.12.0]: https://github.com/ewanc26/wolfram/releases/tag/v0.12.0
[0.11.0]: https://github.com/ewanc26/wolfram/releases/tag/v0.11.0
[0.10.1]: https://github.com/ewanc26/wolfram/releases/tag/v0.10.1
[0.10.0]: https://github.com/ewanc26/wolfram/releases/tag/v0.10.0
[0.9.0]: https://github.com/ewanc26/wolfram/releases/tag/v0.9.0
[0.8.1]: https://github.com/ewanc26/wolfram/releases/tag/v0.8.1
[0.8.0]: https://github.com/ewanc26/wolfram/releases/tag/v0.8.0
[0.7.0]: https://github.com/ewanc26/wolfram/releases/tag/v0.7.0
[0.6.12]: https://github.com/ewanc26/wolfram/releases/tag/v0.6.12
[0.6.11]: https://github.com/ewanc26/wolfram/releases/tag/v0.6.11
[0.6.10]: https://github.com/ewanc26/wolfram/releases/tag/v0.6.10
[0.6.9]: https://github.com/ewanc26/wolfram/releases/tag/v0.6.9
[0.6.8]: https://github.com/ewanc26/wolfram/releases/tag/v0.6.8
[0.6.7]: https://github.com/ewanc26/wolfram/releases/tag/v0.6.7
[0.6.6]: https://github.com/ewanc26/wolfram/releases/tag/v0.6.6
[0.6.5]: https://github.com/ewanc26/wolfram/releases/tag/v0.6.5
[0.6.4]: https://github.com/ewanc26/wolfram/releases/tag/v0.6.4
[0.6.3]: https://github.com/ewanc26/wolfram/releases/tag/v0.6.3
[0.6.2]: https://github.com/ewanc26/wolfram/releases/tag/v0.6.2
[0.6.1]: https://github.com/ewanc26/wolfram/releases/tag/v0.6.1
[0.6.0]: https://github.com/ewanc26/wolfram/releases/tag/v0.6.0
[0.5.0]: https://github.com/ewanc26/wolfram/releases/tag/v0.5.0
[0.4.0]: https://github.com/ewanc26/wolfram/releases/tag/v0.4.0
[0.3.0]: https://github.com/ewanc26/wolfram/releases/tag/v0.3.0
[0.2.6]: https://github.com/ewanc26/wolfram/releases/tag/v0.2.6
[0.2.5]: https://github.com/ewanc26/wolfram/releases/tag/v0.2.5
[0.2.4]: https://github.com/ewanc26/wolfram/releases/tag/v0.2.4
[0.2.3]: https://github.com/ewanc26/wolfram/releases/tag/v0.2.3
[0.2.2]: https://github.com/ewanc26/wolfram/releases/tag/v0.2.2
[0.2.1]: https://github.com/ewanc26/wolfram/releases/tag/v0.2.1
[0.2.0]: https://github.com/ewanc26/wolfram/releases/tag/v0.2.0
[0.1.4]: https://github.com/ewanc26/wolfram/releases/tag/v0.1.4
[0.1.3]: https://github.com/ewanc26/wolfram/releases/tag/v0.1.3
[0.1.2]: https://github.com/ewanc26/wolfram/releases/tag/v0.1.2
[0.1.1]: https://github.com/ewanc26/wolfram/releases/tag/v0.1.1
[0.1.0]: https://github.com/ewanc26/wolfram/releases/tag/v0.1.0
