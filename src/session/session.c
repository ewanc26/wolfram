/**
 * session.c — PDS session management implementation.
 *
 * Wraps com.atproto.server.{createSession,refreshSession,getSession,
 * deleteSession} over the XRPC transport. Manages auth tokens on the
 * underlying client — swapping to refreshJwt for refresh/delete calls,
 * then restoring the accessJwt.
 *
 * JSON parsing uses cJSON. All string fields in wf_session_data are
 * heap-owned and freed by wf_session_free.
 */

#include "wolfram/session.h"
#include "wolfram/util.h"
#include "wolfram/xrpc.h"
#include "wolfram/identity.h"

#include <cJSON.h>
#include <stdlib.h>
#include <string.h>

/* ── helpers ──────────────────────────────────────────────── */

static void wf_session_data_free(wf_session_data *data) {
    if (!data) return;
    free(data->access_jwt);
    free(data->refresh_jwt);
    free(data->handle);
    free(data->did);
    free(data->email);
    free(data->status);
    free(data->pds_url);
    memset(data, 0, sizeof(*data));
    data->email_confirmed = -1;
    data->email_auth_factor = -1;
    data->active = -1;
}

static void wf_session_data_init(wf_session_data *data) {
    memset(data, 0, sizeof(*data));
    data->email_confirmed = -1;
    data->email_auth_factor = -1;
    data->active = -1;
}

static wf_status wf_session_data_copy(wf_session_data *dst,
                                      const wf_session_data *src) {
    if (!dst || !src || !src->access_jwt || !src->refresh_jwt || !src->handle ||
        !src->did) {
        return WF_ERR_INVALID_ARG;
    }

    wf_session_data_init(dst);
    dst->access_jwt = wf_str_dup(src->access_jwt);
    dst->refresh_jwt = wf_str_dup(src->refresh_jwt);
    dst->handle = wf_str_dup(src->handle);
    dst->did = wf_str_dup(src->did);
    dst->email = wf_str_dup(src->email);
    dst->status = wf_str_dup(src->status);
    dst->pds_url = wf_str_dup(src->pds_url);
    dst->email_confirmed = src->email_confirmed;
    dst->email_auth_factor = src->email_auth_factor;
    dst->active = src->active;

    if (!dst->access_jwt || !dst->refresh_jwt || !dst->handle || !dst->did ||
        (src->email && !dst->email) || (src->status && !dst->status) ||
        (src->pds_url && !dst->pds_url)) {
        wf_session_data_free(dst);
        return WF_ERR_ALLOC;
    }
    return WF_OK;
}

/**
 * Parse a session JSON response (from createSession or refreshSession)
 * into wf_session_data. Required fields: accessJwt, refreshJwt, handle, did.
 */
