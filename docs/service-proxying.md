# Service proxying and service auth audiences

Two things name another service: the `atproto-proxy` header, which asks your
PDS to forward a request, and `aud`, which says who a service-auth token is for.
Both are written with a raw `#`. Wolfram does any encoding the wire needs.

| Where | Accepted | On the wire |
|---|---|---|
| `atproto-proxy` value (`wf_xrpc_client_set_proxy`, the `_via` calls) | `did:…#service`; the service id is required | as written, in a header |
| `aud` argument (`wf_agent_get_service_auth_typed`, `wf_agent_service_client_new`, `get-service-auth --aud`) | `did:…` or `did:…#service` | query value, `#` becomes `%23` |
| OAuth `rpc:` scope `aud=` | `*`, or `did:…#service` | `%23` inside the scope string |

## The audience is never guessed

A `getServiceAuth` call needs an `aud`. Nothing is taken from the proxy header,
the client's default proxy or the service URL, and the request goes to the PDS
with no `atproto-proxy` header.

`wf_xrpc_audience_valid` says what is accepted. A missing or malformed value is
`WF_ERR_INVALID_ARG`, and nothing is sent. That includes a value already
percent-encoded as `%23`, which would otherwise go out as `%2523`. Other escapes
belong to the DID and pass: a `did:web` with a port is
`did:web:localhost%3A2583`, and goes out as `%253A`.

Which form a service expects is up to that service. Both are accepted here
because upstream has not settled on one.

```c
wf_server_auth_token token = {0};
wf_status status = wf_agent_get_service_auth_typed(
    agent, "did:web:feed.example#bsky_fg", 0,
    "app.bsky.feed.getFeedSkeleton", &token);
```

## Chat

`chat.bsky.*` is the one place with a default. `wf_agent_chat_service_resolve`
uses the chat DID the PDS advertises in `describeServer`, and
`did:web:api.bsky.chat#bsky_chat` when none is read from it
(`wf_chat_proxy_identifier(NULL)`). An advertised value that cannot form a
`did#bsky_chat` reference is `WF_ERR_PARSE`.

## Verifying tokens on a server

This is the other direction, and the two checks differ. With an audience
required, the XRPC server auth (`xrpc_server_auth.h`) compares a service token's `aud` with the
server's DID exactly. For an OAuth access token it also accepts that DID with a
service fragment. `wf_server_create_service_auth` signs whatever non-empty `aud`
it is given.
