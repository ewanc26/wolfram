/**
 * test_oauth_node.c — offline end-to-end tests for the hosted OAuth node.
 *
 * The node's own HTTP server runs on loopback. Every outbound request the node
 * makes, the fake account's did:web document included, goes through an injected
 * transport handler, so no external network is touched.
 */

#include "test.h"
#include "oauth_node_internal.h"
#include "wolfram/oauth.h"
#include "wolfram/oauth_node.h"
#include "wolfram/xrpc.h"

#include <curl/curl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define NODE_ORIGIN "https://node.example"
#define SLINGSHOT "https://slingshot.example"
#define PDS "https://pds.example"
#define ISSUER "https://auth.example"
#define REDIRECT_URI NODE_ORIGIN "/oauth/callback"

typedef struct {
    char did[128];
    int par_calls;
    int exchange_calls;
    int refresh_calls;
    int resource_calls;
    int saw_client_id;
    int saw_assertion;
    int code_expires_in;
    int code_has_refresh;
    int refresh_fail;
    int refresh_unavailable;
    char par_state[128];
    char last_token_body[2048];
} fake_state;

static void form_value(const char *form, const char *key, char *out,
                       size_t cap) {
    out[0] = '\0';
    char needle[64];
    snprintf(needle, sizeof needle, "%s=", key);
    const char *at = strstr(form, needle);
    if (!at) return;
    at += strlen(needle);
    size_t n = strcspn(at, "&");
    if (n >= cap) n = cap - 1;
    memcpy(out, at, n);
    out[n] = '\0';
}

static void reply(wf_response *out, const char *body, long status) {
    out->status = (unsigned long)status;
    out->body = strdup(body);
    out->body_len = strlen(body);
}

static wf_status fake_handler(void *ud, const char *method, const char *url,
                              const char *content_type, const char *body,
                              size_t body_len, const wf_http_header *headers,
                              size_t header_count, wf_response *out) {
    (void)method;
    (void)content_type;
    fake_state *st = ud;

    if (strstr(url, "com.atproto.identity.resolveHandle")) {
        char json[256];
        snprintf(json, sizeof json, "{\"did\":\"%s\"}", st->did);
        reply(out, json, 200);
        return WF_OK;
    }
    if (strstr(url, "blue.microcosm.identity.resolveMiniDoc")) {
        char json[320];
        snprintf(json, sizeof json, "{\"did\":\"%s\",\"pds\":\"" PDS "\"}",
                 st->did);
        reply(out, json, 200);
        return WF_OK;
    }
    if (strstr(url, "/.well-known/did.json")) {
        char json[512];
        snprintf(json, sizeof json,
                 "{\"id\":\"%s\",\"service\":[{\"id\":\"#atproto_pds\","
                 "\"type\":\"AtprotoPersonalDataServer\",\"serviceEndpoint\":"
                 "\"" PDS "\"}]}",
                 st->did);
        reply(out, json, 200);
        return WF_OK;
    }
    if (strstr(url, "/.well-known/oauth-protected-resource")) {
        char json[256];
        snprintf(json, sizeof json,
                 "{\"resource\":\"" PDS
                 "\",\"authorization_servers\":[\"" ISSUER "\"]}");
        reply(out, json, 200);
        return WF_OK;
    }
    if (strstr(url, "/.well-known/oauth-authorization-server")) {
        reply(out,
              "{\"issuer\":\"" ISSUER "\","
              "\"authorization_endpoint\":\"" ISSUER "/authorize\","
              "\"token_endpoint\":\"" ISSUER "/token\","
              "\"pushed_authorization_request_endpoint\":\"" ISSUER "/par\","
              "\"response_types_supported\":[\"code\"],"
              "\"grant_types_supported\":[\"authorization_code\","
              "\"refresh_token\"],"
              "\"code_challenge_methods_supported\":[\"S256\"],"
              "\"token_endpoint_auth_methods_supported\":[\"none\","
              "\"private_key_jwt\"],"
              "\"token_endpoint_auth_signing_alg_values_supported\":"
              "[\"ES256\"],"
              "\"scopes_supported\":[\"atproto\"],"
              "\"dpop_signing_alg_values_supported\":[\"ES256\"],"
              "\"authorization_response_iss_parameter_supported\":true,"
              "\"require_pushed_authorization_requests\":true,"
              "\"client_id_metadata_document_supported\":true}",
              200);
        return WF_OK;
    }
    if (strstr(url, ISSUER "/par")) {
        st->par_calls++;
        char par_body[2048], state[128];
        size_t n =
            body_len < sizeof(par_body) - 1 ? body_len : sizeof(par_body) - 1;
        memcpy(par_body, body ? body : "", n);
        par_body[n] = '\0';
        form_value(par_body, "state", state, sizeof state);
        snprintf(st->par_state, sizeof st->par_state, "%s", state);
        reply(out,
              "{\"request_uri\":\"urn:ietf:params:oauth:request_uri:req1\","
              "\"expires_in\":600}",
              201);
        return WF_OK;
    }
    if (strstr(url, ISSUER "/token")) {
        size_t n = body_len < sizeof(st->last_token_body) - 1
                       ? body_len
                       : sizeof(st->last_token_body) - 1;
        memcpy(st->last_token_body, body, n);
        st->last_token_body[n] = '\0';
        if (strstr(st->last_token_body, "client_id=")) st->saw_client_id++;
        if (strstr(st->last_token_body, "client_assertion="))
            st->saw_assertion++;

        if (strstr(st->last_token_body, "grant_type=refresh_token")) {
            st->refresh_calls++;
            if (st->refresh_unavailable) {
                reply(out, "{\"error\":\"temporarily_unavailable\"}", 503);
                return WF_ERR_HTTP;
            }
            if (st->refresh_fail) {
                reply(out, "{\"error\":\"invalid_grant\"}", 400);
                return WF_ERR_HTTP;
            }
            char json[512];
            snprintf(json, sizeof json,
                     "{\"access_token\":\"NEWTOKEN\",\"token_type\":\"DPoP\","
                     "\"sub\":\"%s\",\"scope\":\"atproto\","
                     "\"refresh_token\":\"refresh2\",\"expires_in\":3600}",
                     st->did);
            reply(out, json, 200);
            return WF_OK;
        }
        st->exchange_calls++;
        char json[512];
        snprintf(json, sizeof json,
                 "{\"access_token\":\"OLDTOKEN\",\"token_type\":\"DPoP\","
                 "\"sub\":\"%s\",\"scope\":\"atproto\",%s\"expires_in\":%d}",
                 st->did,
                 st->code_has_refresh ? "\"refresh_token\":\"refresh1\"," : "",
                 st->code_expires_in);
        reply(out, json, 200);
        return WF_OK;
    }
    if (strstr(url, "com.atproto.repo.describeRepo")) {
        st->resource_calls++;
        int authed = 0;
        for (size_t i = 0; i < header_count; i++) {
            if (strcmp(headers[i].name, "Authorization") == 0 &&
                strcmp(headers[i].value, "DPoP NEWTOKEN") == 0)
                authed = 1;
        }
        if (!authed) {
            reply(out, "{\"error\":\"ExpiredToken\"}", 401);
            return WF_ERR_HTTP;
        }
        char json[256];
        snprintf(json, sizeof json, "{\"did\":\"%s\"}", st->did);
        reply(out, json, 200);
        return WF_OK;
    }
    reply(out, "{\"error\":\"NotFound\"}", 404);
    return WF_ERR_HTTP;
}

