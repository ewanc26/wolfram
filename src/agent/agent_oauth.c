/* agent_oauth.c -- run a wf_agent on an OAuth session. */

#include "_internal.h"

#include "../session/auth_client_internal.h"
#include "wolfram/agent.h"

#include <stdlib.h>
#include <string.h>

static void route(wf_agent *agent, wf_xrpc_client *client) {
    wf_xrpc_client_set_authorizer(
        client, agent->oauth ? wf_auth_client_authorize : NULL, agent->oauth);
}

static char *copy_string(const char *s) {
    size_t n = strlen(s) + 1;
    char *copy = malloc(n);
    if (copy) memcpy(copy, s, n);
    return copy;
}

wf_status wf_agent_set_oauth(wf_agent *agent, wf_auth_client *auth,
                             const char *handle) {
    if (!agent || !agent->session || !agent->client || !auth) {
        return WF_ERR_INVALID_ARG;
    }
    const wf_oauth_session_state *session = wf_auth_client_session(auth);
    if (!session || !session->subject || !session->audience) {
        return WF_ERR_INVALID_ARG;
    }

    char *did = copy_string(session->subject);
    char *pds = copy_string(session->audience);
    char *name = handle ? copy_string(handle) : NULL;
    if (!did || !pds || (handle && !name)) {
        free(did);
        free(pds);
        free(name);
        return WF_ERR_ALLOC;
    }

    wf_status status = wf_xrpc_client_set_base_url(agent->client, pds);
    if (status == WF_OK && agent->chat_client) {
        status = wf_xrpc_client_set_base_url(agent->chat_client, pds);
    }
    if (status != WF_OK) {
        free(did);
        free(pds);
        free(name);
        return status;
    }

    wf_session_data *data = &agent->session->data;
    wf_agent_session_data_free(data);
    data->did = did;
    data->pds_url = pds;
    data->handle = name;
    agent->session->has_session = 0;

    wf_xrpc_client_set_auth(agent->client, NULL);
    if (agent->chat_client) {
        wf_xrpc_client_set_auth(agent->chat_client, NULL);
    }
    agent->oauth = auth;
    agent->oauth_route = route;
    route(agent, agent->client);
    if (agent->chat_client) route(agent, agent->chat_client);
    return WF_OK;
}
