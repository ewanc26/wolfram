#include "internal.h"
#include "../../transport/percent.h"
#include "wolfram/log.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void wf_oauth_par_response_free(wf_oauth_par_response *r) {
    if (!r) return;
    free(r->request_uri);
    memset(r, 0, sizeof(*r));
}

void wf_oauth_token_response_free(wf_oauth_token_response *r) {
    if (!r) return;
    free(r->access_token);
    free(r->token_type);
    free(r->sub);
    free(r->scope);
    free(r->refresh_token);
    memset(r, 0, sizeof(*r));
}

wf_status wf_oauth_par_response_parse(const char *json, size_t len,
                                      wf_oauth_par_response *out) {
    cJSON *root;
    wf_status s;
    if (!json || !len || !out) return WF_ERR_INVALID_ARG;
    memset(out, 0, sizeof(*out));
    root = cJSON_ParseWithLength(json, len);
    if (!root || !cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return WF_ERR_PARSE;
    }
    s = wf_oauth_json_string(root, "request_uri", 1, &out->request_uri);
    if (s == WF_OK)
        s = wf_oauth_positive_integer(root, "expires_in", 1, &out->expires_in,
                                      NULL);
    cJSON_Delete(root);
    if (s != WF_OK) wf_oauth_par_response_free(out);
    return s;
}

wf_status wf_oauth_token_response_parse(const char *json, size_t len,
                                        wf_oauth_token_response *out) {
    cJSON *root;
    wf_status s;
    if (!json || !len || !out) return WF_ERR_INVALID_ARG;
    memset(out, 0, sizeof(*out));
    root = cJSON_ParseWithLength(json, len);
    if (!root || !cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return WF_ERR_PARSE;
    }
    s = wf_oauth_json_string(root, "access_token", 1, &out->access_token);
    if (s == WF_OK)
        s = wf_oauth_json_string(root, "token_type", 1, &out->token_type);
    if (s == WF_OK) s = wf_oauth_json_string(root, "sub", 1, &out->sub);
    if (s == WF_OK) s = wf_oauth_json_string(root, "scope", 1, &out->scope);
    if (s == WF_OK)
        s = wf_oauth_json_string(root, "refresh_token", 0, &out->refresh_token);
    if (s == WF_OK)
        s = wf_oauth_positive_integer(root, "expires_in", 0, &out->expires_in,
                                      &out->expires_in_present);
    cJSON_Delete(root);
    if (s == WF_OK && strcmp(out->token_type, "DPoP") != 0) s = WF_ERR_PARSE;
    if (s == WF_OK && strncmp(out->sub, "did:", 4) != 0) s = WF_ERR_PARSE;
    if (s == WF_OK && !wf_oauth_scope_has(out->scope, "atproto"))
        s = WF_ERR_PARSE;
    if (s != WF_OK) wf_oauth_token_response_free(out);
    return s;
}

wf_status wf_oauth_token_response_validate_subject(
    const wf_oauth_token_response *response, const char *expected_sub) {
    if (!response || !response->sub || !expected_sub ||
        strncmp(expected_sub, "did:", 4) != 0)
        return WF_ERR_INVALID_ARG;
    return strcmp(response->sub, expected_sub) == 0 ? WF_OK : WF_ERR_PARSE;
}

static wf_status wf_oauth_form_encode(const wf_xrpc_param *params, size_t count,
                                      char **out) {
    size_t i, len = 1, off = 0;
    char **values;
    values = calloc(count * 2, sizeof(*values));
    if (!values) return WF_ERR_ALLOC;
    for (i = 0; i < count; i++) {
        values[i * 2] = wf_percent_encode(params[i].name);
        values[i * 2 + 1] = wf_percent_encode(params[i].value);
        if (!values[i * 2] || !values[i * 2 + 1]) break;
        len += strlen(values[i * 2]) + strlen(values[i * 2 + 1]) + 2;
    }
    *out = i == count ? malloc(len) : NULL;
    if (*out)
        for (i = 0; i < count; i++)
            off +=
                (size_t)snprintf(*out + off, len - off, "%s%s=%s", i ? "&" : "",
                                 values[i * 2], values[i * 2 + 1]);
    for (i = 0; i < count * 2; i++) free(values[i]);
    free(values);
    return *out ? WF_OK : WF_ERR_ALLOC;
}