typedef struct {
    char body[8192];
    long status;
} http_result;

static size_t append_body(void *ptr, size_t size, size_t nmemb, void *ud) {
    http_result *r = ud;
    size_t n = size * nmemb;
    size_t cur = strlen(r->body);
    if (cur + n >= sizeof(r->body)) n = sizeof(r->body) - 1 - cur;
    memcpy(r->body + cur, ptr, n);
    r->body[cur + n] = '\0';
    return size * nmemb;
}

static int http_call(uint16_t port, const char *method, const char *path,
                     const char *auth, const char *post_body,
                     http_result *out) {
    CURL *curl = curl_easy_init();
    if (!curl) return 0;
    char url[512], auth_header[256];
    snprintf(url, sizeof url, "http://127.0.0.1:%u%s", (unsigned)port, path);
    if (auth)
        snprintf(auth_header, sizeof auth_header, "Authorization: %s", auth);
    struct curl_slist *headers = NULL;
    if (auth) headers = curl_slist_append(headers, auth_header);
    if (post_body)
        headers = curl_slist_append(headers, "Content-Type: application/json");

    out->body[0] = '\0';
    out->status = 0;
    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, append_body);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, out);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 10L);
    if (headers) curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    if (post_body) {
        curl_easy_setopt(curl, CURLOPT_POSTFIELDS, post_body);
        curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, (long)strlen(post_body));
    } else if (strcmp(method, "POST") == 0) {
        curl_easy_setopt(curl, CURLOPT_POST, 1L);
        curl_easy_setopt(curl, CURLOPT_POSTFIELDS, "");
    }
    CURLcode rc = curl_easy_perform(curl);
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &out->status);
    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);
    return rc == CURLE_OK;
}

static const char *json_string(const char *json, const char *key, char *out,
                               size_t cap) {
    char needle[64];
    snprintf(needle, sizeof needle, "\"%s\":\"", key);
    const char *at = strstr(json, needle);
    if (!at) return NULL;
    at += strlen(needle);
    size_t n = strcspn(at, "\"");
    if (n >= cap) return NULL;
    memcpy(out, at, n);
    out[n] = '\0';
    return out;
}

static wf_oauth_node *start_node(fake_state *st) {
    wf_oauth_node_config cfg = {
        .public_base_url = NODE_ORIGIN,
        .client_name = "Test Node",
        .slingshot_url = SLINGSHOT,
        .pairing_ttl = 600,
    };
    wf_oauth_node *node = wf_oauth_node_new(&cfg);
    if (!node) return NULL;
    if (wf_oauth_node_start(node, "127.0.0.1", 0, 1) != WF_OK) {
        wf_oauth_node_free(node);
        return NULL;
    }
    snprintf(st->did, sizeof st->did, "did:web:account.example");
    wf_oauth_node_test_handler(node, fake_handler, st);
    return node;
}

