/**
 * auth_client.c — Authenticated XRPC client with automatic DPoP and session
 * management.
 */

#include "../transport/authorizer.h"
#include "../transport/percent.h"
#include "auth_client_internal.h"
#include "wolfram/auth_client.h"
#include "wolfram/oauth.h"
#include "wolfram/xrpc.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>

struct wf_auth_client {
    wf_xrpc_client *client;
    wf_oauth_session_state *session;
    const wf_oauth_server_metadata *server;
    const wf_oauth_client_auth *client_auth;
    /* The newest DPoP nonce the resource server sent. Kept between calls so a
     * request starts with it instead of costing a 401 and a retry. */
    char *dpop_nonce;
    /* The data server before a refresh found that the account had moved, so
     * that requests still addressed to it follow. NULL if it has not. */
    char *moved_from;
    wf_auth_client_persist_fn persist;
    void *persist_userdata;
    int persist_pending; /* rotated tokens not yet stored */
};

wf_auth_client *wf_auth_client_new(wf_xrpc_client *client,
                                   wf_oauth_session_state *session,
                                   const wf_oauth_server_metadata *server,
                                   const wf_oauth_client_auth *client_auth) {
    if (!client || !session || !client_auth) return NULL;
    wf_auth_client *auth_client = calloc(1, sizeof(*auth_client));
    if (!auth_client) return NULL;
    auth_client->client = client;
    auth_client->session = session;
    auth_client->server = server;
    auth_client->client_auth = client_auth;
    return auth_client;
}

void wf_auth_client_free(wf_auth_client *auth_client) {
    if (!auth_client) return;
    free(auth_client->dpop_nonce);
    free(auth_client->moved_from);
    free(auth_client);
}

void wf_auth_client_set_persist(wf_auth_client *auth_client,
                                wf_auth_client_persist_fn persist,
                                void *userdata) {
    if (!auth_client) return;
    auth_client->persist = persist;
    auth_client->persist_userdata = userdata;
}

/* Store rotated tokens that have not been stored yet. */
static wf_status auth_client_flush(wf_auth_client *auth_client) {
    char *json = NULL;
    wf_status status;
    if (!auth_client->persist_pending) return WF_OK;
    status = wf_oauth_session_state_serialize(auth_client->session, &json);
    if (status == WF_OK)
        status = auth_client->persist
                     ? auth_client->persist(auth_client->persist_userdata, json)
                     : WF_OK;
    if (json) {
        volatile char *wipe = json;
        while (*wipe) *wipe++ = '\0';
        free(json);
    }
    if (status == WF_OK) auth_client->persist_pending = 0;
    return status;
}

/* Build the credential value ("DPoP <token>") for an Authorization header
 * for the current token, or NULL when no token is available. Caller owns the
 * result. The header name ("Authorization") is supplied by the caller. */
static char *auth_client_build_authorization(const char *access_token) {
    if (!access_token) return NULL;
    size_t needed = strlen("DPoP ") + strlen(access_token) + 1;
    char *authorization = malloc(needed);
    if (!authorization) return NULL;
    snprintf(authorization, needed, "DPoP %s", access_token);
    return authorization;
}

static wf_status auth_client_call(wf_auth_client *auth_client, const char *nsid,
                                  const char *query_string, wf_xrpc_call call,
                                  const char *content_type, const void *body,
                                  size_t body_len, wf_response *out);

/* The part of `url` after `server`/xrpc/, or NULL if it is not there. */
static const char *auth_client_path_at(const char *url, const char *server) {
    size_t n = server ? strlen(server) : 0;
    while (n > 0 && server[n - 1] == '/') n--;
    if (n == 0 || strncmp(url, server, n) != 0 ||
        strncmp(url + n, "/xrpc/", strlen("/xrpc/")) != 0)
        return NULL;
    return url + n;
}

