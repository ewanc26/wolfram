#ifndef WOLFRAM_AGENT_INTERNAL_H
#define WOLFRAM_AGENT_INTERNAL_H

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wolfram/xrpc.h"
#include "wolfram/session.h"
#include "wolfram/repo.h"
#include "wolfram/moderation.h"
#include "wolfram/store.h"

#include "_agent_struct.h"

/* Apply the agent's remembered TLS settings to one of its clients. Called for
 * each client the agent creates, so a lazily-created one is not left with the
 * library defaults. */
void wf_agent_apply_tls(wf_agent *agent, wf_xrpc_client *client);

/* Resolve the chat service's own endpoint URL (the host the moderation
 * WebSocket dials), independent of the PDS route used for XRPC. Best-effort:
 * falls back to WF_CHAT_DEFAULT_ENDPOINT. Caller frees the result. */
char *wf_agent_chat_service_endpoint(wf_agent *agent);

/* Helper: convert int to string */
static inline int wf_agent_int_to_str(int value, char *buf, size_t buf_len) {
    return snprintf(buf, buf_len, "%d", value) > 0;
}

/* Helper: check if session is logged in */
static inline int wf_agent_is_logged_in(const wf_agent *agent) {
    if (!agent || !agent->session || !agent->session->data.did) return 0;
    if (agent->oauth) return 1;
    return wf_session_has_session(agent->session) &&
           agent->session->data.access_jwt;
}

/* Helper: set auth on the primary (PDS) XRPC client based on session */
static inline void wf_agent_sync_auth(wf_agent *agent) {
    if (!agent || !agent->client || !agent->session) {
        return;
    }
    wf_xrpc_client_set_auth(agent->client, wf_agent_is_logged_in(agent)
                                               ? agent->session->data.access_jwt
                                               : NULL);
}

/* Helper: set auth on the chat XRPC client based on session. Safe no-op when
 * the chat client has not yet been resolved. */
static inline void wf_agent_sync_chat_auth(wf_agent *agent) {
    if (!agent || !agent->chat_client || !agent->session) {
        return;
    }
    wf_xrpc_client_set_auth(
        agent->chat_client,
        wf_agent_is_logged_in(agent) ? agent->session->data.access_jwt : NULL);
}

/* A query the PDS itself must answer: cleared of the client's proxy for this
 * call, even when the client proxies by default, which
 * wf_xrpc_query_params_via's NULL would not do. */
static inline wf_status wf_agent_query_unproxied(wf_agent *agent,
                                                 const char *nsid,
                                                 const wf_xrpc_param *params,
                                                 size_t count,
                                                 wf_response *out) {
    const char *current = wf_xrpc_client_get_proxy(agent->client);
    char *saved = NULL;
    if (current) {
        size_t n = strlen(current) + 1;
        saved = (char *)malloc(n);
        if (!saved) return WF_ERR_ALLOC;
        memcpy(saved, current, n);
    }
    wf_status status = wf_xrpc_client_set_proxy(agent->client, NULL);
    if (status == WF_OK)
        status = wf_xrpc_query_params(agent->client, nsid, params, count, out);
    if (saved) {
        (void)wf_xrpc_client_set_proxy(agent->client, saved);
        free(saved);
    }
    return status;
}

#endif /* WOLFRAM_AGENT_INTERNAL_H */