static int wf_oauth_error_is(const wf_response *r, const char *code) {
    cJSON *root;
    const cJSON *error;
    int yes = 0;
    if (!r->body) return 0;
    root = cJSON_ParseWithLength(r->body, r->body_len);
    error = root ? cJSON_GetObjectItemCaseSensitive(root, "error") : NULL;
    yes = cJSON_IsString(error) && strcmp(error->valuestring, code) == 0;
    cJSON_Delete(root);
    return yes;
}

static int wf_oauth_jwks_has_signing_key(const char *jwks_json,
                                         const char *key_id) {
    cJSON *root = NULL;
    const cJSON *keys, *key, *item, *op;
    int found = 0;
    if (!jwks_json || !key_id) return 0;
    root = cJSON_Parse(jwks_json);
    keys = root ? cJSON_GetObjectItemCaseSensitive(root, "keys") : NULL;
    if (!cJSON_IsObject(root) || !cJSON_IsArray(keys)) goto done;
    cJSON_ArrayForEach(key, keys) {
        int can_sign = 1;
        item = cJSON_GetObjectItemCaseSensitive(key, "kid");
        if (!cJSON_IsString(item) || strcmp(item->valuestring, key_id) != 0)
            continue;
        item = cJSON_GetObjectItemCaseSensitive(key, "kty");
        if (!cJSON_IsString(item) || strcmp(item->valuestring, "EC") != 0)
            continue;
        item = cJSON_GetObjectItemCaseSensitive(key, "crv");
        if (!cJSON_IsString(item) || strcmp(item->valuestring, "P-256") != 0)
            continue;
        item = cJSON_GetObjectItemCaseSensitive(key, "alg");
        if (item &&
            (!cJSON_IsString(item) || strcmp(item->valuestring, "ES256") != 0))
            continue;
        item = cJSON_GetObjectItemCaseSensitive(key, "use");
        if (item &&
            (!cJSON_IsString(item) || strcmp(item->valuestring, "sig") != 0))
            continue;
        item = cJSON_GetObjectItemCaseSensitive(key, "revoked");
        if (item && (!cJSON_IsBool(item) || cJSON_IsTrue(item))) continue;
        item = cJSON_GetObjectItemCaseSensitive(key, "key_ops");
        if (item) {
            can_sign = 0;
            if (!cJSON_IsArray(item)) continue;
            cJSON_ArrayForEach(op, item) {
                if (cJSON_IsString(op) &&
                    strcmp(op->valuestring, "sign") == 0) {
                    can_sign = 1;
                    break;
                }
            }
        }
        if (can_sign) {
            found = 1;
            break;
        }
    }
done:
    cJSON_Delete(root);
    return found;
}

wf_status wf_oauth_client_auth_validate(const wf_oauth_server_metadata *server,
                                        const wf_oauth_client_metadata *client,
                                        const wf_oauth_client_auth *auth) {
    const char *method;
    if (!server || !server->issuer || !client || !auth || !auth->client_id ||
        !client->client_id || strcmp(auth->client_id, client->client_id) != 0 ||
        !client->token_endpoint_auth_method)
        return WF_ERR_INVALID_ARG;
    method = auth->signing_key ? "private_key_jwt" : "none";
    if (strcmp(client->token_endpoint_auth_method, method) != 0 ||
        !wf_oauth_string_list_has(
            &server->token_endpoint_auth_methods_supported, method))
        return WF_ERR_PARSE;
    if (!auth->signing_key) {
        return (!auth->key_id && !auth->authorization_server_issuer &&
                !client->token_endpoint_auth_signing_alg)
                   ? WF_OK
                   : WF_ERR_PARSE;
    }
    if (!auth->key_id || !*auth->key_id || !auth->authorization_server_issuer ||
        strcmp(auth->authorization_server_issuer, server->issuer) != 0 ||
        !client->token_endpoint_auth_signing_alg ||
        strcmp(client->token_endpoint_auth_signing_alg, "ES256") != 0 ||
        !wf_oauth_string_list_has(
            &server->token_endpoint_auth_signing_alg_values_supported,
            "ES256") ||
        (!client->jwks_json && !client->jwks_uri) ||
        (client->jwks_json &&
         !wf_oauth_jwks_has_signing_key(client->jwks_json, auth->key_id)))
        return WF_ERR_PARSE;
    return WF_OK;
}