/* `url` at the account's present server: a copy, or NULL on allocation. */
static char *auth_client_retarget(const wf_auth_client *auth_client,
                                  const char *url) {
    const char *path = auth_client_path_at(url, auth_client->moved_from);
    const char *base = path ? auth_client->session->audience : "";
    if (!path) path = url;
    size_t n = strlen(base);
    while (n > 0 && base[n - 1] == '/') n--;
    char *out = malloc(n + strlen(path) + 1);
    if (!out) return NULL;
    memcpy(out, base, n);
    strcpy(out + n, path);
    return out;
}

/* Refresh the access token in place using the stored refresh token.
 * Returns WF_OK on success; a transport/parse error (e.g. refresh rejected,
 * or no refresh token) otherwise. Does not touch `out`. */
static wf_status auth_client_refresh(wf_auth_client *auth_client) {
    if (!auth_client->session->refresh_token) return WF_ERR_AUTH;
    if (!auth_client->server || !auth_client->client_auth)
        return WF_ERR_NOT_FOUND;
    char *before = auth_client->session->audience
                       ? strdup(auth_client->session->audience)
                       : NULL;
    if (auth_client->session->audience && !before) return WF_ERR_ALLOC;
    const char *held = auth_client->session->refresh_token;
    char *spent = strdup(held);
    if (!spent) {
        free(before);
        return WF_ERR_ALLOC;
    }
    wf_status status = wf_oauth_session_refresh(
        auth_client->client, auth_client->server, auth_client->client_auth,
        auth_client->session, wf_oauth_now());
    int rotated = strcmp(spent, auth_client->session->refresh_token) != 0;
    for (volatile char *p = spent; *p; p++) *p = '\0';
    free(spent);
    if (status != WF_OK) {
        /* A failed refresh can still have rotated the token. A failed store
         * stays pending and is retried by the next call. */
        if (rotated) {
            auth_client->persist_pending = auth_client->persist != NULL;
            (void)auth_client_flush(auth_client);
        }
        free(before);
        return status;
    }
    if (before && auth_client->session->audience &&
        strcmp(before, auth_client->session->audience) != 0 &&
        !auth_client->moved_from) {
        /* Keep the first: clients are still addressed to it after later
         * moves. */
        auth_client->moved_from = before;
    } else {
        free(before);
    }
    auth_client->persist_pending = auth_client->persist != NULL;
    return auth_client_flush(auth_client);
}

/* Forward declarations of internal helpers */
static wf_status auth_client_perform(wf_auth_client *auth_client,
                                     wf_xrpc_client *client,
                                     const char *full_url, wf_xrpc_call call,
                                     const char *content_type, const void *body,
                                     size_t body_len, wf_response *out);

static wf_status wf_auth_client_ensure_session(wf_auth_client *auth_client,
                                               int64_t now);

wf_status wf_auth_client_query(wf_auth_client *auth_client, const char *nsid,
                               const char *query_string, wf_response *out) {
    if (!auth_client || !nsid || !out) return WF_ERR_INVALID_ARG;

    wf_status status =
        wf_auth_client_ensure_session(auth_client, wf_oauth_now());
    if (status != WF_OK) return status;

    return auth_client_call(auth_client, nsid, query_string, WF_XRPC_CALL_QUERY,
                            NULL, NULL, 0, out);
}

