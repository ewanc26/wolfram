/* test_xrpc_via.c -- wf_xrpc_*_via sends atproto-proxy for one call only and
 * restores the client's own proxy afterwards. Offline, via the handler seam. */

#include "wolfram/xrpc.h"

#include "test.h"

#include <stdio.h>
#include <string.h>

typedef struct {
    int calls;
    char seen_proxy[128];
    int fail;
} probe;

static wf_status fake(void *ud, const char *method, const char *url,
                      const char *content_type, const char *body,
                      size_t body_len, const wf_http_header *headers,
                      size_t header_count, wf_response *out) {
    probe *p = (probe *)ud;
    size_t i;
    (void)method;
    (void)url;
    (void)content_type;
    (void)body;
    (void)body_len;
    p->calls++;
    p->seen_proxy[0] = '\0';
    for (i = 0; i < header_count; i++) {
        if (strcmp(headers[i].name, "atproto-proxy") == 0) {
            snprintf(p->seen_proxy, sizeof p->seen_proxy, "%s",
                     headers[i].value);
        }
    }
    memset(out, 0, sizeof *out);
    return p->fail ? WF_ERR_NETWORK : WF_OK;
}

int main(void) {
    wf_xrpc_client *c = wf_xrpc_client_new("https://pds.test");
    probe p;
    wf_response resp;
    const char *own = "did:plc:own#own_service";
    const char *route = "did:web:api.colibri.social#colibri_appview";

    WF_CHECK(c != NULL);
    if (!c) {
        WF_TEST_SUMMARY();
    }
    wf_xrpc_set_handler(c, fake, &p);

    /* No proxy of its own: the routed call carries the route, then nothing. */
    memset(&p, 0, sizeof p);
    WF_CHECK(wf_xrpc_procedure_via(c, route, "social.colibri.beta.x", "{}",
                                   &resp) == WF_OK);
    WF_CHECK(strcmp(p.seen_proxy, route) == 0);
    WF_CHECK(wf_xrpc_client_get_proxy(c) == NULL);

    /* The client's own proxy is restored after a routed query. */
    WF_CHECK(wf_xrpc_client_set_proxy(c, own) == WF_OK);
    memset(&p, 0, sizeof p);
    WF_CHECK(wf_xrpc_query_params_via(c, route, "social.colibri.beta.y", NULL,
                                      0, &resp) == WF_OK);
    WF_CHECK(strcmp(p.seen_proxy, route) == 0);
    WF_CHECK(strcmp(wf_xrpc_client_get_proxy(c), own) == 0);

    /* NULL means a plain call: the client's own proxy applies, unchanged. */
    memset(&p, 0, sizeof p);
    WF_CHECK(wf_xrpc_query_params_via(c, NULL, "social.colibri.beta.y", NULL, 0,
                                      &resp) == WF_OK);
    WF_CHECK(strcmp(p.seen_proxy, own) == 0);
    WF_CHECK(strcmp(wf_xrpc_client_get_proxy(c), own) == 0);

    /* A failed call still restores the proxy. */
    memset(&p, 0, sizeof p);
    p.fail = 1;
    WF_CHECK(wf_xrpc_procedure_via(c, route, "social.colibri.beta.x", "{}",
                                   &resp) != WF_OK);
    WF_CHECK(strcmp(p.seen_proxy, route) == 0);
    WF_CHECK(strcmp(wf_xrpc_client_get_proxy(c), own) == 0);

    /* Bad arguments are refused before anything changes. */
    WF_CHECK(wf_xrpc_procedure_via(NULL, route, "social.colibri.beta.x", "{}",
                                   &resp) == WF_ERR_INVALID_ARG);
    WF_CHECK(strcmp(wf_xrpc_client_get_proxy(c), own) == 0);

    wf_xrpc_client_free(c);
    WF_TEST_SUMMARY();
}