static wf_status wf_session_data_parse(wf_session_data *data, const char *json,
                                       size_t json_len) {
    cJSON *root = cJSON_ParseWithLength(json, json_len);
    if (!root) return WF_ERR_PARSE;

    wf_status status = WF_OK;

    cJSON *access = cJSON_GetObjectItemCaseSensitive(root, "accessJwt");
    cJSON *refresh = cJSON_GetObjectItemCaseSensitive(root, "refreshJwt");
    cJSON *handle = cJSON_GetObjectItemCaseSensitive(root, "handle");
    cJSON *did = cJSON_GetObjectItemCaseSensitive(root, "did");

    if (!cJSON_IsString(access) || !cJSON_IsString(refresh) ||
        !cJSON_IsString(handle) || !cJSON_IsString(did)) {
        status = WF_ERR_PARSE;
        goto done;
    }

    data->access_jwt = wf_str_dup(access->valuestring);
    data->refresh_jwt = wf_str_dup(refresh->valuestring);
    data->handle = wf_str_dup(handle->valuestring);
    data->did = wf_str_dup(did->valuestring);

    if (!data->access_jwt || !data->refresh_jwt || !data->handle ||
        !data->did) {
        status = WF_ERR_ALLOC;
        goto done;
    }

    /* Optional fields */
    cJSON *email = cJSON_GetObjectItemCaseSensitive(root, "email");
    if (cJSON_IsString(email)) {
        data->email = wf_str_dup(email->valuestring);
    }

    cJSON *email_confirmed =
        cJSON_GetObjectItemCaseSensitive(root, "emailConfirmed");
    if (cJSON_IsBool(email_confirmed)) {
        data->email_confirmed = cJSON_IsTrue(email_confirmed) ? 1 : 0;
    }

    cJSON *email_auth =
        cJSON_GetObjectItemCaseSensitive(root, "emailAuthFactor");
    if (cJSON_IsBool(email_auth)) {
        data->email_auth_factor = cJSON_IsTrue(email_auth) ? 1 : 0;
    }

    cJSON *active = cJSON_GetObjectItemCaseSensitive(root, "active");
    if (cJSON_IsBool(active)) {
        data->active = cJSON_IsTrue(active) ? 1 : 0;
    }

    cJSON *status_obj = cJSON_GetObjectItemCaseSensitive(root, "status");
    if (cJSON_IsString(status_obj)) {
        data->status = wf_str_dup(status_obj->valuestring);
    }

    if ((cJSON_IsString(email) && !data->email) ||
        (cJSON_IsString(status_obj) && !data->status)) {
        status = WF_ERR_ALLOC;
        goto done;
    }

    /* Discover the account's PDS from the embedded DID document, if present.
     * The endpoint is the didDoc service entry with id "#atproto_pds". A
     * missing or unparseable didDoc is non-fatal — we simply keep whatever
     * service URL the session was created against (backward compatible). */
    cJSON *did_doc = cJSON_GetObjectItemCaseSensitive(root, "didDoc");
    if (cJSON_IsObject(did_doc)) {
        char *did_doc_json = cJSON_PrintUnformatted(did_doc);
        if (did_doc_json) {
            wf_did_document doc = {0};
            if (wf_did_document_parse(did_doc_json, strlen(did_doc_json),
                                      &doc) == WF_OK &&
                doc.pds_endpoint) {
                free(data->pds_url);
                data->pds_url = wf_str_dup(doc.pds_endpoint);
                if (!data->pds_url) status = WF_ERR_ALLOC;
            }
            wf_did_document_free(&doc);
            free(did_doc_json);
        }
    }

done:
    cJSON_Delete(root);
    return status;
}

/**
 * Update session data from a getSession response (which lacks
 * accessJwt/refreshJwt). Only updates fields present in the response.
 */
static wf_status wf_session_data_update_from_get(wf_session_data *data,
                                                 const char *json,
                                                 size_t json_len) {
    cJSON *root = cJSON_ParseWithLength(json, json_len);
    if (!root) return WF_ERR_PARSE;

    cJSON *handle = cJSON_GetObjectItemCaseSensitive(root, "handle");
    cJSON *did = cJSON_GetObjectItemCaseSensitive(root, "did");

    if (!cJSON_IsString(handle) || !cJSON_IsString(did) ||
        strcmp(did->valuestring, data->did) != 0) {
        cJSON_Delete(root);
        return WF_ERR_PARSE;
    }

    char *new_handle = wf_str_dup(handle->valuestring);
    char *new_email = NULL;
    char *new_status = NULL;
    if (!new_handle) {
        cJSON_Delete(root);
        return WF_ERR_ALLOC;
    }

    cJSON *email = cJSON_GetObjectItemCaseSensitive(root, "email");
    if (cJSON_IsString(email)) {
        new_email = wf_str_dup(email->valuestring);
    }

    cJSON *email_confirmed =
        cJSON_GetObjectItemCaseSensitive(root, "emailConfirmed");
    if (cJSON_IsBool(email_confirmed)) {
        data->email_confirmed = cJSON_IsTrue(email_confirmed) ? 1 : 0;
    }

    cJSON *email_auth =
        cJSON_GetObjectItemCaseSensitive(root, "emailAuthFactor");
    if (cJSON_IsBool(email_auth)) {
        data->email_auth_factor = cJSON_IsTrue(email_auth) ? 1 : 0;
    }

    cJSON *active = cJSON_GetObjectItemCaseSensitive(root, "active");
    if (cJSON_IsBool(active)) {
        data->active = cJSON_IsTrue(active) ? 1 : 0;
    }

    cJSON *status_obj = cJSON_GetObjectItemCaseSensitive(root, "status");
    if (cJSON_IsString(status_obj)) {
        new_status = wf_str_dup(status_obj->valuestring);
    }

    if ((cJSON_IsString(email) && !new_email) ||
        (cJSON_IsString(status_obj) && !new_status)) {
        free(new_handle);
        free(new_email);
        free(new_status);
        cJSON_Delete(root);
        return WF_ERR_ALLOC;
    }

    free(data->handle);
    data->handle = new_handle;
    if (cJSON_IsString(email)) {
        free(data->email);
        data->email = new_email;
    }
    if (cJSON_IsString(status_obj)) {
        free(data->status);
        data->status = new_status;
    }

    cJSON_Delete(root);
    return WF_OK;
}

