/* authorizer.h -- internal: hand a client's XRPC calls to something that
 * authorises each one itself (an OAuth session's DPoP proofs). libcurl
 * transport only. */

#ifndef WOLFRAM_TRANSPORT_AUTHORIZER_H
#define WOLFRAM_TRANSPORT_AUTHORIZER_H

#include "wolfram/xrpc.h"

/* An upload is a POST that, like a bearer upload, is never proxied. */
typedef enum {
    WF_XRPC_CALL_QUERY,
    WF_XRPC_CALL_PROCEDURE,
    WF_XRPC_CALL_UPLOAD
} wf_xrpc_call;

/* Send one request to `url` through `client`. */
typedef wf_status (*wf_xrpc_authorizer_fn)(void *userdata,
                                           wf_xrpc_client *client,
                                           wf_xrpc_call call, const char *url,
                                           const char *content_type,
                                           const void *body, size_t body_len,
                                           wf_response *out);

/* NULL `fn` removes it. Only XRPC calls are handed over, never wf_http_*. */
void wf_xrpc_client_set_authorizer(wf_xrpc_client *client,
                                   wf_xrpc_authorizer_fn fn, void *userdata);

/* wf_http_post with an explicit body length. */
wf_status wf_http_post_bytes(wf_xrpc_client *client, const char *url,
                             const char *content_type, const void *body,
                             size_t body_len, const wf_http_header *headers,
                             size_t header_count, wf_response *out);

#endif
