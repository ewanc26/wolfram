/* xrpc_via.c -- one XRPC call through a named service (see wolfram/xrpc.h).
 * Built only from the public client API, so it is the same on every transport.
 * C89. */

#include "wolfram/xrpc.h"

#include <stdlib.h>
#include <string.h>

/* Copies the client's current proxy so it survives the set below, which frees
 * the borrowed value. *saved is NULL when no proxy is set. */
static wf_status save_proxy(const wf_xrpc_client *client, char **saved) {
    const char *cur = wf_xrpc_client_get_proxy(client);
    size_t n;
    *saved = NULL;
    if (!cur) {
        return WF_OK;
    }
    n = strlen(cur) + 1;
    *saved = (char *)malloc(n);
    if (!*saved) {
        return WF_ERR_ALLOC;
    }
    memcpy(*saved, cur, n);
    return WF_OK;
}

/* Puts the saved proxy back. The set can only fail on allocation, and then the
 * route stays in place; the caller still returns the call's own status. */
static void restore_proxy(wf_xrpc_client *client, char *saved) {
    (void)wf_xrpc_client_set_proxy(client, saved);
    free(saved);
}

wf_status wf_xrpc_query_params_via(wf_xrpc_client *client,
                                   const char *proxy_did, const char *nsid,
                                   const wf_xrpc_param *params,
                                   size_t param_count, wf_response *out) {
    char *saved = NULL;
    wf_status st;
    if (!client || !nsid || !out) {
        return WF_ERR_INVALID_ARG;
    }
    st = save_proxy(client, &saved);
    if (st != WF_OK) {
        return st;
    }
    st = proxy_did ? wf_xrpc_client_set_proxy(client, proxy_did) : WF_OK;
    if (st == WF_OK) {
        st = wf_xrpc_query_params(client, nsid, params, param_count, out);
    }
    restore_proxy(client, saved);
    return st;
}

wf_status wf_xrpc_procedure_via(wf_xrpc_client *client, const char *proxy_did,
                                const char *nsid, const char *json_body,
                                wf_response *out) {
    char *saved = NULL;
    wf_status st;
    if (!client || !nsid || !out) {
        return WF_ERR_INVALID_ARG;
    }
    st = save_proxy(client, &saved);
    if (st != WF_OK) {
        return st;
    }
    st = proxy_did ? wf_xrpc_client_set_proxy(client, proxy_did) : WF_OK;
    if (st == WF_OK) {
        st = wf_xrpc_procedure(client, nsid, json_body, out);
    }
    restore_proxy(client, saved);
    return st;
}