/* ── public API ───────────────────────────────────────────── */

/* Re-point the session's XRPC client at the PDS discovered from the didDoc so
 * that subsequent calls go to the account's real PDS rather than the login
 * host. A no-op when no PDS was discovered. */
static void wf_session_apply_pds(wf_session *session) {
    if (!session || !session->data.pds_url || !session->data.pds_url[0]) {
        return;
    }
    /* Best effort: on failure the client keeps its previous base URL. */
    wf_xrpc_client_set_base_url(session->client, session->data.pds_url);
}

/* Keep the HTTP status and XRPC error name of a login or refresh response, so
 * the caller can tell a 5xx from a refusal (wf_session_last_http_status). Both
 * are reset first: a call that got no response leaves them 0 and NULL. */
static void wf_session_record_response(wf_session *session,
                                       const wf_response *res) {
    char *err = NULL;
    free(session->last_xrpc_error);
    session->last_xrpc_error = NULL;
    session->last_http_status = res ? res->status : 0;
    if (res && wf_xrpc_error(res, &err, NULL) == WF_OK) {
        session->last_xrpc_error = err;
    } else {
        free(err);
    }
}

/* The XRPC error names that mean the credentials were refused (the same set
 * failure.c treats as bad credentials). AuthFactorTokenRequired is the 2FA
 * prompt at login. */
static int wf_session_is_credential_error(const char *name) {
    if (!name) return 0;
    return strcmp(name, "AuthenticationRequired") == 0 ||
           strcmp(name, "AuthFactorTokenRequired") == 0 ||
           strcmp(name, "AuthMissing") == 0 ||
           strcmp(name, "ExpiredToken") == 0 ||
           strcmp(name, "InvalidToken") == 0;
}

/* Turn an HTTP refusal into the wf_status the caller acts on. Only the
 * transport's WF_ERR_HTTP is mapped; everything else passes through. A 5xx
 * and any other non-2xx stay WF_ERR_HTTP, and the status is kept in
 * wf_session_last_http_status. Call after wf_session_record_response. */
static wf_status wf_session_map_status(wf_status status,
                                       const wf_session *session) {
    if (status != WF_ERR_HTTP) return status;
    if (session->last_http_status == 429) return WF_ERR_RATE_LIMIT;
    if (session->last_http_status == 401) return WF_ERR_AUTH;
    if ((session->last_http_status == 400 ||
         session->last_http_status == 403) &&
        wf_session_is_credential_error(session->last_xrpc_error)) {
        return WF_ERR_AUTH;
    }
    return status;
}

wf_session *wf_session_new(const char *service_base_url) {
    wf_session *session = calloc(1, sizeof(*session));
    if (!session) return NULL;

    session->client = wf_xrpc_client_new(service_base_url);
    if (!session->client) {
        free(session);
        return NULL;
    }

    wf_session_data_init(&session->data);
    session->has_session = 0;
    return session;
}

void wf_session_free(wf_session *session) {
    if (!session) return;
    wf_session_data_free(&session->data);
    free(session->last_xrpc_error);
    wf_xrpc_client_free(session->client);
    free(session);
}

wf_status wf_session_login(wf_session *session, const char *identifier,
                           const char *password) {
    return wf_session_login_with_opts(session, identifier, password, NULL);
}

