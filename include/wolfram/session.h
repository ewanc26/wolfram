/**
 * session.h — PDS session management.
 *
 * Wraps an XRPC client with credential-based session management:
 * login (createSession), refresh (refreshSession), get (getSession),
 * and logout (deleteSession). Manages auth tokens on the underlying
 * client automatically.
 *
 * The session owns its XRPC client — freeing the session frees the client.
 */

#ifndef WOLFRAM_SESSION_H
#define WOLFRAM_SESSION_H

#include "wolfram/xrpc.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Session data, populated by login/refresh and read by the caller. */
typedef struct wf_session_data {
    char *access_jwt;
    char *refresh_jwt;
    char *handle;
    char *did;
    char *email;           /* NULL if not returned by server */
    int email_confirmed;   /* -1 if unknown */
    int email_auth_factor; /* -1 if unknown */
    int active;            /* -1 if unknown */
    char *status;          /* NULL if not returned */
    char *pds_url;         /* PDS endpoint from didDoc#atproto_pds, or NULL */
} wf_session_data;

/** A session manager. Owns its XRPC client. */
typedef struct wf_session {
    wf_xrpc_client *client;
    wf_session_data data;
    int has_session;
    /* The HTTP status and XRPC error name of the last login or refresh
     * response, as reported by wf_session_last_http_status and
     * wf_session_last_xrpc_error. Owned by the session. */
    long last_http_status;
    char *last_xrpc_error;
} wf_session;

/**
 * Create a new session manager bound to a PDS service URL.
 * Returns NULL on allocation failure.
 */
wf_session *wf_session_new(const char *service_base_url);

/** Free a session and its underlying XRPC client. Safe to call with NULL. */
void wf_session_free(wf_session *session);

/**
 * Log in with an identifier (handle or email) and password.
 * Calls com.atproto.server.createSession.
 *
 * On WF_OK, session->data is populated and the access JWT is set
 * as the auth token on the underlying client. A rejected login returns:
 *   - WF_ERR_AUTH for HTTP 401, and for HTTP 400 or 403 whose XRPC error is
 *     an authentication error (AuthFactorTokenRequired, for a missing 2FA
 *     code, among them);
 *   - WF_ERR_RATE_LIMIT for HTTP 429;
 *   - WF_ERR_HTTP for any other non-2xx, including 5xx, with the status in
 *     wf_session_last_http_status;
 *   - WF_ERR_NETWORK or WF_ERR_TLS when no response arrived.
 * The XRPC error name is in wf_session_last_xrpc_error. See docs/failure.md.
 */
wf_status wf_session_login(wf_session *session, const char *identifier,
                           const char *password);

/**
 * Optional fields for com.atproto.server.createSession beyond the
 * identifier/password pair.
 */
typedef struct wf_session_login_opts {
    /** Two-factor `authFactorToken`. NULL or empty omits the field. */
    const char *auth_factor_token;
    /** Include `allowTakendown: true` when non-zero (0 omits the field). */
    int allow_takendown;
} wf_session_login_opts;

/**
 * Log in like wf_session_login, additionally sending the optional
 * createSession input fields carried by `opts` (may be NULL, which behaves
 * exactly like wf_session_login).
 */
wf_status wf_session_login_with_opts(wf_session *session,
                                     const char *identifier,
                                     const char *password,
                                     const wf_session_login_opts *opts);

/**
 * Serialise the credentials needed to resume a session (access and refresh
 * JWTs, handle, DID and PDS URL) as a single-line JSON object. The caller
 * frees *out_json with free(). The output contains live tokens: treat it as
 * a secret and never log it.
 */
wf_status wf_session_data_to_json(const wf_session_data *data, char **out_json);

/**
 * Parse JSON produced by wf_session_data_to_json into `out` (initialised by
 * this call). accessJwt, refreshJwt, handle and did are required; pdsUrl is
 * optional. Free with wf_agent_session_data_free. On failure `out` is left
 * empty.
 */
wf_status wf_session_data_from_json(const char *json, size_t json_len,
                                    wf_session_data *out);

/**
 * Resume previously persisted credentials, then immediately refresh them.
 *
 * `data` and all strings it points to remain caller-owned; the session makes
 * a deep copy. At minimum access_jwt, refresh_jwt, handle, and did are
 * required. The copied credentials remain installed if the refresh fails.
 */
wf_status wf_session_resume(wf_session *session, const wf_session_data *data);

/**
 * Resume persisted credentials without rotating the refresh token.
 *
 * The access JWT is checked with com.atproto.server.getSession. Only when the
 * server refuses it (a 401, or an AuthenticationRequired, ExpiredToken or
 * InvalidToken error) does this call refresh, so a second process that holds
 * the same credentials keeps a valid refresh token. Use it when more than one
 * process resumes one session; wf_session_resume always refreshes.
 *
 * `data` and all strings it points to remain caller-owned; the session makes
 * a deep copy. After a transient failure the copied credentials stay installed,
 * so the caller can retry. A refused refresh drops the session, as
 * wf_session_refresh does.
 */
wf_status wf_session_restore(wf_session *session, const wf_session_data *data);

/**
 * Refresh the session using the refresh JWT.
 * Calls com.atproto.server.refreshSession.
 *
 * Temporarily swaps the auth token to the refresh JWT for this call,
 * then restores the new access JWT afterwards.
 *
 * On WF_OK, session->data is updated with fresh tokens. WF_ERR_AUTH means the
 * session has been dropped (has_session is 0). WF_ERR_RATE_LIMIT and
 * WF_ERR_HTTP (any other non-2xx, 5xx included) keep the session, so the
 * caller can retry; the status is in wf_session_last_http_status.
 */
wf_status wf_session_refresh(wf_session *session);

/**
 * The HTTP status of the response to the last wf_session_login,
 * wf_session_login_with_opts, wf_session_resume or wf_session_refresh call, or
 * 0 when that call got no HTTP response (a transport failure, or an argument
 * error before any request). Other session calls do not change it.
 */
long wf_session_last_http_status(const wf_session *session);

/**
 * The XRPC error name (for example "AuthFactorTokenRequired" or
 * "InternalServerError") in the body of the last login or refresh response,
 * or NULL when there was none. Owned by the session and valid until the next
 * login or refresh; copy it to keep it. Unlike wf_xrpc_last_error, which holds
 * the message when the server sent one, this is always the name.
 */
const char *wf_session_last_xrpc_error(const wf_session *session);

/**
 * Get current session info from the server.
 * Calls com.atproto.server.getSession (GET, requires access JWT).
 *
 * On WF_OK, session->data fields are updated from the server response.
 */
wf_status wf_session_get(wf_session *session);

/**
 * Log out — delete the current session on the server.
 * Calls com.atproto.server.deleteSession (POST, requires refresh JWT).
 *
 * Clears session data and auth token regardless of server response.
 */
wf_status wf_session_delete(wf_session *session);

/** Returns 1 if the session has tokens (login succeeded), 0 otherwise. */
int wf_session_has_session(const wf_session *session);

#ifdef __cplusplus
}
#endif

#endif /* WOLFRAM_SESSION_H */