static wf_status wf_oauth_add_client_auth(wf_xrpc_param *params, size_t *count,
                                          const wf_oauth_client_auth *auth,
                                          char **assertion_out) {
    wf_oauth_client_assertion_options options;
    wf_status status;
    if (!params || !count || !auth || !auth->client_id || !*auth->client_id ||
        !assertion_out)
        return WF_ERR_INVALID_ARG;
    *assertion_out = NULL;
    params[(*count)++] = (wf_xrpc_param){"client_id", auth->client_id};
    if (!auth->signing_key) {
        return (!auth->authorization_server_issuer && !auth->key_id)
                   ? WF_OK
                   : WF_ERR_INVALID_ARG;
    }
    options = (wf_oauth_client_assertion_options){
        auth->client_id, auth->authorization_server_issuer, auth->key_id, NULL,
        0};
    status = wf_oauth_client_assertion_create(auth->signing_key, &options,
                                              assertion_out);
    if (status != WF_OK) return status;
    params[(*count)++] = (wf_xrpc_param){"client_assertion_type",
                                         WF_OAUTH_CLIENT_ASSERTION_TYPE};
    params[(*count)++] = (wf_xrpc_param){"client_assertion", *assertion_out};
    return WF_OK;
}

/* A request is sent again at most once for a server-chosen nonce and once for
 * a proof the server refused while this clock was wrong. Both are refusals
 * made before the grant is looked at, so no code or token has been spent.
 * `params` needs room for three client authentication parameters. */
static wf_status wf_oauth_post(wf_xrpc_client *transport, const char *endpoint,
                               const wf_oauth_dpop_key *key,
                               const wf_oauth_client_auth *auth,
                               wf_xrpc_param *params, size_t count,
                               wf_response *out) {
    char *proof = NULL, *nonce = NULL, *assertion = NULL, *form = NULL;
    wf_http_header header;
    wf_status s = WF_ERR_HTTP;
    int nonce_retried = 0, clock_retried = 0;
    for (;;) {
        long offset = wf_oauth_clock_offset();
        wf_oauth_dpop_proof_options opts = {"POST", endpoint, nonce,
                                            NULL,   NULL,     0};
        size_t n = count;
        /* Built each time: a client assertion is dated and single use. */
        free(assertion);
        free(form);
        assertion = form = NULL;
        s = wf_oauth_add_client_auth(params, &n, auth, &assertion);
        if (s == WF_OK) s = wf_oauth_form_encode(params, n, &form);
        if (s != WF_OK) break;
        s = wf_oauth_dpop_proof_create(key, &opts, &proof);
        if (s != WF_OK) break;
        header.name = "DPoP";
        header.value = proof;
        s = wf_http_post(transport, endpoint,
                         "application/x-www-form-urlencoded", form, &header, 1,
                         out);
        free(proof);
        proof = NULL;
        wf_oauth_clock_observe(out->server_date);
        if (s != WF_ERR_HTTP) break;
        if (!nonce_retried && out->dpop_nonce &&
            wf_oauth_error_is(out, "use_dpop_nonce")) {
            nonce_retried = 1;
        } else if (!clock_retried && wf_oauth_clock_offset() != offset &&
                   (wf_oauth_error_is(out, "invalid_dpop_proof") ||
                    (auth->signing_key &&
                     wf_oauth_error_is(out, "invalid_client")))) {
            clock_retried = 1;
        } else {
            break;
        }
        if (out->dpop_nonce) {
            free(nonce);
            nonce = wf_oauth_strdup(out->dpop_nonce);
            if (!nonce) {
                s = WF_ERR_ALLOC;
                break;
            }
        }
        wf_response_free(out);
    }
    free(nonce);
    free(assertion);
    free(form);
    return s;
}