wf_status wf_session_login_with_opts(wf_session *session,
                                     const char *identifier,
                                     const char *password,
                                     const wf_session_login_opts *opts) {
    if (!session || !identifier || !password) {
        return WF_ERR_INVALID_ARG;
    }
    session->last_http_status = 0;
    free(session->last_xrpc_error);
    session->last_xrpc_error = NULL;

    /* `identifier` may be the session's own handle or DID: copy it first. */
    cJSON *name = cJSON_CreateString(identifier);
    if (!name) return WF_ERR_ALLOC;

    /* Clear any existing session */
    wf_session_data_free(&session->data);
    wf_session_data_init(&session->data);
    wf_xrpc_client_set_auth(session->client, NULL);
    session->has_session = 0;

    /* Build JSON body: {"identifier":"...","password":"...",
     * ["authFactorToken":"...", "allowTakendown":true]} */
    cJSON *body = cJSON_CreateObject();
    if (!body || !cJSON_AddItemToObject(body, "identifier", name)) {
        cJSON_Delete(name);
        cJSON_Delete(body);
        return WF_ERR_ALLOC;
    }

    if (!cJSON_AddStringToObject(body, "password", password)) {
        cJSON_Delete(body);
        return WF_ERR_ALLOC;
    }

    if (opts && opts->auth_factor_token && opts->auth_factor_token[0]) {
        if (!cJSON_AddStringToObject(body, "authFactorToken",
                                     opts->auth_factor_token)) {
            cJSON_Delete(body);
            return WF_ERR_ALLOC;
        }
    }
    if (opts && opts->allow_takendown) {
        if (!cJSON_AddBoolToObject(body, "allowTakendown", 1)) {
            cJSON_Delete(body);
            return WF_ERR_ALLOC;
        }
    }

    char *json_str = cJSON_PrintUnformatted(body);
    cJSON_Delete(body);
    if (!json_str) return WF_ERR_ALLOC;

    wf_response res = {0};
    wf_status status = wf_xrpc_procedure(
        session->client, "com.atproto.server.createSession", json_str, &res);
    free(json_str);

    wf_session_record_response(session, &res);
    if (status != WF_OK) {
        /* createSession is unauthenticated, so the transport reports a
         * rejected login as a plain HTTP error. Map it to the outcome the
         * caller acts on (see wf_session_map_status). */
        status = wf_session_map_status(status, session);
        wf_response_free(&res);
        return status;
    }

    status = wf_session_data_parse(&session->data, res.body, res.body_len);
    wf_response_free(&res);

    if (status != WF_OK) {
        wf_session_data_free(&session->data);
        wf_session_data_init(&session->data);
        return status;
    }

    /* Set the access JWT as the auth token on the client */
    wf_xrpc_client_set_auth(session->client, session->data.access_jwt);
    session->has_session = 1;

    /* Route subsequent calls at the account's discovered PDS. */
    wf_session_apply_pds(session);

    return WF_OK;
}

/* Install a deep copy of persisted credentials and route at their PDS. Shared
 * by wf_session_resume and wf_session_restore. */
static wf_status wf_session_install(wf_session *session,
                                    const wf_session_data *data) {
    session->last_http_status = 0;
    free(session->last_xrpc_error);
    session->last_xrpc_error = NULL;

    wf_session_data copy;
    wf_status status = wf_session_data_copy(&copy, data);
    if (status != WF_OK) return status;

    wf_session_data_free(&session->data);
    session->data = copy;
    session->has_session = 1;
    wf_xrpc_client_set_auth(session->client, session->data.access_jwt);

    /* If the persisted data already carries a PDS endpoint, route at it before
     * validating the credentials. */
    wf_session_apply_pds(session);
    return WF_OK;
}

wf_status wf_session_resume(wf_session *session, const wf_session_data *data) {
    if (!session || !data) return WF_ERR_INVALID_ARG;
    wf_status status = wf_session_install(session, data);
    if (status != WF_OK) return status;

    /* Match the reference client's semantics: install first, then validate
     * persisted credentials by forcing a token refresh. */
    return wf_session_refresh(session);
}