wf_status wf_auth_client_query_params(wf_auth_client *auth_client,
                                      const char *nsid,
                                      const wf_xrpc_param *params,
                                      size_t param_count, wf_response *out) {
    if (!auth_client || !nsid || !out || (param_count > 0 && !params)) {
        return WF_ERR_INVALID_ARG;
    }
    if (param_count == 0) {
        return wf_auth_client_query(auth_client, nsid, NULL, out);
    }
    char **names = calloc(param_count, sizeof(*names));
    char **values = calloc(param_count, sizeof(*values));
    if (!names || !values) {
        free(names);
        free(values);
        return WF_ERR_ALLOC;
    }
    size_t query_len = 2; /* the '?' and the terminating NUL */
    wf_status status = WF_OK;
    for (size_t i = 0; i < param_count; i++) {
        if (!params[i].name || !params[i].value) {
            status = WF_ERR_INVALID_ARG;
            break;
        }
        names[i] = wf_percent_encode(params[i].name);
        values[i] = wf_percent_encode(params[i].value);
        if (!names[i] || !values[i]) {
            status = WF_ERR_ALLOC;
            break;
        }
        query_len += strlen(names[i]) + 1 + strlen(values[i]);
        if (i > 0) query_len++;
    }
    if (status != WF_OK) {
        for (size_t i = 0; i < param_count; i++) {
            free(names[i]);
            free(values[i]);
        }
        free(names);
        free(values);
        return status;
    }
    char *query = malloc(query_len);
    if (!query) {
        for (size_t i = 0; i < param_count; i++) {
            free(names[i]);
            free(values[i]);
        }
        free(names);
        free(values);
        return WF_ERR_ALLOC;
    }
    query[0] = '?';
    size_t pos = 1;
    for (size_t i = 0; i < param_count; i++) {
        if (i > 0) query[pos++] = '&';
        memcpy(query + pos, names[i], strlen(names[i]));
        pos += strlen(names[i]);
        query[pos++] = '=';
        memcpy(query + pos, values[i], strlen(values[i]));
        pos += strlen(values[i]);
    }
    query[pos] = '\0';
    for (size_t i = 0; i < param_count; i++) {
        free(names[i]);
        free(values[i]);
    }
    free(names);
    free(values);

    status = wf_auth_client_query(auth_client, nsid, query, out);
    free(query);
    return status;
}

wf_status wf_auth_client_procedure(wf_auth_client *auth_client,
                                   const char *nsid, const char *json_body,
                                   wf_response *out) {
    if (!auth_client || !nsid || !out) return WF_ERR_INVALID_ARG;

    wf_status status =
        wf_auth_client_ensure_session(auth_client, wf_oauth_now());
    if (status != WF_OK) return status;

    return auth_client_call(auth_client, nsid, NULL, WF_XRPC_CALL_PROCEDURE,
                            "application/json", json_body,
                            json_body ? strlen(json_body) : 0, out);
}

wf_status wf_auth_client_upload_blob(wf_auth_client *auth_client,
                                     const char *nsid, const void *data,
                                     size_t data_len, const char *content_type,
                                     wf_response *out) {
    if (!auth_client || !nsid || !data || data_len == 0 || !content_type ||
        !*content_type || !out) {
        return WF_ERR_INVALID_ARG;
    }

    wf_status status =
        wf_auth_client_ensure_session(auth_client, wf_oauth_now());
    if (status != WF_OK) return status;

    return auth_client_call(auth_client, nsid, NULL, WF_XRPC_CALL_UPLOAD,
                            content_type, data, data_len, out);
}

/* Build `base`/xrpc/`nsid`[?query] on the client's own transport and send. */
static wf_status auth_client_call(wf_auth_client *auth_client, const char *nsid,
                                  const char *query_string, wf_xrpc_call call,
                                  const char *content_type, const void *body,
                                  size_t body_len, wf_response *out) {
    char *base_url = wf_xrpc_get_base_url(auth_client->client);
    if (!base_url) return WF_ERR_ALLOC;

    /* Callers pass the query with or without its '?'; join it with one. */
    if (query_string && query_string[0] == '?') query_string++;
    if (query_string && query_string[0] == '\0') query_string = NULL;

    size_t url_cap = strlen(base_url) + strlen("/xrpc/") + strlen(nsid) + 1 +
                     (query_string ? strlen(query_string) + 1 : 0);
    char *url = malloc(url_cap);
    if (!url) {
        free(base_url);
        return WF_ERR_ALLOC;
    }
    snprintf(url, url_cap, "%s/xrpc/%s%s%s", base_url, nsid,
             query_string ? "?" : "", query_string ? query_string : "");
    free(base_url);

    wf_status status =
        auth_client_perform(auth_client, auth_client->client, url, call,
                            content_type, body, body_len, out);
    free(url);
    return status;
}

