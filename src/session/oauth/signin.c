#include "internal.h"

#include "wolfram/identity.h"
#include "wolfram/oauth/signin.h"
#include "wolfram/syntax.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

void wf_oauth_signin_free(wf_oauth_signin *signin) {
    if (!signin) return;
    free(signin->handle);
    free(signin->did);
    free(signin->issuer);
    free(signin->authorization_url);
    free(signin->state);
    free(signin->state_json);
    memset(signin, 0, sizeof(*signin));
}

static char *wf_oauth_normalise_handle(const char *typed) {
    char *handle, *p;
    if (*typed == '@') typed++;
    handle = wf_oauth_strdup(typed);
    if (!handle) return NULL;
    for (p = handle; *p; p++) *p = (char)tolower((unsigned char)*p);
    return handle;
}

/* The DID document must name the handle back, or anyone who controls a domain
 * could claim to be any account. */
static wf_status wf_oauth_resolve_account(wf_xrpc_client *transport,
                                          const char *handle, const char *did,
                                          wf_did_document *document) {
    char *json = NULL;
    cJSON *root = NULL;
    const cJSON *aka, *item;
    int claimed = 0;
    wf_status status = wf_did_resolve_raw(transport, did, &json);
    if (status != WF_OK) return status;
    root = cJSON_Parse(json);
    aka = root ? cJSON_GetObjectItemCaseSensitive(root, "alsoKnownAs") : NULL;
    cJSON_ArrayForEach(item, aka) {
        if (cJSON_IsString(item) && item->valuestring &&
            strncmp(item->valuestring, "at://", 5) == 0) {
            /* The first at:// entry is the account's handle. */
            claimed = wf_oauth_ascii_equal_fold(item->valuestring + 5, handle);
            break;
        }
    }
    status = claimed ? wf_did_document_parse(json, strlen(json), document)
                     : WF_ERR_HANDLE_RESOLVE;
    if (status == WF_OK && (!document->did || strcmp(document->did, did) != 0 ||
                            !document->pds_endpoint))
        status = WF_ERR_PARSE;
    cJSON_Delete(root);
    free(json);
    return status;
}

wf_status wf_oauth_signin_begin(wf_xrpc_client *transport,
                                const wf_oauth_signin_options *options,
                                wf_oauth_signin *out) {
    wf_did_document document = {0};
    wf_oauth_resource_metadata resource = {0};
    wf_oauth_server_metadata server = {0};
    wf_oauth_client_metadata client = {0};
    wf_oauth_authorization_begin_result begun = {0};
    wf_oauth_authorization_begin_options begin = {0};
    wf_oauth_client_auth auth = {0};
    char *handle = NULL, *did = NULL;
    const char *scope;
    wf_status status;
    if (!transport || !options || !out || !options->handle ||
        !options->client_id)
        return WF_ERR_INVALID_ARG;
    memset(out, 0, sizeof(*out));
    if (options->scope &&
        wf_oauth_scope_has(options->scope, "transition:generic"))
        return WF_ERR_INVALID_ARG;
    handle = wf_oauth_normalise_handle(options->handle);
    if (!handle) return WF_ERR_ALLOC;
    if (!wf_syntax_handle_is_valid(handle)) {
        free(handle);
        return WF_ERR_INVALID_ARG;
    }
    status = wf_handle_resolve(transport, handle, &did);
    if (status == WF_OK)
        status = wf_oauth_resolve_account(transport, handle, did, &document);
    if (status == WF_OK)
        status = wf_oauth_discover(transport, document.pds_endpoint, &resource,
                                   &server);
    if (status == WF_OK)
        status = wf_oauth_client_metadata_get(transport, options->client_id,
                                              &client);
    if (status != WF_OK) goto done;
    scope = options->scope ? options->scope : client.scope;
    if (wf_oauth_scope_has(scope, "transition:generic")) {
        status = WF_ERR_INVALID_ARG;
        goto done;
    }
    auth.client_id = client.client_id;
    begin.redirect_uri = options->redirect_uri ? options->redirect_uri
                         : client.redirect_uris.count
                             ? client.redirect_uris.items[0]
                             : NULL;
    begin.scope = scope;
    begin.login_hint = handle;
    begin.app_state = options->app_state;
    begin.prefer_fragment = options->prefer_fragment;
    /* Read after discovery, which is what corrects a wrong clock. */
    begin.now = wf_oauth_now();
    begin.state_ttl = options->state_ttl;
    begin.expected_subject = did;
    status = wf_oauth_authorization_begin(transport, &server, &client, &auth,
                                          &begin, &begun);
    if (status == WF_OK) {
        out->handle = handle;
        handle = NULL;
        out->did = did;
        did = NULL;
        out->issuer = server.issuer;
        server.issuer = NULL;
        out->authorization_url = begun.authorization_url;
        begun.authorization_url = NULL;
        out->state = begun.state;
        begun.state = NULL;
        out->state_json = begun.state_json;
        begun.state_json = NULL;
        out->url_expires_in = begun.url_expires_in;
    }
done:
    free(handle);
    free(did);
    wf_oauth_authorization_begin_result_free(&begun);
    wf_oauth_client_metadata_free(&client);
    wf_oauth_server_metadata_free(&server);
    wf_oauth_resource_metadata_free(&resource);
    wf_did_document_free(&document);
    return status;
}

