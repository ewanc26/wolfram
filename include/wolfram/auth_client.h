/**
 * auth_client.h — Authenticated XRPC client with automatic DPoP and session
 * management.
 *
 * This module provides a high-level wrapper around `wf_xrpc_client` that
 * automatically attaches DPoP proofs to requests and handles session
 * expiration and DPoP nonce rotation.
 */

#ifndef WOLFRAM_AUTH_CLIENT_H
#define WOLFRAM_AUTH_CLIENT_H

#include <stddef.h>
#include "wolfram/xrpc.h"
#include "wolfram/oauth.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Opaque authenticated client. */
typedef struct wf_auth_client wf_auth_client;

/**
 * Create a new authenticated client.
 * The client does not own the `xrpc_client` or the `session_state`.
 * They must outlive the `auth_client`.
 *
 * Returns NULL on allocation failure.
 */
wf_auth_client *wf_auth_client_new(wf_xrpc_client *client,
                                   wf_oauth_session_state *session,
                                   const wf_oauth_server_metadata *server,
                                   const wf_oauth_client_auth *client_auth);

/**
 * Store a rotated session. `session_json` is wf_oauth_session_state_serialize
 * output: it holds the tokens and the DPoP private key, so treat it as a
 * secret and never log it. It is only valid during the call.
 *
 * Return WF_OK only once the new data is durable.
 */
typedef wf_status (*wf_auth_client_persist_fn)(void *userdata,
                                               const char *session_json);

/**
 * Persist the session every time a refresh rotates it. A refresh token is
 * single use: if the rotated one is lost, the user has to sign in again.
 *
 * The contract for the callback:
 *  - Replace the stored session atomically: write a temporary file, flush it,
 *    then rename it over the old one. A power cut must leave one whole session,
 *    old or new.
 *  - It runs after the server has rotated the tokens and before any request
 *    uses the new access token.
 *  - It also runs when a refresh fails but the server's unusable reply carried
 *    the new refresh token. The request still returns the refresh's error.
 *  - If it fails, the request returns its status and nothing is sent. The new
 *    tokens stay in memory (the old refresh token is spent, so there is no
 *    going back), and every later call tries to store them again first.
 *
 * Only one auth client, in one thread, may use a stored session at a time:
 * two refreshes of the same token revoke the session.
 *
 * Power lost between the server's reply and the rename still loses the
 * session; no client can close that window.
 */
void wf_auth_client_set_persist(wf_auth_client *auth_client,
                                wf_auth_client_persist_fn persist,
                                void *userdata);

/*
 * On every request made through an auth client, WF_ERR_AUTH means the session
 * is over (its refresh token was refused, it has none, or the account moved to
 * another authorization server): delete it and sign in again. Keep the session
 * on any other failure.
 */

/**
 * Free the authenticated client.
 * Does not free the `xrpc_client` or the `session_state`.
 * Safe to call with NULL.
 */
void wf_auth_client_free(wf_auth_client *auth_client);

/**
 * Issue an authenticated XRPC query (GET) with a pre-encoded query string.
 *
 * Automatically handles DPoP proof generation, DPoP nonce rotation,
 * and session refresh if the token has expired.
 *
 * On WF_OK, `out` is populated and must be released with `wf_response_free`.
 */
wf_status wf_auth_client_query(wf_auth_client *auth_client, const char *nsid,
                               const char *query_string, wf_response *out);

/**
 * Issue an authenticated XRPC query (GET) with structured parameters.
 *
 * Wraps `wf_auth_client_query` with the same parameter encoding used by
 * `wf_xrpc_query_params`. Designed for generated lexicon wrappers.
 */
wf_status wf_auth_client_query_params(wf_auth_client *auth_client,
                                      const char *nsid,
                                      const wf_xrpc_param *params,
                                      size_t param_count, wf_response *out);

/**
 * Issue an authenticated XRPC procedure (POST).
 *
 * Automatically handles DPoP proof generation, DPoP nonce rotation,
 * and session refresh if the token has expired.
 *
 * On WF_OK, `out` is populated and must be released with `wf_response_free`.
 */
wf_status wf_auth_client_procedure(wf_auth_client *auth_client,
                                   const char *nsid, const char *json_body,
                                   wf_response *out);

/**
 * Upload an authenticated blob to `xrpc/{nsid}`.
 *
 * Automatically handles DPoP proof generation, DPoP nonce rotation,
 * and transparent access-token refresh (refreshing once on a 401 and
 * re-issuing with the new token).
 */
wf_status wf_auth_client_upload_blob(wf_auth_client *auth_client,
                                     const char *nsid, const void *data,
                                     size_t data_len, const char *content_type,
                                     wf_response *out);

/**
 * Best-effort refresh of the bound session.
 *
 * Refreshes the access token in place only when it is missing or expired
 * (`expires_at <= 0` or in the past); if a still-valid token is present no
 * network call is made. Returns WF_OK when a usable access token is available.
 *
 * Ownership: `auth_client` is not freed; the refreshed `wf_oauth_session_state`
 * is updated in place and remains owned by whoever supplied it to
 * `wf_auth_client_new`.
 */
wf_status wf_auth_client_ensure_valid(wf_auth_client *auth_client);

#ifdef __cplusplus
}
#endif

#endif /* WOLFRAM_AUTH_CLIENT_H */
