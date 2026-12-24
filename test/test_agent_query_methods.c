/*
 * What the agent puts on the wire for calls that are XRPC queries, and where
 * wf_agent_moderate_init_opts looks for a labeler's definitions. Offline: the
 * handler seam stands in for the server.
 */
#include <stdlib.h>
#include <string.h>

#include "test.h"
#include "wolfram/agent.h"

#define ME "did:plc:me"
#define LABELER "did:plc:labeler1"
#define APPVIEW "did:web:api.bsky.app#bsky_appview"

typedef struct {
    char method[8];
    char url[512];
    int record_had_proxy;
} seen;

static wf_status handler(void *ud, const char *method, const char *url,
                         const char *content_type, const char *body,
                         size_t body_len, const wf_http_header *headers,
                         size_t header_count, wf_response *out) {
    seen *s = ud;
    (void)content_type;
    (void)body;
    (void)body_len;
    snprintf(s->method, sizeof(s->method), "%s", method);
    snprintf(s->url, sizeof(s->url), "%s", url);

    const char *reply = "{}";
    if (strstr(url, "getPreferences")) {
        reply = "{\"preferences\":[{\"$type\":"
                "\"app.bsky.actor.defs#labelersPref\",\"labelers\":"
                "[{\"did\":\"" LABELER "\"}]}]}";
    } else if (strstr(url, "getRecord")) {
        for (size_t i = 0; i < header_count; i++)
            if (strcmp(headers[i].name, "atproto-proxy") == 0)
                s->record_had_proxy = 1;
        reply = "{\"value\":{\"policies\":{\"labelValueDefinitions\":"
                "[{\"identifier\":\"rude\",\"blurs\":\"content\","
                "\"severity\":\"alert\",\"defaultSetting\":\"hide\"}]}}}";
    }
    out->status = 200;
    out->body = strdup(reply);
    out->body_len = strlen(reply);
    return WF_OK;
}

int main(void) {
    seen s = {0};
    wf_response res = {0};
    wf_agent *agent = wf_agent_new("https://pds.invalid");
    WF_CHECK(agent != NULL);
    if (!agent) WF_TEST_SUMMARY();
    WF_CHECK(wf_agent_set_bearer(agent, "token", "me.example.com", ME) ==
             WF_OK);
    wf_xrpc_set_handler(wf_agent_get_xrpc_client(agent), handler, &s);

    WF_CHECK(wf_agent_get_record(agent, "app.bsky.feed.post", "3abc", &res) ==
             WF_OK);
    WF_CHECK(strcmp(s.method, "GET") == 0);
    WF_CHECK(strstr(s.url, "/xrpc/com.atproto.repo.getRecord?repo=") != NULL);
    WF_CHECK(strstr(s.url, "&collection=app.bsky.feed.post&rkey=3abc") != NULL);
    wf_response_free(&res);

    const char *feeds[] = {"first", "second"};
    WF_CHECK(wf_agent_get_feed_generators(agent, feeds, 2, &res) == WF_OK);
    WF_CHECK(strcmp(s.method, "GET") == 0);
    WF_CHECK(strstr(s.url, "getFeedGenerators?feeds=first&feeds=second") !=
             NULL);
    wf_response_free(&res);

    WF_CHECK(wf_xrpc_client_set_proxy(wf_agent_get_xrpc_client(agent),
                                      APPVIEW) == WF_OK);
    wf_mod_opts opts;
    WF_CHECK(wf_agent_moderate_init_opts(agent, &opts) == WF_OK);
    WF_CHECK(strcmp(s.method, "GET") == 0);
    WF_CHECK(strstr(s.url, "getRecord?repo=did%3Aplc%3Alabeler1&collection="
                           "app.bsky.labeler.service&rkey=self") != NULL);
    WF_CHECK(!s.record_had_proxy);
    const char *proxy =
        wf_xrpc_client_get_proxy(wf_agent_get_xrpc_client(agent));
    WF_CHECK(proxy && strcmp(proxy, APPVIEW) == 0);
    const wf_mod_label_def *def = wf_mod_find_label_def(&opts, "rude", LABELER);
    WF_CHECK(def && def->defined_by && strcmp(def->defined_by, LABELER) == 0);

    wf_mod_label_defs_free(opts.label_defs, opts.label_def_count);
    wf_mod_prefs_free(&opts.prefs);
    wf_agent_free(agent);
    WF_TEST_SUMMARY();
}