wf_status wf_oauth_signin_complete(
    wf_xrpc_client *transport, const char *client_id, const char *redirect_uri,
    const wf_oauth_callback_params *params, const char *expected_state,
    const char *state_json, size_t state_json_len,
    wf_oauth_authorization_complete_result *out) {
    wf_oauth_authorization_state pending = {0};
    wf_oauth_server_metadata server = {0};
    wf_oauth_client_metadata client = {0};
    wf_oauth_client_auth auth = {0};
    wf_status status;
    if (!transport || !client_id || !params || !expected_state || !state_json ||
        !state_json_len || !out)
        return WF_ERR_INVALID_ARG;
    memset(out, 0, sizeof(*out));
    /* Only the issuer is wanted here. Expiry is checked by the completion
     * below, once talking to the server has corrected the clock. */
    status = wf_oauth_authorization_state_parse(state_json, state_json_len, 1,
                                                &pending);
    if (status == WF_OK)
        status =
            wf_oauth_server_metadata_get(transport, pending.issuer, &server);
    if (status == WF_OK)
        status = wf_oauth_client_metadata_get(transport, client_id, &client);
    if (status == WF_OK) {
        const char *redirect = redirect_uri ? redirect_uri
                               : client.redirect_uris.count
                                   ? client.redirect_uris.items[0]
                                   : NULL;
        auth.client_id = client.client_id;
        status = wf_oauth_authorization_complete(
            transport, &server, &client, &auth, params, expected_state,
            state_json, state_json_len, redirect, wf_oauth_now(), out);
    }
    wf_oauth_client_metadata_free(&client);
    wf_oauth_server_metadata_free(&server);
    wf_oauth_authorization_state_free(&pending);
    return status;
}

wf_status wf_oauth_signout(wf_xrpc_client *transport, const char *client_id,
                           const wf_oauth_session_state *session) {
    wf_oauth_server_metadata server = {0};
    wf_oauth_client_auth auth = {0};
    wf_status status;
    if (!transport || !client_id || !session || !session->issuer ||
        !session->dpop_key ||
        (!session->refresh_token && !session->access_token))
        return WF_ERR_INVALID_ARG;
    status = wf_oauth_server_metadata_get(transport, session->issuer, &server);
    if (status == WF_OK && !server.revocation_endpoint)
        status = WF_ERR_UNSUPPORTED;
    if (status == WF_OK) {
        auth.client_id = client_id;
        /* Revoking the refresh token ends the whole session. */
        status = wf_oauth_revoke(
            transport, server.revocation_endpoint, session->dpop_key, &auth,
            session->refresh_token ? session->refresh_token
                                   : session->access_token);
    }
    wf_oauth_server_metadata_free(&server);
    return status;
}
