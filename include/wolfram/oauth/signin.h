#ifndef WOLFRAM_OAUTH_SIGNIN_H
#define WOLFRAM_OAUTH_SIGNIN_H

/*
 * Sign-in for a client that cannot show a browser, such as a console: the
 * user types a handle, approves the request on another device, and the code
 * comes back to this one. It composes the pieces in the other oauth headers for
 * a public client (no client secret). Showing the URL, receiving the callback
 * and storing what comes back are the caller's job; see docs/oauth.md.
 *
 * Every function makes network requests. Give them a transport that holds no
 * bearer token: its credentials would be sent to the hosts being discovered.
 */

#include <stddef.h>
#include <stdint.h>

#include "wolfram/oauth/flow.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct wf_oauth_signin_options {
    const char *handle;       /* "alice.example" or "@alice.example" */
    const char *client_id;    /* URL of the hosted client metadata */
    const char *redirect_uri; /* NULL: the metadata's first */
    /* NULL: the metadata's scope. Sent as given; "transition:generic" is
     * refused. */
    const char *scope;
    const char *app_state; /* optional, returned on completion */
    int64_t state_ttl;     /* seconds; 600 when <= 0 */
    /* Nonzero: have `code`, `state` and `iss` returned in the fragment of
     * redirect_uri, which a web server's logs never see, when the server
     * lists that mode. The redirect page must read them in the browser, and
     * still handle the query for servers that do not. */
    int prefer_fragment;
} wf_oauth_signin_options;

/** Owned result of wf_oauth_signin_begin. */
typedef struct wf_oauth_signin {
    char *handle; /* normalised: no "@", lower case */
    char *did;    /* what the handle resolved to */
    char *issuer; /* the authorization server: `iss` in the callback */
    char *authorization_url;
    char *state;
    /* Secret: holds the PKCE verifier and DPoP private key. Keep it until the
     * callback, then delete it. */
    char *state_json;
    int64_t url_expires_in; /* seconds the server will accept the URL for */
} wf_oauth_signin;

/**
 * Resolve the handle to its DID, data server and authorization server, push the
 * authorization request and return the URL to approve. The handle must be
 * claimed by the DID document, and only that DID can complete the sign-in.
 *
 * A DID is not accepted as a handle. Consoles have no DNS TXT lookup, so there
 * a handle resolves only through https://<handle>/.well-known/atproto-did
 * unless wf_handle_set_dns_txt_resolver supplies one.
 */
wf_status wf_oauth_signin_begin(wf_xrpc_client *transport,
                                const wf_oauth_signin_options *options,
                                wf_oauth_signin *out);
void wf_oauth_signin_free(wf_oauth_signin *signin);

/**
 * Finish with the callback's `state`, `code` and `iss` (all three;
 * relay.h gets them from the relay or a typed code), checked against the stored
 * state. On WF_OK, persist out->session_json atomically before using the
 * session, then delete the pending state. WF_ERR_PERMISSION means another
 * account approved. WF_ERR_HTTP with out->error set means the request was
 * denied.
 *
 * The server may grant less than was asked: check out->session.scope. Free
 * with wf_oauth_authorization_complete_result_free.
 */
wf_status wf_oauth_signin_complete(
    wf_xrpc_client *transport, const char *client_id, const char *redirect_uri,
    const wf_oauth_callback_params *params, const char *expected_state,
    const char *state_json, size_t state_json_len,
    wf_oauth_authorization_complete_result *out);

/**
 * Revoke the session at its authorization server. Delete the stored session
 * whatever this returns: a user signing out offline is still signing out.
 * WF_ERR_UNSUPPORTED means the server has no revocation endpoint.
 */
wf_status wf_oauth_signout(wf_xrpc_client *transport, const char *client_id,
                           const wf_oauth_session_state *session);

#ifdef __cplusplus
}
#endif

#endif /* WOLFRAM_OAUTH_SIGNIN_H */