/* Pair an account through begin, callback and poll. Returns the node's
 * session bearer token in `token`. */
static int pair(wf_oauth_node *node, fake_state *st, char *token, size_t cap) {
    http_result r;
    st->par_state[0] = '\0';
    if (!http_call(wf_oauth_node_port(node), "POST",
                   "/xrpc/uk.ewancroft.oauth.begin", NULL,
                   "{\"handle\":\"alice.test\"}", &r) ||
        r.status != 200)
        return 0;
    char code[64];
    if (!json_string(r.body, "pair_code", code, sizeof code) ||
        !st->par_state[0])
        return 0;

    char cb[512];
    snprintf(cb, sizeof cb,
             "/oauth/callback?state=%s&code=authcode&iss=" ISSUER,
             st->par_state);
    if (!http_call(wf_oauth_node_port(node), "GET", cb, NULL, NULL, &r) ||
        r.status != 200)
        return 0;

    char poll[128];
    snprintf(poll, sizeof poll, "/xrpc/uk.ewancroft.oauth.poll?code=%s", code);
    if (!http_call(wf_oauth_node_port(node), "GET", poll, NULL, NULL, &r) ||
        r.status != 200)
        return 0;
    const char *t = json_string(r.body, "token", token, cap);
    if (!t || !t[0]) return 0;
    /* The one-second access token has expired by the time it is used. */
    sleep(2);
    return 1;
}

int main(void) {
    fake_state st = {0};
    wf_oauth_node *node = start_node(&st);
    WF_CHECK(node != NULL);
    if (!node) WF_TEST_SUMMARY();

    /* An expired access token refreshes through the public client auth, and
     * the proxied call then succeeds. */
    st.code_expires_in = 1;
    st.code_has_refresh = 1;
    char token[128];
    WF_CHECK(pair(node, &st, token, sizeof token));
    WF_CHECK(st.par_calls == 1 && st.exchange_calls == 1);
    WF_CHECK(st.saw_client_id == 1 && st.saw_assertion == 0);

    char path[512];
    char auth[192];
    snprintf(auth, sizeof auth, "Bearer %s", token);
    snprintf(path, sizeof path, "/xrpc/com.atproto.repo.describeRepo?repo=%s",
             st.did);
    http_result r;
    WF_CHECK(http_call(wf_oauth_node_port(node), "GET", path, auth, NULL, &r));
    WF_CHECK(r.status == 200);
    WF_CHECK(strstr(r.body, st.did) != NULL);
    WF_CHECK(st.refresh_calls == 1 && st.resource_calls == 1);
    WF_CHECK(st.saw_client_id == 2 && st.saw_assertion == 0);

    /* The node keeps the rotated tokens: no second refresh. */
    WF_CHECK(http_call(wf_oauth_node_port(node), "GET", path, auth, NULL, &r));
    WF_CHECK(r.status == 200);
    WF_CHECK(st.refresh_calls == 1 && st.resource_calls == 2);

    /* A token server that is only unavailable says nothing about the
     * session: 502, and the next call refreshes and succeeds. */
    st.refresh_unavailable = 1;
    char retry_token[128];
    WF_CHECK(pair(node, &st, retry_token, sizeof retry_token));
    snprintf(auth, sizeof auth, "Bearer %s", retry_token);
    WF_CHECK(http_call(wf_oauth_node_port(node), "GET", path, auth, NULL, &r));
    WF_CHECK(r.status == 502);
    WF_CHECK(st.resource_calls == 2);
    st.refresh_unavailable = 0;
    WF_CHECK(http_call(wf_oauth_node_port(node), "GET", path, auth, NULL, &r));
    WF_CHECK(r.status == 200);

    /* A refused refresh (invalid_grant) before any upstream call is sent is
     * an authentication failure: 401, not 502. */
    st.refresh_fail = 1;
    char token2[128];
    WF_CHECK(pair(node, &st, token2, sizeof token2));
    snprintf(auth, sizeof auth, "Bearer %s", token2);
    WF_CHECK(http_call(wf_oauth_node_port(node), "GET", path, auth, NULL, &r));
    WF_CHECK(r.status == 401);
    WF_CHECK(strstr(r.body, "\"error\"") != NULL);

    /* So is an expired session with no refresh token at all. */
    st.refresh_fail = 0;
    st.code_has_refresh = 0;
    char token3[128];
    WF_CHECK(pair(node, &st, token3, sizeof token3));
    snprintf(auth, sizeof auth, "Bearer %s", token3);
    WF_CHECK(http_call(wf_oauth_node_port(node), "GET", path, auth, NULL, &r));
    WF_CHECK(r.status == 401);

    wf_oauth_node_free(node);
    WF_TEST_SUMMARY();
}