wf_status wf_oauth_par(wf_xrpc_client *t, const char *endpoint,
                       const wf_oauth_dpop_key *key,
                       const wf_oauth_par_request *r,
                       wf_oauth_par_response *out) {
    wf_oauth_client_auth auth;
    if (!r) return WF_ERR_INVALID_ARG;
    auth = (wf_oauth_client_auth){r->client_id, NULL, NULL, NULL};
    return wf_oauth_par_with_auth(t, endpoint, key, &auth, r, out);
}

wf_status wf_oauth_par_with_auth(wf_xrpc_client *t, const char *endpoint,
                                 const wf_oauth_dpop_key *key,
                                 const wf_oauth_client_auth *auth,
                                 const wf_oauth_par_request *r,
                                 wf_oauth_par_response *out) {
    wf_xrpc_param p[11];
    size_t n = 0;
    wf_response res = {0};
    wf_status s;
    if (!t || !endpoint || !key || !auth || !auth->client_id || !r || !out ||
        !r->client_id || strcmp(r->client_id, auth->client_id) != 0 ||
        !r->redirect_uri || !r->scope || !r->state || !r->code_challenge)
        return WF_ERR_INVALID_ARG;
#define ADD(k, v)                                                              \
    do {                                                                       \
        p[n++] = (wf_xrpc_param){k, v};                                        \
    } while (0)
    ADD("redirect_uri", r->redirect_uri);
    ADD("scope", r->scope);
    ADD("state", r->state);
    ADD("code_challenge", r->code_challenge);
    ADD("code_challenge_method", "S256");
    ADD("response_type", "code");
    ADD("response_mode", r->response_mode ? r->response_mode : "query");
    if (r->login_hint) ADD("login_hint", r->login_hint);
    s = wf_oauth_post(t, endpoint, key, auth, p, n, &res);
    if (s == WF_OK)
        s = wf_oauth_par_response_parse(res.body, res.body_len, out);
    if (s != WF_OK)
        WF_LOG_DEBUG("oauth", "PAR failed: status %d, HTTP %ld", (int)s,
                     res.status);
    wf_response_free(&res);
    return s;
#undef ADD
}

wf_status wf_oauth_exchange_code(wf_xrpc_client *t, const char *endpoint,
                                 const wf_oauth_dpop_key *key,
                                 const char *client_id, const char *code,
                                 const char *redirect_uri, const char *verifier,
                                 wf_oauth_token_response *out) {
    wf_oauth_client_auth auth = {client_id, NULL, NULL, NULL};
    return wf_oauth_exchange_code_with_auth(t, endpoint, key, &auth, code,
                                            redirect_uri, verifier, out);
}

wf_status wf_oauth_exchange_code_with_auth(
    wf_xrpc_client *t, const char *endpoint, const wf_oauth_dpop_key *key,
    const wf_oauth_client_auth *auth, const char *code,
    const char *redirect_uri, const char *verifier,
    wf_oauth_token_response *out) {
    wf_xrpc_param p[7];
    size_t n = 0;
    wf_response res = {0};
    wf_status s;
    if (!t || !endpoint || !key || !auth || !code || !redirect_uri ||
        !verifier || !out)
        return WF_ERR_INVALID_ARG;
    p[n++] = (wf_xrpc_param){"grant_type", "authorization_code"};
    p[n++] = (wf_xrpc_param){"code", code};
    p[n++] = (wf_xrpc_param){"redirect_uri", redirect_uri};
    p[n++] = (wf_xrpc_param){"code_verifier", verifier};
    s = wf_oauth_post(t, endpoint, key, auth, p, n, &res);
    if (s == WF_OK)
        s = wf_oauth_token_response_parse(res.body, res.body_len, out);
    wf_response_free(&res);
    return s;
}