const wf_oauth_session_state *
wf_auth_client_session(const wf_auth_client *auth_client) {
    return auth_client ? auth_client->session : NULL;
}

wf_status wf_auth_client_authorize(void *userdata, wf_xrpc_client *client,
                                   wf_xrpc_call call, const char *url,
                                   const char *content_type, const void *body,
                                   size_t body_len, wf_response *out) {
    wf_auth_client *auth_client = userdata;

    /* The token is for the account's own PDS and is never sent elsewhere. */
    if (!auth_client_path_at(url, auth_client->session->audience) &&
        !auth_client_path_at(url, auth_client->moved_from)) {
        return WF_ERR_PERMISSION;
    }

    wf_status status =
        wf_auth_client_ensure_session(auth_client, wf_oauth_now());
    if (status != WF_OK) return status;

    return auth_client_perform(auth_client, client, url, call, content_type,
                               body, body_len, out);
}

static wf_status wf_auth_client_ensure_session(wf_auth_client *auth_client,
                                               int64_t now) {
    wf_status flushed = auth_client_flush(auth_client);
    if (flushed != WF_OK) return flushed;
    if (auth_client->session->expires_at <= 0 ||
        now < auth_client->session->expires_at) {
        return WF_OK;
    }
    return auth_client_refresh(auth_client);
}

wf_status wf_auth_client_ensure_valid(wf_auth_client *auth_client) {
    if (!auth_client || !auth_client->session) return WF_ERR_INVALID_ARG;
    wf_status flushed = auth_client_flush(auth_client);
    if (flushed != WF_OK) return flushed;
    int64_t now = wf_oauth_now();
    /* A present, unexpired token is still valid: no network needed. */
    if (auth_client->session->access_token &&
        (auth_client->session->expires_at <= 0 ||
         now < auth_client->session->expires_at)) {
        return WF_OK;
    }
    /* Missing or expired: best-effort refresh in place. The caller owns
     * `auth_client`; the refreshed session state is updated in place and
     * remains owned by whoever supplied it. */
    return auth_client_refresh(auth_client);
}

/*
 * Issue a single authenticated request, transparently retrying once each for:
 *   - a proof refused while the clock was wrong,
 *   - a DPoP nonce rotation (401 with a fresh `dpop-nonce` header), and
 *   - an expired/revoked access token (401 without a nonce), by refreshing
 *     the token and re-issuing with the new bearer credential.
 * A refused refresh is WF_ERR_AUTH with the 401 in `out`; any other refresh
 * failure is returned as it is, with `out` empty.
 */