wf_status wf_session_restore(wf_session *session, const wf_session_data *data) {
    if (!session || !data) return WF_ERR_INVALID_ARG;
    wf_status status = wf_session_install(session, data);
    if (status != WF_OK) return status;

    /* Check the access JWT with getSession. A refresh rotates the refresh JWT,
     * which invalidates the copy another process holds, so refresh only when
     * the server refuses the access JWT (it has expired or was revoked). */
    wf_response res = {0};
    status = wf_xrpc_query(session->client, "com.atproto.server.getSession",
                           NULL, &res);
    wf_session_record_response(session, &res);
    if (status == WF_OK) {
        status = wf_session_data_update_from_get(&session->data, res.body,
                                                 res.body_len);
    }
    wf_response_free(&res);
    if (status == WF_OK) return WF_OK;

    status = wf_session_map_status(status, session);
    if (status == WF_ERR_AUTH) return wf_session_refresh(session);

    /* A transient failure keeps the session installed, so the caller can retry.
     */
    return status;
}

wf_status wf_session_refresh(wf_session *session) {
    if (!session || !session->has_session) {
        return WF_ERR_INVALID_ARG;
    }

    /* Swap to refresh JWT for this call */
    wf_xrpc_client_set_auth(session->client, session->data.refresh_jwt);

    wf_response res = {0};
    wf_status status = wf_xrpc_procedure(
        session->client, "com.atproto.server.refreshSession", NULL, &res);
    wf_session_record_response(session, &res);

    if (status != WF_OK) {
        status = wf_session_map_status(status, session);
        /* WF_ERR_AUTH means the credentials are refused for good: the
         * transport's own check (401, ExpiredToken, InvalidToken) or the
         * mapping above. Anything else keeps the session. */
        if (status == WF_ERR_AUTH) {
            /* Credentials are no longer valid: drop the session entirely, as
             * the reference client does on ExpiredToken/InvalidToken. */
            wf_session_data_free(&session->data);
            wf_session_data_init(&session->data);
            wf_xrpc_client_set_auth(session->client, NULL);
            session->has_session = 0;
        } else {
            /* Transient/network error: keep the session and restore the
             * access JWT so later calls can retry. */
            wf_xrpc_client_set_auth(session->client, session->data.access_jwt);
        }
        wf_response_free(&res);
        return status;
    }

    /* Parse the new tokens */
    wf_session_data new_data;
    wf_session_data_init(&new_data);

    status = wf_session_data_parse(&new_data, res.body, res.body_len);
    wf_response_free(&res);

    if (status != WF_OK) {
        /* Refresh failed — keep old session data, restore access JWT */
        wf_session_data_free(&new_data);
        wf_xrpc_client_set_auth(session->client, session->data.access_jwt);
        return status;
    }

    /* Verify the DID didn't change (security check from the reference) */
    if (strcmp(new_data.did, session->data.did) != 0) {
        wf_session_data_free(&new_data);
        wf_xrpc_client_set_auth(session->client, session->data.access_jwt);
        return WF_ERR_PARSE;
    }

    /* Preserve fields that refreshSession might not return */
    if (!new_data.email && session->data.email) {
        new_data.email = wf_str_dup(session->data.email);
    }
    if (!new_data.pds_url && session->data.pds_url) {
        new_data.pds_url = wf_str_dup(session->data.pds_url);
    }
    if (new_data.email_confirmed == -1) {
        new_data.email_confirmed = session->data.email_confirmed;
    }
    if (new_data.email_auth_factor == -1) {
        new_data.email_auth_factor = session->data.email_auth_factor;
    }
    if (new_data.active == -1) {
        new_data.active = session->data.active;
    }

    /* Swap in the new data */
    wf_session_data_free(&session->data);
    session->data = new_data;

    /* Set the new access JWT on the client */
    wf_xrpc_client_set_auth(session->client, session->data.access_jwt);

    /* Keep routing at the account's PDS (may have been refreshed above). */
    wf_session_apply_pds(session);

    return WF_OK;
}