wf_status wf_oauth_refresh(wf_xrpc_client *t, const char *endpoint,
                           const wf_oauth_dpop_key *key, const char *client_id,
                           const char *refresh_token, const char *expected_sub,
                           wf_oauth_token_response *out) {
    wf_oauth_client_auth auth = {client_id, NULL, NULL, NULL};
    return wf_oauth_refresh_with_auth(t, endpoint, key, &auth, refresh_token,
                                      expected_sub, out);
}

/* The new refresh token in a 200 reply that is unusable in some other way, or
 * NULL. Nothing is taken from a reply that names another account or that is a
 * well-formed grant without the atproto scope. */
static char *wf_oauth_salvage_refresh_token(const wf_response *r,
                                            const char *expected_sub) {
    cJSON *root;
    const cJSON *token, *sub, *scope;
    char *out = NULL;
    if (!r->body) return NULL;
    root = cJSON_ParseWithLength(r->body, r->body_len);
    if (cJSON_IsObject(root)) {
        token = cJSON_GetObjectItemCaseSensitive(root, "refresh_token");
        sub = cJSON_GetObjectItemCaseSensitive(root, "sub");
        scope = cJSON_GetObjectItemCaseSensitive(root, "scope");
        if (cJSON_IsString(token) && *token->valuestring &&
            (!sub || (cJSON_IsString(sub) &&
                      strcmp(sub->valuestring, expected_sub) == 0)) &&
            (!cJSON_IsString(scope) ||
             wf_oauth_scope_has(scope->valuestring, "atproto")))
            out = wf_oauth_strdup(token->valuestring);
    }
    cJSON_Delete(root);
    return out;
}

static wf_status wf_oauth_refresh_request(
    wf_xrpc_client *t, const char *endpoint, const wf_oauth_dpop_key *key,
    const wf_oauth_client_auth *auth, const char *refresh_token,
    const char *expected_sub, wf_oauth_token_response *out, char **rotated_out);

wf_status wf_oauth_refresh_with_auth(wf_xrpc_client *t, const char *endpoint,
                                     const wf_oauth_dpop_key *key,
                                     const wf_oauth_client_auth *auth,
                                     const char *refresh_token,
                                     const char *expected_sub,
                                     wf_oauth_token_response *out) {
    return wf_oauth_refresh_request(t, endpoint, key, auth, refresh_token,
                                    expected_sub, out, NULL);
}

static wf_status
wf_oauth_refresh_request(wf_xrpc_client *t, const char *endpoint,
                         const wf_oauth_dpop_key *key,
                         const wf_oauth_client_auth *auth,
                         const char *refresh_token, const char *expected_sub,
                         wf_oauth_token_response *out, char **rotated_out) {
    wf_xrpc_param p[5];
    size_t n = 0;
    wf_response res = {0};
    wf_status s;
    if (!t || !endpoint || !key || !auth || !refresh_token || !expected_sub ||
        !out || strncmp(expected_sub, "did:", 4) != 0)
        return WF_ERR_INVALID_ARG;
    p[n++] = (wf_xrpc_param){"grant_type", "refresh_token"};
    p[n++] = (wf_xrpc_param){"refresh_token", refresh_token};
    s = wf_oauth_post(t, endpoint, key, auth, p, n, &res);
    if (s == WF_ERR_HTTP && res.status == 400) {
        char *error = NULL;
        if (wf_xrpc_error(&res, &error, NULL) == WF_OK && error &&
            strcmp(error, "invalid_grant") == 0)
            s = WF_ERR_AUTH;
        free(error);
    }
    if (s == WF_OK) {
        s = wf_oauth_token_response_parse(res.body, res.body_len, out);
        if (s == WF_OK && wf_oauth_token_response_validate_subject(
                              out, expected_sub) != WF_OK) {
            wf_oauth_token_response_free(out);
            s = WF_ERR_PARSE;
        } else if (s != WF_OK && rotated_out) {
            *rotated_out = wf_oauth_salvage_refresh_token(&res, expected_sub);
        }
    }
    wf_response_free(&res);
    return s;
}

