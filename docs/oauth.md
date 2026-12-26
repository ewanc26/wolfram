# OAuth / DPoP (`oauth.h` + `oauth/`)

wolfram implements the AT Protocol OAuth profile (RFC 9728 protected-resource
metadata, RFC 8414 authorization-server metadata, PKCE S256, ES256 **DPoP**,
Pushed Authorization Requests, and `private_key_jwt` client auth). The public
surface is split across focused headers under `wolfram/oauth/`:

| Header | Responsibility |
|--------|----------------|
| `metadata.h` | Discover & parse protected-resource / authorization-server / client metadata. |
| `pkce.h` | Generate PKCE S256 verifier + challenge. |
| `dpop.h` | Generate ES256 DPoP keys, create DPoP proofs and `private_key_jwt` client assertions. |
| `scope.h` | Does the granted scope allow what the client needs? |
| `par.h` | PAR submit, authorization-code exchange, refresh, revoke (all with DPoP nonce retry). |
| `state.h` | Owned, serializable session + authorization state. |
| `callback.h` | Validate the redirect callback (state + issuer). |
| `flow.h` | High-level `authorization_begin` / `authorization_complete` orchestration. |
| `signin.h` | Handle-first sign-in and sign-out for a client with no browser. |
| `relay.h` | Get the callback to that client: relay poll, match code, typed code. |
| `clock.h` | Correct for a wrong local clock. |

`oauth.h` includes all of the above.

