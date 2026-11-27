# AT Protocol Spaces (experimental)

Spaces are the AT Protocol extension for permissioned data: records kept under
access control instead of broadcast to the whole network. They are access
control, not encryption. They are in beta upstream from 2026-12-01 and still
changing, so **everything under `wolfram/spaces/` is experimental**: it can
change or be removed in any release, with no deprecation period.

## What this follows

| Source | Revision |
| --- | --- |
| [Spaces field guide](https://atproto.how/atproto-spaces-field-guide) | revised 2026-11-26 |
| [Proposal 0016](https://github.com/bluesky-social/proposals/blob/b54ec6853bab77edd4fd373804a480633094b324/0016-permissioned-data/README.md) | `b54ec68` |
| [Lexicons and `@atproto/space`](https://github.com/bluesky-social/atproto/tree/fe4a2fe44c68303678977f40a54aa5656421ab9a) (`main`, merged in `209184e`) | `fe4a2fe` |

Where they disagree, the lexicons win. Progress is tracked in
[#35](https://github.com/ewanc26/wolfram/issues/35).

## Endpoints and validation

The Spaces lexicons are vendored under `lexicons/`, so `wolfram/atproto_lex.h`
has types for them and wrappers for the JSON endpoints, in every build that has
those wrappers. They send ordinary XRPC requests, which suits the calls a
member makes to their own PDS with OAuth. Calls made with a space credential
need the signature headers and MAC checks below, which the wrappers do not add.
`importRepo` and `importSpaceMeta` upload STAR archives and have no wrapper.

Lexicon validation accepts the three-part form for `space-ref`, and both public
and space URIs for `at-uri`.

## URIs

`wolfram/spaces/uri.h` builds on every target, consoles included.

```text
at:space/<authority>/<type>/<skey>
at:space/<authority>/<type>/<skey>/<author>/<collection>/<rkey>
```

The first DID of a space URI is the space **authority**, not the author. A
client that takes "the DID" out of a URI has to check which kind it holds:
`wf_space_uri_has_prefix` tells them apart, and `wf_syntax_aturi_parse` stays
for public `at://` URIs only.

```c
wf_space_uri uri;
if (wf_space_uri_parse(text, &uri) == WF_OK) {
    const char *author = uri.author; /* NULL for a space reference */
    wf_space_uri_free(&uri);
}
```

## Building the rest

Only the URI module is always built. Everything else needs a hosted build with
`-DWOLFRAM_BUILD_SPACES=ON`, which also fetches BLAKE3. The option defines
`WOLFRAM_HAS_SPACES` for code that links Wolfram. Console and Windows builds
can recognise space URIs but cannot read or write spaces.

## Set hash

`wolfram/spaces/lthash.h` keeps the 2048-byte LtHash state of a space repo.
A syncer applies each record operation to its own state and compares the digest
with the commit's `data`; a mismatch means the copy has drifted.

```c
wf_space_lthash hash;
unsigned char digest[WF_SPACE_DIGEST_BYTES];

wf_space_lthash_init(&hash);
wf_space_lthash_apply(&hash, collection, rkey, prev_cid, cid);
wf_space_lthash_digest(&hash, digest);
```

The digest alone proves nothing: check the commit it is compared with first.

## Shared secret

`wolfram/spaces/kem.h` derives the secret a response is MACed with. The syncer
encapsulates against the author's `#atproto_kem` key and sends the returned key
share as the `keyid` of its MAC request; the repo host decapsulates it. Derive
a new one for every request, including each retry and each page, and wipe the
secret when the response has been checked.

## Requests and responses

`wolfram/spaces/httpsig.h` covers both signature kinds. All header arguments are
field values.

A syncer signs each request that presents a credential, then checks the MAC on
the response:

```c
wf_space_credential_sign(&credential_key, authorization, repo_did, &signature);

wf_space_kem_encapsulate(author_kem_key, &key_share, secret);
wf_space_mac_request_format(WF_SPACE_MAC_COMMIT, key_share, &accept);
/* send Authorization, Atproto-Space-Audience, signature.signature_input,
 * signature.signature and Accept-Signature, then: */
wf_space_commit_parse_json(body_commit, body_len, &commit);
wf_space_commit_verify(&commit, repo_did, space, key_share, secret,
                       commit_header, signature_input, signature_header);
```

A repo host does the reverse: `wf_space_credential_verify`, then
`wf_space_mac_request_parse`, `wf_space_kem_decapsulate` and
`wf_space_commit_mac` or `wf_space_record_mac`.

- `WF_ERR_VALIDATION` means the peer's input is wrong. A host answers a bad
  `Accept-Signature` with `InvalidSpaceMac`. A syncer whose check fails
  refreshes the author's DID document and retries with a new encapsulation.
- A credential signature covers the credential and the audience only, so it
  can be replayed to the same host until the credential expires. That is the
  design. Verifiers accept high-S signatures here.
- To read the MAC headers through Wolfram's transport, turn on
  `wf_xrpc_client_set_capture_headers` and read each one with
  `wf_response_header`. The socket transports (Wii, Windows, Mac OS 9) do not capture
  them.

## Tokens

`wolfram/spaces/token.h` parses, verifies and mints the delegation token, the
client attestation and the space credential. Checking a token takes three
calls, in any order, all of which must pass:

```c
wf_space_token_parse(WF_SPACE_TOKEN_CREDENTIAL, jwt, &token); /* structure */
wf_space_token_verify_signature(&token, issuer_atproto_key);
wf_space_token_check_claims(&token, now, NULL, space);
```

Resolving the issuer's key, remembering a single-use `jti` and honouring
`notifyCredentialsRevoked` are the caller's work. A delegation token and a
client attestation are addressed to `<authority>#atproto_pds`
(`wf_space_host_audience`). ES256K needs a build with libsecp256k1.

## Not here yet

Credential-authenticated sync requests, STAR archives, OAuth `space:` scopes
and the host side of the space methods are not implemented.
>>>>>>> 9b0f540 (feat(network): capture response headers when a client asks for them)
Spaces are not exposed through the C++, .NET or Node bindings, and nothing here
is part of the Mac OS 9 target.