wf_status wf_oauth_session_refresh(wf_xrpc_client *transport,
                                   const wf_oauth_server_metadata *server,
                                   const wf_oauth_client_auth *client_auth,
                                   wf_oauth_session_state *session,
                                   int64_t now) {
    wf_oauth_token_response token = {0};
    /* Read before any request: discovery, below, is what usually shows this
     * clock to be wrong, and `now` was read before that. */
    long offset = wf_oauth_clock_offset();
    char *audience = NULL, *rotated = NULL;
    int moved = 0;
    wf_status status;
    if (!transport || !server || !client_auth || !session ||
        !server->token_endpoint || !server->issuer || !client_auth->client_id ||
        !session->subject || now <= 0) {
        return WF_ERR_INVALID_ARG;
    }
    /* Metadata for some other server is the caller's mistake. It must neither
     * receive this token nor make the session look dead. */
    if (session->issuer && strcmp(session->issuer, server->issuer) != 0)
        return WF_ERR_INVALID_ARG;
    /* Refresh tokens are single use. Every check that can fail for a passing
     * reason (the network) happens before this one is spent. */
    /* A cached document could still name the server the account has left. */
    wf_did_cache_forget(session->subject);
    status = wf_oauth_verify_token_subject(transport, session->subject,
                                           server->issuer, &audience, &moved);
    /* The account is now served elsewhere: these tokens can never be
     * refreshed, so the person has to sign in again. */
    if (moved) return WF_ERR_AUTH;
    /* Only the answers above and below end a session. A 401 while looking the
     * account up is a passing failure. */
    if (status == WF_ERR_AUTH) return WF_ERR_HTTP;
    if (status != WF_OK) return status;
    status = wf_oauth_refresh_request(
        transport, server->token_endpoint, session->dpop_key, client_auth,
        session->refresh_token, session->subject, &token, &rotated);
    if (status != WF_OK) {
        /* The server has already spent the old refresh token. */
        if (rotated) {
            free(session->refresh_token);
            session->refresh_token = rotated;
        }
        free(audience);
        return status;
    }
    /* Move the strings across rather than copying them: nothing after a
     * successful exchange may fail and lose the rotated tokens. */
    free(session->access_token);
    session->access_token = token.access_token;
    token.access_token = NULL;
    if (token.refresh_token) {
        free(session->refresh_token);
        session->refresh_token = token.refresh_token;
        token.refresh_token = NULL;
    }
    free(session->scope);
    session->scope = token.scope;
    token.scope = NULL;
    free(session->audience);
    session->audience = audience;
    /* The reply may be what showed this clock to be wrong. */
    now += wf_oauth_clock_offset() - offset;
    session->expires_at =
        token.expires_in_present && now <= INT64_MAX - token.expires_in
            ? now + token.expires_in
            : 0;
    wf_oauth_token_response_free(&token);
    return WF_OK;
}

wf_status wf_oauth_revoke(wf_xrpc_client *transport, const char *endpoint,
                          const wf_oauth_dpop_key *dpop_key,
                          const wf_oauth_client_auth *auth, const char *token) {
    wf_xrpc_param params[4];
    size_t count = 0;
    wf_response response = {0};
    wf_status status;
    if (!transport || !endpoint || !dpop_key || !auth || !token || !*token)
        return WF_ERR_INVALID_ARG;
    params[count++] = (wf_xrpc_param){"token", token};
    status = wf_oauth_post(transport, endpoint, dpop_key, auth, params, count,
                           &response);
    wf_response_free(&response);
    return status;
}