wf_status wf_session_get(wf_session *session) {
    if (!session || !session->has_session) {
        return WF_ERR_INVALID_ARG;
    }

    wf_response res = {0};
    wf_status status = wf_xrpc_query(
        session->client, "com.atproto.server.getSession", NULL, &res);

    if (status != WF_OK) {
        wf_response_free(&res);
        return status;
    }

    status =
        wf_session_data_update_from_get(&session->data, res.body, res.body_len);
    wf_response_free(&res);

    return status;
}

wf_status wf_session_delete(wf_session *session) {
    if (!session || !session->has_session) {
        return WF_ERR_INVALID_ARG;
    }

    /* Swap to refresh JWT for this call */
    wf_xrpc_client_set_auth(session->client, session->data.refresh_jwt);

    wf_response res = {0};
    wf_status status = wf_xrpc_procedure(
        session->client, "com.atproto.server.deleteSession", NULL, &res);

    wf_response_free(&res);

    /* Clear session regardless of server response */
    wf_session_data_free(&session->data);
    wf_session_data_init(&session->data);
    wf_xrpc_client_set_auth(session->client, NULL);
    session->has_session = 0;

    return status;
}

int wf_session_has_session(const wf_session *session) {
    return session ? session->has_session : 0;
}

long wf_session_last_http_status(const wf_session *session) {
    return session ? session->last_http_status : 0;
}

const char *wf_session_last_xrpc_error(const wf_session *session) {
    return session ? session->last_xrpc_error : NULL;
}

wf_status wf_session_data_to_json(const wf_session_data *data,
                                  char **out_json) {
    if (!data || !out_json || !data->access_jwt || !data->refresh_jwt ||
        !data->handle || !data->did) {
        return WF_ERR_INVALID_ARG;
    }
    *out_json = NULL;

    cJSON *root = cJSON_CreateObject();
    if (!root) return WF_ERR_ALLOC;
    if (!cJSON_AddStringToObject(root, "accessJwt", data->access_jwt) ||
        !cJSON_AddStringToObject(root, "refreshJwt", data->refresh_jwt) ||
        !cJSON_AddStringToObject(root, "handle", data->handle) ||
        !cJSON_AddStringToObject(root, "did", data->did) ||
        (data->pds_url &&
         !cJSON_AddStringToObject(root, "pdsUrl", data->pds_url))) {
        cJSON_Delete(root);
        return WF_ERR_ALLOC;
    }
    char *json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!json) return WF_ERR_ALLOC;
    *out_json = json;
    return WF_OK;
}

wf_status wf_session_data_from_json(const char *json, size_t json_len,
                                    wf_session_data *out) {
    if (!json || !out) return WF_ERR_INVALID_ARG;
    wf_session_data_init(out);

    cJSON *root = cJSON_ParseWithLength(json, json_len);
    if (!root) return WF_ERR_PARSE;

    cJSON *access = cJSON_GetObjectItemCaseSensitive(root, "accessJwt");
    cJSON *refresh = cJSON_GetObjectItemCaseSensitive(root, "refreshJwt");
    cJSON *handle = cJSON_GetObjectItemCaseSensitive(root, "handle");
    cJSON *did = cJSON_GetObjectItemCaseSensitive(root, "did");
    cJSON *pds = cJSON_GetObjectItemCaseSensitive(root, "pdsUrl");

    wf_status status = WF_OK;
    if (!cJSON_IsString(access) || !cJSON_IsString(refresh) ||
        !cJSON_IsString(handle) || !cJSON_IsString(did) ||
        (pds && !cJSON_IsString(pds))) {
        status = WF_ERR_PARSE;
    } else {
        out->access_jwt = wf_str_dup(access->valuestring);
        out->refresh_jwt = wf_str_dup(refresh->valuestring);
        out->handle = wf_str_dup(handle->valuestring);
        out->did = wf_str_dup(did->valuestring);
        if (pds) out->pds_url = wf_str_dup(pds->valuestring);
        if (!out->access_jwt || !out->refresh_jwt || !out->handle ||
            !out->did || (pds && !out->pds_url)) {
            status = WF_ERR_ALLOC;
        }
    }
    cJSON_Delete(root);
    if (status != WF_OK) {
        wf_session_data_free(out);
        wf_session_data_init(out);
    }
    return status;
}
