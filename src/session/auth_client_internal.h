/* auth_client_internal.h -- what wf_agent needs from an auth client. */

#ifndef WOLFRAM_AUTH_CLIENT_INTERNAL_H
#define WOLFRAM_AUTH_CLIENT_INTERNAL_H

#include "../transport/authorizer.h"
#include "wolfram/auth_client.h"

const wf_oauth_session_state *
wf_auth_client_session(const wf_auth_client *auth_client);

/* A wf_xrpc_authorizer_fn; `userdata` is the auth client. */
wf_status wf_auth_client_authorize(void *userdata, wf_xrpc_client *client,
                                   wf_xrpc_call call, const char *url,
                                   const char *content_type, const void *body,
                                   size_t body_len, wf_response *out);

#endif
