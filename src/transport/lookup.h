/*
 * The GET behind handle, DID document and PLC log lookups, which are made
 * without the client's credentials.
 */
#ifndef WOLFRAM_TRANSPORT_LOOKUP_H
#define WOLFRAM_TRANSPORT_LOOKUP_H

#include "wolfram/xrpc.h"

/*
 * Like wf_http_get_limited, keeping the client's CA bundle, TLS hooks and
 * timeouts, but sending none of its credentials. An https:// lookup stays
 * HTTPS on every redirect and follows at most 3; an http:// one (a local
 * directory or did:web:localhost) follows none.
 */
wf_status wf_http_get_lookup(wf_xrpc_client *client, const char *url,
                             size_t max_bytes, wf_response *out);

#endif