static wf_status auth_client_perform(wf_auth_client *auth_client,
                                     wf_xrpc_client *client,
                                     const char *full_url, wf_xrpc_call call,
                                     const char *content_type, const void *body,
                                     size_t body_len, wf_response *out) {
    wf_status status = WF_OK;
    char *dpop_nonce = NULL;
    char *authorization = NULL;
    char *proof_jwt = NULL;
    wf_oauth_dpop_proof_options proof_opts = {0};
    wf_oauth_dpop_key *dpop_key = auth_client->session->dpop_key;
    int refreshed = 0;
    int clock_retried = 0;

    if (!dpop_key) return WF_ERR_INVALID_ARG;
    /* A request refused before it is sent leaves `out` as it found it. */
    memset(out, 0, sizeof(*out));

    authorization =
        auth_client_build_authorization(auth_client->session->access_token);
    if (auth_client->dpop_nonce) dpop_nonce = strdup(auth_client->dpop_nonce);

    char *target = NULL;
    for (int attempt = 0; attempt < 5; attempt++) {
        /* A refresh below may have found the account on another server. */
        free(target);
        target = auth_client_retarget(auth_client, full_url);
        if (!target) {
            status = WF_ERR_ALLOC;
            break;
        }
        proof_opts.http_method = call == WF_XRPC_CALL_QUERY ? "GET" : "POST";
        proof_opts.http_uri = target;
        proof_opts.nonce = dpop_nonce;
        /* A DPoP-bound access token must be named in the proof (`ath`). */
        proof_opts.access_token = auth_client->session->access_token;

        long offset = wf_oauth_clock_offset();
        status = wf_oauth_dpop_proof_create(dpop_key, &proof_opts, &proof_jwt);
        if (status != WF_OK) {
            free(proof_jwt);
            break;
        }

        wf_http_header headers[4];
        size_t header_count = 0;
        if (authorization) {
            headers[header_count++] =
                (wf_http_header){"Authorization", authorization};
        }
        headers[header_count++] = (wf_http_header){"DPoP", proof_jwt};
        /* A proxied service (chat.bsky.*) is reached through the PDS named by
         * the client's base URL. The raw HTTP calls below do not read the
         * client's proxy setting, so it is sent here. Uploads go to the PDS
         * itself. */
        if (call != WF_XRPC_CALL_UPLOAD && wf_xrpc_client_get_proxy(client)) {
            headers[header_count++] = (wf_http_header){
                "atproto-proxy", wf_xrpc_client_get_proxy(client)};
        }
        /* atproto-accept-labelers likewise: without it the AppView applies
         * only its default labelers to the views an OAuth session reads. */
        if (call != WF_XRPC_CALL_UPLOAD &&
            wf_xrpc_client_get_accept_labelers(client)) {
            headers[header_count++] =
                (wf_http_header){"atproto-accept-labelers",
                                 wf_xrpc_client_get_accept_labelers(client)};
        }

        if (call != WF_XRPC_CALL_QUERY) {
            status = wf_http_post_bytes(client, target, content_type, body,
                                        body_len, headers, header_count, out);
        } else {
            status = wf_http_get_with_headers(client, target, headers,
                                              header_count, out);
        }

        free(proof_jwt);
        proof_jwt = NULL;

        wf_oauth_clock_observe(out->server_date);

        /* Remember the server's latest nonce for the next call. */
        if (out->dpop_nonce &&
            (!auth_client->dpop_nonce ||
             strcmp(auth_client->dpop_nonce, out->dpop_nonce) != 0)) {
            char *copy = strdup(out->dpop_nonce);
            if (copy) {
                free(auth_client->dpop_nonce);
                auth_client->dpop_nonce = copy;
            }
        }

        if (status == WF_OK) {
            break;
        }

        /* DPoP nonce rotation: re-issue with the server-provided nonce, but
         * only when it differs from the one just used. A resource server
         * sends its nonce on every response, so an unchanged nonce on a 401
         * means the token itself was rejected. */
        if (status == WF_ERR_HTTP && out->status == 401 && out->dpop_nonce &&
            (!dpop_nonce || strcmp(dpop_nonce, out->dpop_nonce) != 0)) {
            free(dpop_nonce);
            dpop_nonce = out->dpop_nonce;
            out->dpop_nonce = NULL;
            wf_response_free(out);
            continue;
        }

        /* The proof was dated by a clock that has just been corrected: sign
         * again before blaming the token. */
        if (status == WF_ERR_HTTP && out->status == 401 && !clock_retried &&
            wf_oauth_clock_offset() != offset) {
            clock_retried = 1;
            wf_response_free(out);
            continue;
        }

        /* Expired/revoked token: refresh once and retry with the new token. */
        if (status == WF_ERR_HTTP && out->status == 401 && !refreshed) {
            wf_status refresh = auth_client_refresh(auth_client);
            if (refresh != WF_OK) {
                /* WF_ERR_AUTH means the session is over and the user has to
                 * sign in again, and keeps the 401. Anything else (the
                 * network, the token server, a failed store) says nothing
                 * about the session: return it without the 401, which would
                 * read as refused credentials. */
                status = refresh;
                if (status != WF_ERR_AUTH) wf_response_free(out);
                break;
            }
            wf_response_free(out);
            refreshed = 1;
            free(authorization);
            authorization = auth_client_build_authorization(
                auth_client->session->access_token);
            continue;
        }

        break;
    }

    free(target);
    free(dpop_nonce);
    free(authorization);

    return status;
}