A console has two choices: run the flow on the device with [`signin.h`](#console-sign-in), or leave the tokens with a [hosted OAuth node](oauth-node.md).

> Every networking call is marked `// needs network`. The DPoP key for the
> public-client flow is generated for you and round-tripped through the
> serialized authorization state, so you never handle the raw key directly in
> the high-level flow.

## Console sign-in

For a public client on a device with no usable browser. AT Protocol OAuth has
only the authorization-code and refresh grants, and servers do not offer the
RFC 8628 device grant, so the user approves on another device and the code is
carried back. Built on hosted targets, the Wii U and the 3DS; not the Wii,
Windows or Mac OS 9. Console builds are cross-compiled and linked in CI; none
of this has been run on console hardware.

Wolfram does the protocol. The client supplies four things:

| Client's job | Notes |
|---|---|
| Ask for a handle | Never a DID. |
| Show `authorization_url` | QR code plus a fallback, within `url_expires_in` seconds. |
| Show the match code and take a typed code | [`relay.h`](#getting-the-callback-back) checks both and polls the relay. |
| Store `state_json` and the session | Both hold private keys; see below. |

```c
wf_xrpc_client *transport = wf_xrpc_client_new("https://plc.directory");
/* No bearer token on this transport. On the Wii U, seed its TLS first: */
#ifdef __WIIU__
if (wf_wiiu_apply_xrpc_tls_rng(transport) != WF_OK) return; /* do not go on */
#endif

wf_oauth_signin_options options = {
    .handle    = typed_handle,
    .client_id = "https://app.example/client.json",
    /* .redirect_uri and .scope default to the client metadata's */
};
wf_oauth_signin signin = {0};
wf_status st = wf_oauth_signin_begin(transport, &options, &signin);
/* store signin.state_json, show signin.authorization_url, wait */

wf_oauth_callback_params params = {
    .state = state, .code = code, .issuer = iss,
};
wf_oauth_authorization_complete_result done = {0};
st = wf_oauth_signin_complete(transport, options.client_id, NULL, &params,
                              signin.state, signin.state_json,
                              strlen(signin.state_json), &done);
/* WF_OK: store done.session_json atomically, then delete state_json */
```

Then use the session with [`wf_auth_client`](#5-authenticated-xrpc-client-wf_auth_client),
with the transport's base URL set to `done.session.audience` (and, on the Wii U,
the same TLS seeding), and give it a persist callback before the first request:

```c
static wf_status save(void *path, const char *session_json) {
    /* write path.tmp, flush it, rename over path; WF_OK only then */
}
wf_auth_client_set_persist(auth, save, path);
```

To use the high-level `wf_agent` calls instead, hand the agent the same auth
client. Give the agent's XRPC client the same TLS settings first
(`wf_agent_set_tls_rng`, `wf_agent_set_ca_bundle`):

```c
wf_agent *agent = wf_agent_new(done.session.audience);
/* ... TLS settings ... */
wf_status st = wf_agent_set_oauth(agent, auth, handle);
/* free the agent before auth */
```

Every XRPC call the agent makes, chat included, then carries a DPoP proof, and
the token is sent only to `session.audience`. `wf_agent_logout`,
`wf_agent_get_session`, `wf_agent_get_session_data`, asynchronous XRPC, the
moderation WebSocket and push registration do not work on such an agent.

Sign out with `wf_oauth_signout(transport, client_id, &session)`, then delete
the stored session whatever it returned.

### Getting the callback back

`relay.h` is the console's side of the croft.click relay. The contract, with the
callback page and the relay itself, is
[`docs/oauth.md` in ewanc26/murmur](https://github.com/ewanc26/murmur/blob/main/docs/oauth.md).
**The relay has not been deployed**, so none of this has been run against it;
the typed code does not need it.

While waiting, show the match code, which the callback page shows too:

```c
char match[WF_OAUTH_MATCH_CODE_SIZE];
wf_oauth_match_code(signin.state, match); /* "D21F-0EDF" */
```

Then wait. `wf_oauth_relay_wait` blocks, so run it off the UI thread; hooks give
it a millisecond clock and a sleep, and let it ask for a cancel or a typed code.

```c
wf_xrpc_client *relay = wf_xrpc_client_new(WF_OAUTH_RELAY_SERVICE);
/* Its own client: no token, no proxy. On the Wii U, seed its TLS. */
wf_xrpc_client_set_https_only(relay, 1);
wf_xrpc_client_set_total_timeout_ms(relay, 8000);

wf_oauth_relay_request request = {
    signin.state, signin.issuer, signin.url_expires_in,
};
wf_oauth_relay_hooks hooks = {
    .now_ms = now_ms, .sleep_ms = sleep_ms, .cancel = cancelled,
    .take_typed = take_typed, .on_event = on_event, .userdata = app,
};
wf_oauth_relay_answer answer;
wf_status st = wf_oauth_relay_wait(relay, &request, &hooks, &answer);
if (st == WF_OK) {
    wf_oauth_callback_params params;
    wf_oauth_relay_answer_params(&answer, signin.state, &params);
    /* pass &params to wf_oauth_signin_complete, as above */
    wf_oauth_relay_answer_wipe(&answer);
}
```

| Result | Meaning |
|---|---|
| `WF_OK` | A code from the relay or the person, or a refusal in `answer.error`. |
| `WF_ERR_PARSE` | The reply named another authorization server. Stop. |
| `WF_ERR_STATE` | Cancelled. |
| `WF_ERR_TIMEOUT` | Five minutes, or the authorization request's life, ran out. |

It polls every 3 seconds, doubles the wait after a 429 up to 30 seconds, and
accepts a typed `<code>.<check>` throughout. A relay that cannot be reached or
read does not end the wait.

`on_event` says what happened while waiting. None of these ends the wait, and
the typed code still works after each.

| Event | When | What to tell the person |
|---|---|---|
| `WF_OAUTH_RELAY_EVENT_RATE_LIMITED` | The relay answered 429. | That they can type the code. |
| `WF_OAUTH_RELAY_EVENT_UNREACHABLE` | A poll failed: no connection, an HTTP error, an unreadable reply or no memory. | That they can type the code. |
| `WF_OAUTH_RELAY_EVENT_CONSUMED` | The relay's one reply was already read. Polling stops. | To type the code. |
| `WF_OAUTH_RELAY_EVENT_TYPED_REJECTED` | A typed code did not check. | To type it again. |

The first two are each reported once, not on every poll, and again only after a
poll that was read. Recovery itself is not reported, so word the message as an
offer rather than saying the relay is gone.

Pass a NULL client to use the typed code alone.

To run a different loop, call `wf_oauth_relay_take` for each poll and
`wf_oauth_typed_code_check` for each typed string. `test/vectors/oauth_relay.json`
holds the vectors every client shares.

### Client metadata

The `client_id` is the URL this is served from:

```json
{
  "client_id": "https://app.example/client.json",
  "application_type": "native",
  "client_name": "Example",
  "scope": "atproto repo:app.bsky.feed.post",
  "redirect_uris": ["https://app.example/callback"],
  "response_types": ["code"],
  "grant_types": ["authorization_code", "refresh_token"],
  "token_endpoint_auth_method": "none",
  "dpop_bound_access_tokens": true
}
```

Set `options.prefer_fragment` to have `code`, `state` and `iss` returned after
`#` in the redirect URI, so that they stay out of the web server's access logs.
It takes effect when the authorization server lists `fragment` in
`response_modes_supported`; the redirect page must read either form.

The [AT Protocol 2027 roadmap](https://atproto.com/blog/atproto-roadmap-2027)
phases out the `transition:` scopes gradually in the first half of 2027, with no
removal date given. A stored session that holds one still loads.

Scopes are passed through as written. Ask for the fewest granular scopes or
permission sets that work; `wf_oauth_signin_begin` refuses
`transition:generic`. The server may grant less, so check what you need with
`wf_oauth_scope_allows` rather than comparing strings:

```c
int allowed = 0;
wf_oauth_scope_allows(session.scope,
                      "repo:app.bsky.feed.post?action=create blob:image/png",
                      session.subject, &allowed);
```

Name the permissions you need. Servers expand `include:` sets before issuing a
token, so the granted string never matches the one you sent.

### What must be stored, and how

- `state_json` and `session_json` contain the PKCE verifier, tokens and DPoP
  private key. Keep one per user profile. Never log or send them.
- Replace a session atomically. A refresh token works once; losing the rotated
  one means signing in again, and using a spent one revokes the session.
- A refresh can fail and still have rotated the token, when the reply is
  unusable but carries the new one. If you call `wf_oauth_session_refresh`
  yourself, store the session whenever `refresh_token` has changed.
  `wf_auth_client` does this through its persist callback.
- `WF_ERR_AUTH` means delete the session and sign in again: the refresh token
  was refused, or the account moved to another authorization server.
- One thread, one auth client, per stored session.
- A relay sees only `code`, `state` and `iss`. The code is useless without the
  verifier, which never leaves the device.

### Clock

Proofs carry a timestamp and servers refuse stale ones. The library learns the
offset from the `Date` header and retries, without changing the system clock.
Pass `wf_oauth_now()` wherever a function takes `now`.

### Handles on consoles

There is no DNS TXT lookup, so a handle resolves only through
`https://<handle>/.well-known/atproto-did`. Handles on the large hosts do; a
custom domain set up with DNS alone does not, unless the client installs a
resolver with `wf_handle_set_dns_txt_resolver`.

### Randomness

PKCE verifiers, `state`, `jti`, DPoP keys and signature nonces all come from
one place per platform, and each fails rather than use anything weaker:

| Target | Source |
|---|---|
| Hosted | OpenSSL `RAND_bytes`. |
| 3DS | mbedTLS CTR_DRBG seeded from the hardware RNG (`ps:ps`). |
| Wii U | mbedTLS CTR_DRBG seeded from a secret the application provisions with `wf_wiiu_set_entropy_seed` and rotates each boot. Without it, sign-in fails with `WF_ERR_CRYPTO`. |

The Wii U portlib's own TLS entropy is a timer-seeded `rand()`, so every
transport that carries OAuth traffic needs `wf_wiiu_apply_xrpc_tls_rng`.

On the Wii U the quality of every key is the quality of that seed, which must
come from a real random source. The generator is locked, so two threads may draw
from it at once. That covers the generator only: it does not make a session or a
client safe to share between threads.

## 1. Metadata discovery

```c
#include "wolfram/oauth.h"
#include "wolfram/xrpc.h"

wf_xrpc_client *transport = wf_xrpc_client_new("https://bsky.social"); // needs network

// Discover the authorization server behind a protected resource (e.g. a PDS).
wf_oauth_resource_metadata resource = {0};
wf_oauth_server_metadata server = {0};
wf_status st = wf_oauth_discover(transport, "https://bsky.social",
                                 &resource, &server);                  // needs network
/* On WF_OK both `resource` and `server` are owned; free them when done. */
wf_oauth_resource_metadata_free(&resource);
wf_oauth_server_metadata_free(&server);
```

You can also fetch/parse each document independently:
`wf_oauth_resource_metadata_get` / `wf_oauth_resource_metadata_parse`,
`wf_oauth_server_metadata_get` / `wf_oauth_server_metadata_parse`,
`wf_oauth_client_metadata_get` / `wf_oauth_client_metadata_parse`.

## 2. Client metadata

A public client's `client_id` is a URL pointing at its metadata document:

```c
wf_oauth_client_metadata client = {0};
wf_oauth_client_metadata_get(transport,
    "https://my-app.example.com/client-metadata.json", &client);      // needs network
// — or parse JSON you already fetched:
// wf_oauth_client_metadata_parse(json, json_len,
//     "https://my-app.example.com/client-metadata.json", &client);
```

## 3. End-to-end high-level flow

### 3a. Begin (generate material, submit PAR, build the URL)

```c
// Public DPoP client: signing_key NULL selects the `none` *client auth method*;
// the DPoP proof key is generated internally and embedded in state_json.
wf_oauth_client_auth client_auth = {
    .client_id                   = client.client_id,
    .authorization_server_issuer = server.issuer,
    .signing_key                 = NULL,   // public client
    .key_id                      = NULL,
};

wf_oauth_authorization_begin_options opts = {
    .redirect_uri = "https://my-app.example.com/callback",
    .scope        = "atproto repo:app.bsky.feed.post",
    .login_hint   = NULL,   // e.g. a handle or DID to pre-fill
    .app_state    = NULL,
    .now          = wf_oauth_now(),   // Unix seconds; must be > 0
    .state_ttl    = 600,
};

wf_oauth_authorization_begin_result begin = {0};
wf_status st = wf_oauth_authorization_begin(transport, &server, &client,
                                            &client_auth, &opts, &begin); // needs network
if (st == WF_OK) {
    printf("redirect the user's browser to:\n%s\n", begin.authorization_url);
    // Persist begin.state_json ATOMICALLY under begin.state *before* redirecting,
    // so you can recover the DPoP key + PKCE verifier on callback.
}
wf_oauth_authorization_begin_result_free(&begin);
```

The `scope` must include `atproto`, and `redirect_uri` must be one of
`client.redirect_uris` (the function enforces both). `client_id` in `client_auth`
must equal `client.client_id`.

### 3b. Callback (validate the redirect)

Your redirect endpoint receives query parameters. Validate them against the
persisted `state` and the server's `issuer`:

```c
wf_oauth_callback_params params = {
    .response          = NULL,   // present only for JARM (unsupported)
    .state             = query_state,    // from the redirect URL
    .code              = query_code,     // from the redirect URL
    .issuer            = query_iss,      // `iss` param, may be NULL
    .error             = query_error,    // NULL on success
    .error_description = query_error_description,
};
wf_oauth_callback_result cb = {0};
wf_status st = wf_oauth_callback_validate(&params, expected_state,
                                          server.issuer,
                                          server.authorization_response_iss_parameter_supported,
                                          &cb);                          // needs network? no
if (st == WF_OK) {
    /* cb.code / cb.state are owned; consume atomically to prevent replay. */
}
wf_oauth_callback_result_free(&cb);
```

### 3c. Complete (exchange code → durable session)

```c
wf_oauth_authorization_complete_result done = {0};
wf_status st = wf_oauth_authorization_complete(
    transport, &server, &client, &client_auth,
    &params, expected_state, state_json, state_json_len,
    "https://my-app.example.com/callback",
    wf_oauth_now(), &done);                                            // needs network
if (st == WF_OK && done.error == NULL) {
    // done.session is an owned wf_oauth_session_state (issuer, subject, tokens, dpop_key).
    // done.session_json is the serialized form — persist it under done.session.subject.
    printf("logged in as %s\n", done.session.subject);
}
wf_oauth_authorization_complete_result_free(&done);
```

The completion step internally parses `state_json` (recovering the DPoP key and
PKCE verifier), validates the callback, exchanges the code at the token
endpoint (with DPoP nonce retry), and verifies the returned subject DID. For a
`private_key_jwt` client, set `client_auth.signing_key` and `client_auth.key_id`
here, matching the values serialized in the authorization state.

## 4. Lower-level building blocks

Use these directly when you need finer control (e.g. custom nonce retry
semantics, or `private_key_jwt`).

```c
// PKCE S256.
wf_oauth_pkce pkce = {0};
wf_oauth_pkce_generate(&pkce);   // pkce.verifier + pkce.challenge

// ES256 DPoP key (heap-owned; free with wf_oauth_dpop_key_free).
wf_oauth_dpop_key *dpop = NULL;
wf_oauth_dpop_key_generate(&dpop);

// Build and submit a PAR.
wf_oauth_par_request req = {
    .client_id      = client.client_id,
    .redirect_uri   = "https://my-app.example.com/callback",
    .scope          = "atproto repo:app.bsky.feed.post",
    .state          = "<random-state>",
    .code_challenge = pkce.challenge,
    .login_hint     = NULL,
};
wf_oauth_par_response par = {0};
wf_oauth_par(transport, server.pushed_authorization_request_endpoint,
             dpop, &req, &par);                                    // needs network
/* par.request_uri is the PAR handle; par.expires_in its TTL. */
wf_oauth_par_response_free(&par);

// Exchange the authorization code (DPoP nonce retry is automatic).
wf_oauth_token_response token = {0};
wf_oauth_exchange_code(transport, server.token_endpoint, dpop,
                       client.client_id, code,
                       "https://my-app.example.com/callback",
                       pkce.verifier, &token);                    // needs network
wf_oauth_token_response_validate_subject(&token, expected_did);  // confirm DID
/* token.access_token / token.refresh_token / token.expires_in ... */
wf_oauth_token_response_free(&token);
```

### Refresh and revoke

```c
// Refresh using a refresh token (DPoP nonce retry is automatic).
wf_oauth_token_response refreshed = {0};
wf_oauth_refresh(transport, server.token_endpoint, dpop, client.client_id,
                 refresh_token, expected_did, &refreshed);       // needs network
wf_oauth_token_response_free(&refreshed);

// Revoke a token (best-effort; WF_ERR_HTTP may be ignored per RFC 7009).
wf_oauth_revoke(transport, server.revocation_endpoint, dpop,
                &client_auth, token_to_revoke);                  // needs network
```

`wf_oauth_session_refresh` refreshes an existing `wf_oauth_session_state` in
place (updating its tokens), which is what the high-level `wf_auth_client` uses
automatically — see below.

### DPoP proofs and client assertions (advanced)

`wf_oauth_dpop_proof_create` builds an ES256 DPoP proof JWT for a request; the
result is heap-owned and freed with `wf_oauth_string_free`. `ath` (access-token
hash) and `nonce` are optional, but you must supply the server's latest
`DPoP-Nonce` once you have one (it is returned in the `dpop_nonce` field of a
`wf_response`). `wf_oauth_client_assertion_create` builds an RFC 7523
`private_key_jwt` for confidential clients.

```c
wf_oauth_dpop_proof_options po = {
    .http_method = "POST",
    .http_uri    = "https://bsky.social/xrpc/com.atproto.repo.createRecord",
    .nonce       = server_nonce,     // NULL until the server provides one
    .access_token = access_token,    // produces the `ath` claim
    .jti        = NULL,              // random if NULL
    .issued_at  = 0,                 // current time if <= 0
};
char *proof = NULL;
wf_oauth_dpop_proof_create(dpop, &po, &proof);   // needs network? no
/* attach `proof` as the DPoP header on the request */
wf_oauth_string_free(proof);
```

## 5. Authenticated XRPC client (`wf_auth_client`)

`wf_auth_client` wraps a plain `wf_xrpc_client` with a `wf_oauth_session_state`,
adding DPoP proofs, DPoP **nonce rotation**, and automatic **session refresh**
when the access token has expired.

```c
// session here is a wf_oauth_session_state you obtained from
// wf_oauth_authorization_complete (or restored via
// wf_oauth_session_state_parse). It owns the DPoP key.
wf_auth_client *auth = wf_auth_client_new(transport, &session, &server, &client_auth);

// Issue authenticated calls exactly like the low-level client:
wf_response resp = {0};
wf_auth_client_query(auth, "app.bsky.feed.getTimeline",
                     "limit=50", &resp);                          // needs network
/* resp.body holds the JSON. */
wf_response_free(&resp);

wf_auth_client_procedure(auth, "com.atproto.repo.createRecord",
                         "{\"repo\":\"did:plc:me\",...}", &resp);  // needs network
wf_response_free(&resp);

wf_auth_client_free(auth);   // does NOT free transport or session
```

The `wf_auth_client` does not own the `wf_xrpc_client` or the
`wf_oauth_session_state` — they must outlive it. For `private_key_jwt`, pass a
`client_auth` whose `signing_key` and `key_id` match the session's
`client_auth_key_id`.

### Persisting the session

```c
char *session_json = NULL;
wf_oauth_session_state_serialize(&session, &session_json);  // persist atomically
/* ... later ... */
wf_oauth_session_state restored = {0};
wf_oauth_session_state_parse(session_json, strlen(session_json),
                             expected_subject, &restored);
free(session_json);
wf_oauth_session_state_free(&restored);
```

## Ownership cheat-sheet

| Allocated by | Free with |
|--------------|-----------|
| `wf_oauth_resource_metadata` / `wf_oauth_server_metadata` / `wf_oauth_client_metadata` | `wf_oauth_*_metadata_free` |
| `wf_oauth_par_response` / `wf_oauth_token_response` | `wf_oauth_par_response_free` / `wf_oauth_token_response_free` |
| `wf_oauth_authorization_begin_result` | `wf_oauth_authorization_begin_result_free` |
| `wf_oauth_authorization_complete_result` | `wf_oauth_authorization_complete_result_free` |
| `wf_oauth_callback_result` | `wf_oauth_callback_result_free` |
| `wf_oauth_dpop_key *` | `wf_oauth_dpop_key_free` |
| `wf_oauth_session_state` / `wf_oauth_authorization_state` | `wf_oauth_session_state_free` / `wf_oauth_authorization_state_free` |
| Strings from `wf_oauth_dpop_proof_create`, `wf_oauth_client_assertion_create`, `wf_oauth_authorization_url_create` | `wf_oauth_string_free` |

## Function reference

Concise, self-contained examples for the four OAuth entry points most apps need.
Every networking call is marked `// needs network`. A `wf_xrpc_client` provides
the transport; the DPoP key for the public-client flow is generated for you and
round-tripped through the serialized authorization state.

### `wf_oauth_discover` (metadata discovery)

```c
#include "wolfram/oauth.h"
#include "wolfram/xrpc.h"

wf_xrpc_client *transport = wf_xrpc_client_new("https://bsky.social");

wf_oauth_resource_metadata resource = {0};
wf_oauth_server_metadata server = {0};
wf_status st = wf_oauth_discover(transport, "https://bsky.social",
                                 &resource, &server);                  // needs network
if (st != WF_OK) {
    fprintf(stderr, "discovery failed: %d\n", (int)st);
    wf_xrpc_client_free(transport);
    return 1;
}
wf_oauth_resource_metadata_free(&resource);
wf_oauth_server_metadata_free(&server);
wf_xrpc_client_free(transport);
```

### `wf_oauth_authorization_begin` (PAR)

```c
wf_oauth_client_auth client_auth = {
    .client_id                   = client.client_id,
    .authorization_server_issuer = server.issuer,
    .signing_key                 = NULL,   // public client; DPoP key generated internally
    .key_id                      = NULL,
};
wf_oauth_authorization_begin_options opts = {
    .redirect_uri = "https://my-app.example.com/callback",
    .scope        = "atproto repo:app.bsky.feed.post",
    .login_hint   = NULL,
    .app_state    = NULL,
    .now          = wf_oauth_now(),
    .state_ttl    = 600,
};

wf_oauth_authorization_begin_result begin = {0};
wf_status st = wf_oauth_authorization_begin(transport, &server, &client,
                                            &client_auth, &opts, &begin); // needs network
if (st == WF_OK) {
    printf("redirect to: %s\n", begin.authorization_url);
    /* Persist begin.state_json atomically under begin.state before redirecting. */
}
wf_oauth_authorization_begin_result_free(&begin);
```

### `wf_oauth_authorization_complete` (callback → session)

```c
wf_oauth_authorization_complete_result done = {0};
wf_status st = wf_oauth_authorization_complete(
    transport, &server, &client, &client_auth,
    &params,            // populated by wf_oauth_callback_validate
    expected_state,     // the state you persisted at begin
    state_json, state_json_len,
    "https://my-app.example.com/callback",
    wf_oauth_now(), &done);                                            // needs network
if (st == WF_OK && done.error == NULL) {
    printf("logged in as %s\n", done.session.subject);
    /* Persist done.session_json under done.session.subject. */
}
wf_oauth_authorization_complete_result_free(&done);
```

### `wf_auth_client` (authenticated XRPC)

```c
wf_auth_client *auth = wf_auth_client_new(transport, &session, &server, &client_auth);

wf_response resp = {0};
wf_status st = wf_auth_client_query(auth, "app.bsky.feed.getTimeline",
                                     "limit=50", &resp);            // needs network
if (st == WF_OK) {
    /* resp.body holds the JSON. */
}
wf_response_free(&resp);

st = wf_auth_client_procedure(auth, "com.atproto.repo.createRecord",
                               "{\"repo\":\"did:plc:me\",...}", &resp); // needs network
wf_response_free(&resp);

wf_auth_client_free(auth);   // does NOT free transport or session
```
