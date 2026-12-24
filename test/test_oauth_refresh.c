/**
 * test_oauth_refresh.c — offline tests for transparent token refresh and
 * DPoP nonce retry in wf_auth_client, plus wf_auth_client_ensure_valid.
 *
 * No real network is used. The transport's injected handler
 * (wf_xrpc_set_handler) serves a small fake XRPC/metadata backend so the real
 * refresh and DPoP-nonce state machines are exercised deterministically.
 */

#include "test.h"
#include "wolfram/auth_client.h"
#include "wolfram/identity.h"
#include "wolfram/oauth.h"
#include "wolfram/xrpc.h"

#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

/* The DPoP proof's decoded payload, or an empty string. */
#define PAYLOAD_MAX 1024
static void proof_payload(const char *jwt, char *payload) {
    payload[0] = '\0';
    const char *dot = jwt ? strchr(jwt, '.') : NULL;
    if (!dot) return;
    dot++;
    const char *end = strchr(dot, '.');
    if (!end) return;
    size_t n = 0;
    unsigned acc = 0;
    int bits = 0;
    for (const char *c = dot; c < end && n < PAYLOAD_MAX - 1; c++) {
        int v;
        if (*c >= 'A' && *c <= 'Z')
            v = *c - 'A';
        else if (*c >= 'a' && *c <= 'z')
            v = *c - 'a' + 26;
        else if (*c >= '0' && *c <= '9')
            v = *c - '0' + 52;
        else if (*c == '-')
            v = 62;
        else if (*c == '_')
            v = 63;
        else
            return;
        acc = (acc << 6) | (unsigned)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            payload[n++] = (char)((acc >> bits) & 0xff);
        }
    }
    payload[n] = '\0';
}

/* True when the DPoP proof's payload names the access token hash ("ath"). */
static int proof_has_ath(const char *jwt) {
    char payload[PAYLOAD_MAX];
    proof_payload(jwt, payload);
    return strstr(payload, "\"ath\":\"") != NULL;
}

static int proof_has_nonce(const char *jwt, const char *nonce) {
    char payload[PAYLOAD_MAX], want[160];
    proof_payload(jwt, payload);
    snprintf(want, sizeof(want), "\"nonce\":\"%s\"", nonce);
    return strstr(payload, want) != NULL;
}

static long proof_iat(const char *jwt) {
    char payload[PAYLOAD_MAX];
    const char *at;
    proof_payload(jwt, payload);
    at = strstr(payload, "\"iat\":");
    return at ? strtol(at + 6, NULL, 10) : 0;
}

static void form_assertion(const char *form, char *out, size_t cap) {
    const char *at = strstr(form, "client_assertion=");
    out[0] = '\0';
    if (!at) return;
    at += strlen("client_assertion=");
    snprintf(out, cap, "%.*s", (int)strcspn(at, "&"), at);
}

typedef struct {
    int resource_calls;
    int token_calls;
    /* Fail DID resolution, as a flaky network would. */
    int did_fail;
    /* Answer DID resolution as the transport does a 401. */
    int did_unauthorised;
    /* Answer the refresh without a new refresh token. */
    int omit_refresh_token;
    /* Seconds the servers' clock is ahead of this one; 0 sends no Date. */
    long skew;
    /* Refuse proofs not dated by the server's clock. */
    int check_iat;
    int stale_refusals;
    int refresh_fail;
    int nonce_on_401;
    /* The account's data server now names another authorization server. */
    int moved;
    /* The data server's resource metadata is not usable. */
    int bad_metadata;
    /* Answer the next refresh with this instead. */
    const char *odd_reply;
    char last_form[2048];
    /* Every token request's form, whether or not it was accepted. */
    char forms[2][2048];
    int form_count;
    /* Refuse the first token request with a nonce. */
    int token_wants_nonce;
    /* Refuse a client assertion not dated by the server's clock. */
    int check_assertion_iat;
    /* Reject OLDTOKEN with a 401 that always carries the same nonce, as a
     * resource server that sends its nonce on every response does. */
    int reject_old_token;
    int saw_ath;
    int sent_cached_nonce;
    int cache_nonce;
    char observed_url[256];
    int bad_scheme;
    char observed_token[128];
    /* The atproto-proxy header on the last protected-resource call, if any. */
    int saw_proxy;
    char observed_proxy[128];
} fake_state;

static wf_status fake_handler(void *ud, const char *method, const char *url,
                              const char *content_type, const char *body,
                              size_t body_len, const wf_http_header *headers,
                              size_t header_count, wf_response *out) {
    (void)method;
    (void)content_type;
    fake_state *st = ud;

    if (st->skew) out->server_date = (unsigned long)(time(NULL) + st->skew);
    if (strstr(url, "/token") && st->form_count < 2) {
        snprintf(st->forms[st->form_count++], sizeof(st->forms[0]), "%.*s",
                 (int)body_len, body);
    }
    if (strstr(url, "/token") && st->token_wants_nonce) {
        static const char err[] = "{\"error\":\"use_dpop_nonce\"}";
        st->token_wants_nonce = 0;
        out->status = 400;
        out->dpop_nonce = strdup("server-nonce-123");
        out->body = strdup(err);
        out->body_len = strlen(err);
        return WF_ERR_HTTP;
    }
    if (strstr(url, "/token") && st->check_assertion_iat) {
        char jwt[1024];
        form_assertion(st->forms[st->form_count - 1], jwt, sizeof(jwt));
        if (labs(proof_iat(jwt) - (long)(time(NULL) + st->skew)) > 30) {
            static const char err[] = "{\"error\":\"invalid_client\"}";
            out->status = 401;
            out->body = strdup(err);
            out->body_len = strlen(err);
            return WF_ERR_HTTP;
        }
    }
    if (st->check_iat) {
        for (size_t i = 0; i < header_count; i++) {
            if (strcmp(headers[i].name, "DPoP") == 0 &&
                labs(proof_iat(headers[i].value) -
                     (long)(time(NULL) + st->skew)) > 30) {
                static const char err[] = "{\"error\":\"invalid_dpop_proof\"}";
                st->stale_refusals++;
                out->status = strstr(url, "/token") ? 400 : 401;
                out->body = strdup(err);
                out->body_len = strlen(err);
                return WF_ERR_HTTP;
            }
        }
    }

    /* OAuth token endpoint: return a freshly minted token (or fail). */
    if (strstr(url, "/token")) {
        st->token_calls++;
        snprintf(st->last_form, sizeof(st->last_form), "%.*s", (int)body_len,
                 body);
        if (st->odd_reply) {
            out->status = 200;
            out->body = strdup(st->odd_reply);
            out->body_len = strlen(st->odd_reply);
            st->odd_reply = NULL;
            return WF_OK;
        }
        if (st->refresh_fail) {
            static const char err[] = "{\"error\":\"invalid_grant\"}";
            out->status = 400;
            out->body = strdup(err);
            out->body_len = strlen(err);
            return WF_ERR_HTTP;
        }
        static const char tok[] =
            "{\"access_token\":\"NEWTOKEN\",\"token_type\":\"DPoP\","
            "\"sub\":\"did:plc:alice\",\"scope\":\"atproto\","
            "\"refresh_token\":\"refresh2\",\"expires_in\":3600}";
        static const char tok_bare[] =
            "{\"access_token\":\"NEWTOKEN\",\"token_type\":\"DPoP\","
            "\"sub\":\"did:plc:alice\",\"scope\":\"atproto\"}";
        const char *reply = st->omit_refresh_token ? tok_bare : tok;
        out->status = 200;
        out->body = strdup(reply);
        out->body_len = strlen(reply);
        return WF_OK;
    }

    /* DID resolution (did:plc). */
    if (strstr(url, "plc.directory")) {
        if (st->did_fail) return WF_ERR_NETWORK;
        if (st->did_unauthorised) return WF_ERR_AUTH;
        static const char did[] =
            "{\"id\":\"did:plc:alice\",\"service\":[{\"id\":\"#atproto_pds\","
            "\"type\":\"AtprotoPersonalDataServer\",\"serviceEndpoint\":"
            "\"https://pds.example\"}]}";
        out->status = 200;
        out->body = strdup(did);
        out->body_len = strlen(did);
        return WF_OK;
    }

    /* Protected-resource metadata. */
    if (strstr(url, "oauth-protected-resource")) {
        static const char moved_rm[] =
            "{\"resource\":\"https://pds.example\","
            "\"authorization_servers\":[\"https://auth2.example\"]}";
        if (st->moved || st->bad_metadata) {
            const char *reply = st->moved ? moved_rm : "[]";
            out->status = 200;
            out->body = strdup(reply);
            out->body_len = strlen(reply);
            return WF_OK;
        }
        static const char rm[] =
            "{\"resource\":\"https://pds.example\","
            "\"authorization_servers\":[\"https://auth.example\"]}";
        out->status = 200;
        out->body = strdup(rm);
        out->body_len = strlen(rm);
        return WF_OK;
    }

    /* Authorization-server metadata. */
    if (strstr(url, "oauth-authorization-server")) {
        static const char sm[] =
            "{\"issuer\":\"https://auth.example\","
            "\"authorization_endpoint\":\"https://auth.example/authorize\","
            "\"token_endpoint\":\"https://auth.example/token\","
            "\"pushed_authorization_request_endpoint\":\"https://auth.example/"
            "par\","
            "\"response_types_supported\":[\"code\"],"
            "\"grant_types_supported\":[\"authorization_code\",\"refresh_"
            "token\"],"
            "\"code_challenge_methods_supported\":[\"S256\"],"
            "\"token_endpoint_auth_methods_supported\":[\"none\",\"private_key_"
            "jwt\"],"
            "\"token_endpoint_auth_signing_alg_values_supported\":[\"ES256\"],"
            "\"scopes_supported\":[\"atproto\"],"
            "\"dpop_signing_alg_values_supported\":[\"ES256\"],"
            "\"authorization_response_iss_parameter_supported\":true,"
            "\"require_pushed_authorization_requests\":true,"
            "\"client_id_metadata_document_supported\":true}";
        out->status = 200;
        out->body = strdup(sm);
        /* The same document, issued by the other server. */
        char *host = out->body;
        while (st->moved && (host = strstr(host, "//auth.example")) != NULL) {
            size_t rest = strlen(host + strlen("//auth"));
            char *grown = realloc(out->body, strlen(out->body) + 2);
            size_t at = (size_t)(host - out->body);
            out->body = grown;
            host = out->body + at;
            memmove(host + strlen("//auth2"), host + strlen("//auth"),
                    rest + 1);
            host[strlen("//auth")] = '2';
            host += strlen("//auth2");
        }
        out->body_len = strlen(out->body);
        return WF_OK;
    }

    /* The protected XRPC resource itself. */
    st->resource_calls++;
    snprintf(st->observed_url, sizeof(st->observed_url), "%s", url);
    st->saw_proxy = 0;
    st->observed_proxy[0] = '\0';
    for (size_t i = 0; i < header_count; i++) {
        if (headers[i].name && strcmp(headers[i].name, "Authorization") == 0 &&
            headers[i].value) {
            if (strncmp(headers[i].value, "DPoP ", 5) == 0) {
                snprintf(st->observed_token, sizeof(st->observed_token), "%s",
                         headers[i].value + 5);
            } else {
                st->bad_scheme = 1;
            }
        }
        if (headers[i].name && strcmp(headers[i].name, "DPoP") == 0) {
            st->saw_ath = proof_has_ath(headers[i].value);
            st->sent_cached_nonce = proof_has_nonce(headers[i].value, "N1");
        }
        if (headers[i].name && strcmp(headers[i].name, "atproto-proxy") == 0) {
            st->saw_proxy = 1;
            snprintf(st->observed_proxy, sizeof(st->observed_proxy), "%s",
                     headers[i].value ? headers[i].value : "");
        }
    }
    if (st->reject_old_token && strcmp(st->observed_token, "OLDTOKEN") == 0) {
        out->status = 401;
        out->dpop_nonce = strdup("server-nonce-123");
        return WF_ERR_HTTP;
    }
    if (st->resource_calls == 1 && !st->reject_old_token) {
        out->status = 401;
        if (st->nonce_on_401) {
            out->dpop_nonce = strdup("server-nonce-123");
        }
        return WF_ERR_HTTP;
    }
    static const char ok[] = "{\"ok\":true}";
    if (st->cache_nonce) out->dpop_nonce = strdup("N1");
    out->status = 200;
    out->body = strdup(ok);
    out->body_len = strlen(ok);
    return WF_OK;
}

typedef struct {
    wf_xrpc_client *client;
    wf_auth_client *ac;
    wf_oauth_session_state session;
    wf_oauth_server_metadata server;
    wf_oauth_client_auth auth;
    wf_oauth_dpop_key *key;
} scenario;

static void scenario_init(scenario *sc, fake_state *st) {
    memset(sc, 0, sizeof(*sc));
    /* The DID cache is process-wide; no test may lean on another's. */
    wf_did_cache_clear();
    wf_oauth_clock_reset();
    sc->client = wf_xrpc_client_new("https://pds.example");
    wf_xrpc_set_handler(sc->client, fake_handler, st);
    wf_oauth_dpop_key_generate(&sc->key);

    sc->server.issuer = "https://auth.example";
    sc->server.token_endpoint = "https://auth.example/token";

    sc->auth.client_id = "https://app.example/client.json";

    sc->session.issuer = strdup("https://auth.example");
    sc->session.subject = strdup("did:plc:alice");
    sc->session.audience = strdup("https://pds.example");
    sc->session.access_token = strdup("OLDTOKEN");
    sc->session.scope = strdup("atproto");
    sc->session.refresh_token = strdup("refresh");
    sc->session.expires_at =
        2000000000; /* far future: not preemptively refreshed */
    sc->session.dpop_key = sc->key;

    sc->ac =
        wf_auth_client_new(sc->client, &sc->session, &sc->server, &sc->auth);
}

static void scenario_free(scenario *sc) {
    wf_auth_client_free(sc->ac);
    wf_xrpc_client_free(sc->client);
    wf_oauth_session_state_free(&sc->session); /* frees strings and dpop_key */
}

/* The access token was rejected (401, no nonce): the client must refresh once
 * and re-issue with the new token, succeeding in the end. */
static void test_refresh_on_401(void) {
    fake_state st = {0};
    scenario sc;
    scenario_init(&sc, &st);

    wf_response out = {0};
    wf_status s = wf_auth_client_query(sc.ac, "com.atproto.repo.describeRepo",
                                       NULL, &out);

    WF_CHECK(s == WF_OK);
    WF_CHECK(st.resource_calls == 2);
    WF_CHECK(st.token_calls == 1);
    WF_CHECK(strcmp(st.observed_token, "NEWTOKEN") == 0);
    WF_CHECK(strcmp(sc.session.access_token, "NEWTOKEN") == 0);
    WF_CHECK(out.status == 200);

    wf_response_free(&out);
    scenario_free(&sc);
}

/* Requests use the DPoP scheme and the proof names the token (ath). */
static void test_dpop_scheme_and_ath(void) {
    fake_state st = {0};
    scenario sc;
    scenario_init(&sc, &st);

    wf_response out = {0};
    wf_status s = wf_auth_client_query(sc.ac, "com.atproto.repo.describeRepo",
                                       NULL, &out);

    WF_CHECK(s == WF_OK);
    WF_CHECK(st.bad_scheme == 0);
    WF_CHECK(st.saw_ath == 1);

    wf_response_free(&out);
    scenario_free(&sc);
}

/* A nonce sent on a successful response is used by the next call, so it does
 * not start with a 401. */
static void test_nonce_is_kept_between_calls(void) {
    fake_state st = {0};
    st.cache_nonce = 1;
    scenario sc;
    scenario_init(&sc, &st);

    wf_response out = {0};
    /* The first call is answered 401 without a nonce, then refreshed. */
    WF_CHECK(wf_auth_client_query(sc.ac, "com.atproto.repo.describeRepo", NULL,
                                  &out) == WF_OK);
    WF_CHECK(st.sent_cached_nonce == 0);
    wf_response_free(&out);

    int calls = st.resource_calls;
    WF_CHECK(wf_auth_client_query(sc.ac, "com.atproto.repo.describeRepo", NULL,
                                  &out) == WF_OK);
    WF_CHECK(st.resource_calls == calls + 1);
    WF_CHECK(st.sent_cached_nonce == 1);
    wf_response_free(&out);

    scenario_free(&sc);
}

/* Structured parameters are joined to the URL with a single '?'. */
static void test_query_params_url(void) {
    fake_state st = {0};
    scenario sc;
    scenario_init(&sc, &st);

    wf_xrpc_param params[] = {{"limit", "5"}, {"cursor", "a b"}};
    wf_response out = {0};
    WF_CHECK(wf_auth_client_query_params(sc.ac, "app.bsky.feed.getTimeline",
                                         params, 2, &out) == WF_OK);
    WF_CHECK(strcmp(st.observed_url,
                    "https://pds.example/xrpc/app.bsky.feed.getTimeline"
                    "?limit=5&cursor=a%20b") == 0);
    wf_response_free(&out);
    scenario_free(&sc);
}

/* A server that repeats the same nonce on every 401 must not stop an expired
 * token from being refreshed. */
static void test_unchanged_nonce_still_refreshes(void) {
    fake_state st = {0};
    st.reject_old_token = 1;
    scenario sc;
    scenario_init(&sc, &st);

    wf_response out = {0};
    wf_status s = wf_auth_client_query(sc.ac, "com.atproto.repo.describeRepo",
                                       NULL, &out);

    WF_CHECK(s == WF_OK);
    WF_CHECK(st.token_calls == 1);
    WF_CHECK(strcmp(st.observed_token, "NEWTOKEN") == 0);
    WF_CHECK(out.status == 200);

    wf_response_free(&out);
    scenario_free(&sc);
}

/* A DPoP nonce rotation (401 + fresh dpop-nonce) must re-issue once without
 * refreshing the token. */
static void test_dpop_nonce_retry(void) {
    fake_state st = {0};
    st.nonce_on_401 = 1;
    scenario sc;
    scenario_init(&sc, &st);

    wf_response out = {0};
    wf_status s = wf_auth_client_query(sc.ac, "com.atproto.repo.describeRepo",
                                       NULL, &out);

    WF_CHECK(s == WF_OK);
    WF_CHECK(st.resource_calls == 2);
    WF_CHECK(st.token_calls == 0);
    WF_CHECK(strcmp(sc.session.access_token, "OLDTOKEN") == 0);
    WF_CHECK(out.status == 200);

    wf_response_free(&out);
    scenario_free(&sc);
}

/* A refused refresh token ends the session: WF_ERR_AUTH, with the 401 kept,
 * and only a single resource attempt. */
static void test_refresh_failure_propagates(void) {
    fake_state st = {0};
    st.refresh_fail = 1;
    scenario sc;
    scenario_init(&sc, &st);

    wf_response out = {0};
    wf_status s = wf_auth_client_query(sc.ac, "com.atproto.repo.describeRepo",
                                       NULL, &out);

    WF_CHECK(s == WF_ERR_AUTH);
    WF_CHECK(out.status == 401);
    WF_CHECK(st.resource_calls == 1);
    WF_CHECK(st.token_calls == 1);
    WF_CHECK(strcmp(sc.session.access_token, "OLDTOKEN") == 0);

    wf_response_free(&out);
    scenario_free(&sc);
}

/* A check that fails for a passing reason must not spend the refresh token. */
static void test_issuer_check_failure_keeps_refresh_token(void) {
    fake_state st = {0};
    st.did_fail = 1;
    scenario sc;
    scenario_init(&sc, &st);
    sc.session.expires_at = 1000000000;

    WF_CHECK(wf_auth_client_ensure_valid(sc.ac) != WF_OK);
    WF_CHECK(st.token_calls == 0);
    WF_CHECK(strcmp(sc.session.refresh_token, "refresh") == 0);
    WF_CHECK(strcmp(sc.session.access_token, "OLDTOKEN") == 0);
    scenario_free(&sc);
}

/* A reply without a refresh token or lifetime keeps the old token and does not
 * leave the session looking permanently expired. */
static void test_omitted_refresh_token_is_kept(void) {
    fake_state st = {0};
    st.omit_refresh_token = 1;
    scenario sc;
    scenario_init(&sc, &st);
    sc.session.expires_at = 1000000000;

    WF_CHECK(wf_auth_client_ensure_valid(sc.ac) == WF_OK);
    WF_CHECK(strcmp(sc.session.access_token, "NEWTOKEN") == 0);
    WF_CHECK(sc.session.refresh_token != NULL);
    WF_CHECK(sc.session.refresh_token &&
             strcmp(sc.session.refresh_token, "refresh") == 0);
    WF_CHECK(sc.session.expires_at == 0);
    scenario_free(&sc);
}

/* A console an hour slow: the first refusal teaches the offset and the request
 * goes through without spending a refresh on it. */
static void test_clock_skew_on_resource(void) {
    fake_state st = {0};
    st.skew = 3600;
    st.check_iat = 1;
    scenario sc;
    scenario_init(&sc, &st);
    st.resource_calls = 1; /* skip the scripted first 401 */

    wf_response out = {0};
    WF_CHECK(wf_auth_client_query(sc.ac, "com.atproto.repo.describeRepo", NULL,
                                  &out) == WF_OK);
    WF_CHECK(st.stale_refusals == 1);
    WF_CHECK(st.token_calls == 0);
    WF_CHECK(wf_oauth_clock_offset() >= 3590 &&
             wf_oauth_clock_offset() <= 3610);
    wf_response_free(&out);
    scenario_free(&sc);
    wf_oauth_clock_reset();
}

/* The same on the token endpoint, and the lifetime is counted from corrected
 * time. */
static void test_clock_skew_on_refresh(void) {
    fake_state st = {0};
    st.skew = -7200;
    st.check_iat = 1;
    scenario sc;
    scenario_init(&sc, &st);
    wf_oauth_token_response token = {0};

    WF_CHECK(wf_oauth_refresh(sc.client, sc.server.token_endpoint, sc.key,
                              sc.auth.client_id, "refresh", "did:plc:alice",
                              &token) == WF_OK);
    WF_CHECK(st.stale_refusals == 1);
    WF_CHECK(wf_oauth_now() < (int64_t)time(NULL) - 7000);
    wf_oauth_token_response_free(&token);
    scenario_free(&sc);
    wf_oauth_clock_reset();
}

/* The clock is learnt during the refresh itself, on the lookups before the
 * token request: the new lifetime must still be in server time. */
static void test_clock_learnt_during_refresh(void) {
    fake_state st = {0};
    st.skew = 86400 * 365;
    scenario sc;
    scenario_init(&sc, &st);
    sc.session.expires_at = 1000000000;

    WF_CHECK(wf_auth_client_ensure_valid(sc.ac) == WF_OK);
    WF_CHECK(sc.session.expires_at >=
             (int64_t)time(NULL) + st.skew + 3600 - 30);
    WF_CHECK(wf_auth_client_ensure_valid(sc.ac) == WF_OK);
    WF_CHECK(st.token_calls == 1);
    scenario_free(&sc);
    wf_oauth_clock_reset();
}

static void test_clock_small_difference_is_ignored(void) {
    wf_oauth_clock_reset();
    wf_oauth_clock_observe((unsigned long)time(NULL) + 3);
    WF_CHECK(wf_oauth_clock_offset() == 0);
    wf_oauth_clock_observe(0);
    WF_CHECK(wf_oauth_clock_offset() == 0);
}

typedef struct {
    int calls;
    int fail;
    char stored[4096];
} store;

static wf_status store_session(void *userdata, const char *session_json) {
    store *s = userdata;
    s->calls++;
    if (s->fail) return WF_ERR_STATE;
    snprintf(s->stored, sizeof(s->stored), "%s", session_json);
    return WF_OK;
}

static void test_rotation_is_persisted(void) {
    fake_state st = {0};
    store saved = {0};
    scenario sc;
    scenario_init(&sc, &st);
    wf_auth_client_set_persist(sc.ac, store_session, &saved);
    sc.session.expires_at = 1000000000;

    WF_CHECK(wf_auth_client_ensure_valid(sc.ac) == WF_OK);
    WF_CHECK(saved.calls == 1);
    WF_CHECK(strstr(saved.stored, "refresh2") != NULL);
    scenario_free(&sc);
}

/* A failed store stops the request, keeps the rotated tokens, and is retried
 * before anything else is sent. */
static void test_persist_failure(void) {
    fake_state st = {0};
    store saved = {0};
    saved.fail = 1;
    scenario sc;
    scenario_init(&sc, &st);
    wf_auth_client_set_persist(sc.ac, store_session, &saved);

    wf_response out = {0};
    /* Refresh prompted by a 401. */
    WF_CHECK(wf_auth_client_query(sc.ac, "com.atproto.repo.describeRepo", NULL,
                                  &out) == WF_ERR_STATE);
    wf_response_free(&out);
    WF_CHECK(st.resource_calls == 1);
    WF_CHECK(strcmp(sc.session.refresh_token, "refresh2") == 0);

    WF_CHECK(wf_auth_client_query(sc.ac, "com.atproto.repo.describeRepo", NULL,
                                  &out) == WF_ERR_STATE);
    WF_CHECK(st.resource_calls == 1);
    WF_CHECK(st.token_calls == 1);

    saved.fail = 0;
    WF_CHECK(wf_auth_client_query(sc.ac, "com.atproto.repo.describeRepo", NULL,
                                  &out) == WF_OK);
    WF_CHECK(strstr(saved.stored, "refresh2") != NULL);
    WF_CHECK(st.token_calls == 1);
    wf_response_free(&out);
    scenario_free(&sc);
}

/* The same transparent refresh applies to procedures. */
static void test_refresh_on_401_procedure(void) {
    fake_state st = {0};
    scenario sc;
    scenario_init(&sc, &st);

    wf_response out = {0};
    wf_status s = wf_auth_client_procedure(
        sc.ac, "com.atproto.repo.createRecord", "{}", &out);

    WF_CHECK(s == WF_OK);
    WF_CHECK(st.resource_calls == 2);
    WF_CHECK(st.token_calls == 1);

    wf_response_free(&out);
    scenario_free(&sc);
}

/* wf_auth_client_ensure_valid refreshes only when missing/expired, and leaves
 * a still-valid token untouched (no network). */
static void test_ensure_valid(void) {
    /* Valid token: no network, token unchanged. */
    {
        fake_state st = {0};
        scenario sc;
        scenario_init(&sc, &st);
        wf_status s = wf_auth_client_ensure_valid(sc.ac);
        WF_CHECK(s == WF_OK);
        WF_CHECK(st.token_calls == 0);
        WF_CHECK(strcmp(sc.session.access_token, "OLDTOKEN") == 0);
        scenario_free(&sc);
    }

    /* Expired token: refresh in place. */
    {
        fake_state st = {0};
        scenario sc;
        scenario_init(&sc, &st);
        sc.session.expires_at = 1000000000; /* firmly in the past */
        wf_status s = wf_auth_client_ensure_valid(sc.ac);
        WF_CHECK(s == WF_OK);
        WF_CHECK(st.token_calls == 1);
        WF_CHECK(strcmp(sc.session.access_token, "NEWTOKEN") == 0);
        scenario_free(&sc);
    }

    /* Missing token and no refresh token: cannot refresh. */
    {
        fake_state st = {0};
        scenario sc;
        scenario_init(&sc, &st);
        free(sc.session.access_token);
        sc.session.access_token = NULL;
        free(sc.session.refresh_token);
        sc.session.refresh_token = NULL;
        wf_status s = wf_auth_client_ensure_valid(sc.ac);
        WF_CHECK(s == WF_ERR_AUTH);
        scenario_free(&sc);
    }
}

/* A proxied service call (chat.bsky.*) carries the client's atproto-proxy
 * identifier on the request that reaches the PDS, so the PDS can forward it.
 * Without a proxy set, no such header is sent. */
static void test_proxy_header_on_chat_query(void) {
    {
        fake_state st = {0};
        scenario sc;
        wf_response out = {0};

        scenario_init(&sc, &st);
        WF_CHECK(wf_xrpc_client_set_proxy(
                     sc.client, "did:web:api.bsky.chat#bsky_chat") == WF_OK);
        WF_CHECK(wf_auth_client_query(sc.ac, "chat.bsky.convo.listConvos", NULL,
                                      &out) == WF_OK);
        WF_CHECK(st.saw_proxy == 1);
        WF_CHECK(strcmp(st.observed_proxy, "did:web:api.bsky.chat#bsky_chat") ==
                 0);
        wf_response_free(&out);
        scenario_free(&sc);
    }
    {
        fake_state st = {0};
        scenario sc;
        wf_response out = {0};

        scenario_init(&sc, &st);
        WF_CHECK(wf_auth_client_query(sc.ac, "chat.bsky.convo.listConvos", NULL,
                                      &out) == WF_OK);
        WF_CHECK(st.saw_proxy == 0);
        wf_response_free(&out);
        scenario_free(&sc);
    }
}

static void test_moved_account_is_signed_out(void) {
    for (int by_401 = 0; by_401 < 2; by_401++) {
        fake_state st = {0};
        st.moved = 1;
        scenario sc;
        scenario_init(&sc, &st);
        if (by_401) {
            wf_response out = {0};
            WF_CHECK(wf_auth_client_query(sc.ac,
                                          "com.atproto.repo.describeRepo", NULL,
                                          &out) == WF_ERR_AUTH);
            WF_CHECK(out.status == 401);
            wf_response_free(&out);
        } else {
            sc.session.expires_at = 1000000000;
            WF_CHECK(wf_auth_client_ensure_valid(sc.ac) == WF_ERR_AUTH);
        }
        WF_CHECK(st.token_calls == 0);
        WF_CHECK(strcmp(sc.session.refresh_token, "refresh") == 0);
        scenario_free(&sc);
    }
}

static void test_another_servers_metadata_is_refused(void) {
    fake_state st = {0};
    scenario sc;
    scenario_init(&sc, &st);
    sc.server.issuer = "https://other.example";
    sc.session.expires_at = 1000000000;
    WF_CHECK(wf_auth_client_ensure_valid(sc.ac) == WF_ERR_INVALID_ARG);
    WF_CHECK(st.token_calls == 0);
    scenario_free(&sc);
}

static void test_refused_lookup_is_not_signed_out(void) {
    fake_state st = {0};
    st.did_unauthorised = 1;
    scenario sc;
    scenario_init(&sc, &st);
    sc.session.expires_at = 1000000000;
    wf_status s = wf_auth_client_ensure_valid(sc.ac);
    WF_CHECK(s != WF_OK && s != WF_ERR_AUTH);
    WF_CHECK(st.token_calls == 0);
    scenario_free(&sc);
}

static void test_bad_metadata_is_not_signed_out(void) {
    fake_state st = {0};
    st.bad_metadata = 1;
    scenario sc;
    scenario_init(&sc, &st);
    sc.session.expires_at = 1000000000;
    wf_status s = wf_auth_client_ensure_valid(sc.ac);
    WF_CHECK(s != WF_OK && s != WF_ERR_AUTH);
    WF_CHECK(st.token_calls == 0);
    scenario_free(&sc);
}

#define GRANT "\"sub\":\"did:plc:alice\",\"refresh_token\":\"rotated\""

/* A reply that cannot be used may still hold the only live refresh token. */
static void test_unusable_reply_keeps_rotated_token(void) {
    static const char *const replies[] = {
        "{\"access_token\":\"A\",\"token_type\":\"DPoP\"," GRANT "}",
        "{\"access_token\":\"A\",\"token_type\":\"Bearer\","
        "\"scope\":\"atproto\"," GRANT "}",
        "{\"access_token\":\"A\",\"token_type\":\"DPoP\","
        "\"scope\":\"atproto\",\"expires_in\":-1," GRANT "}",
        "{\"scope\":\"atproto\",\"refresh_token\":\"rotated\"}",
    };
    for (size_t i = 0; i < sizeof(replies) / sizeof(replies[0]); i++) {
        fake_state st = {0};
        store saved = {0};
        st.odd_reply = replies[i];
        scenario sc;
        scenario_init(&sc, &st);
        wf_auth_client_set_persist(sc.ac, store_session, &saved);
        sc.session.expires_at = 1000000000;

        WF_CHECK(wf_auth_client_ensure_valid(sc.ac) == WF_ERR_PARSE);
        WF_CHECK(strcmp(sc.session.refresh_token, "rotated") == 0);
        WF_CHECK(strcmp(sc.session.access_token, "OLDTOKEN") == 0);
        WF_CHECK(sc.session.expires_at == 1000000000);
        WF_CHECK(saved.calls == 1);
        WF_CHECK(strstr(saved.stored, "rotated") != NULL);

        WF_CHECK(wf_auth_client_ensure_valid(sc.ac) == WF_OK);
        WF_CHECK(strstr(st.last_form, "refresh_token=rotated") != NULL);
        scenario_free(&sc);
    }
}

static void test_refused_reply_keeps_nothing(void) {
    static const char *const replies[] = {
        "{\"access_token\":\"A\",\"token_type\":\"DPoP\","
        "\"scope\":\"atproto\",\"sub\":\"did:plc:bob\","
        "\"refresh_token\":\"rotated\"}",
        "{\"sub\":7,\"refresh_token\":\"rotated\"}",
        "{\"access_token\":\"A\",\"token_type\":\"DPoP\","
        "\"scope\":\"email\"," GRANT "}",
        "{\"sub\":\"did:plc:alice\",\"refresh_token\":\"\"}",
        "{\"refresh_token\":\"rotated\"",
    };
    for (size_t i = 0; i < sizeof(replies) / sizeof(replies[0]); i++) {
        fake_state st = {0};
        store saved = {0};
        st.odd_reply = replies[i];
        scenario sc;
        scenario_init(&sc, &st);
        wf_auth_client_set_persist(sc.ac, store_session, &saved);
        sc.session.expires_at = 1000000000;

        WF_CHECK(wf_auth_client_ensure_valid(sc.ac) == WF_ERR_PARSE);
        WF_CHECK(strcmp(sc.session.refresh_token, "refresh") == 0);
        WF_CHECK(saved.calls == 0);
        scenario_free(&sc);
    }
}

static void test_rotated_token_store_is_retried(void) {
    fake_state st = {0};
    store saved = {0};
    saved.fail = 1;
    st.odd_reply = "{" GRANT "}";
    scenario sc;
    scenario_init(&sc, &st);
    wf_auth_client_set_persist(sc.ac, store_session, &saved);
    sc.session.expires_at = 1000000000;

    WF_CHECK(wf_auth_client_ensure_valid(sc.ac) == WF_ERR_PARSE);
    WF_CHECK(wf_auth_client_ensure_valid(sc.ac) == WF_ERR_STATE);
    WF_CHECK(st.token_calls == 1);
    saved.fail = 0;
    WF_CHECK(wf_auth_client_ensure_valid(sc.ac) == WF_OK);
    WF_CHECK(st.token_calls == 2);
    scenario_free(&sc);
}

static void assertion_claims(const char *form, char *jti, size_t cap,
                             long *iat) {
    char jwt[1024], payload[PAYLOAD_MAX];
    const char *at;
    form_assertion(form, jwt, sizeof(jwt));
    proof_payload(jwt, payload);
    at = strstr(payload, "\"jti\":\"");
    jti[0] = '\0';
    if (at) {
        at += strlen("\"jti\":\"");
        snprintf(jti, cap, "%.*s", (int)strcspn(at, "\""), at);
    }
    *iat = proof_iat(jwt);
}

/* A private_key_jwt assertion is dated and single use, so each attempt needs
 * its own: after a nonce, and after a refusal for a wrong clock. */
static void test_each_attempt_has_a_fresh_assertion(void) {
    for (int wrong_clock = 0; wrong_clock < 2; wrong_clock++) {
        fake_state st = {0};
        scenario sc;
        scenario_init(&sc, &st);
        if (wrong_clock) {
            st.skew = 3600;
            st.check_assertion_iat = 1;
        } else {
            st.token_wants_nonce = 1;
        }
        wf_oauth_client_auth auth = {
            .client_id = "https://app.example/client.json",
            .authorization_server_issuer = "https://auth.example",
            .signing_key = sc.key,
            .key_id = "k1",
        };
        wf_oauth_token_response token = {0};
        WF_CHECK(wf_oauth_refresh_with_auth(
                     sc.client, "https://auth.example/token", sc.key, &auth,
                     "refresh", "did:plc:alice", &token) == WF_OK);
        WF_CHECK(st.form_count == 2);
        char first[128], second[128];
        long first_iat, second_iat;
        assertion_claims(st.forms[0], first, sizeof(first), &first_iat);
        assertion_claims(st.forms[1], second, sizeof(second), &second_iat);
        WF_CHECK(first[0] && second[0] && strcmp(first, second) != 0);
        if (wrong_clock) WF_CHECK(second_iat - first_iat > 3500);
        wf_oauth_token_response_free(&token);
        scenario_free(&sc);
    }
}

int main(void) {
    test_proxy_header_on_chat_query();
    test_refresh_on_401();
    test_dpop_nonce_retry();
    test_dpop_scheme_and_ath();
    test_unchanged_nonce_still_refreshes();
    test_nonce_is_kept_between_calls();
    test_query_params_url();
    test_refresh_failure_propagates();
    test_refresh_on_401_procedure();
    test_ensure_valid();
    test_issuer_check_failure_keeps_refresh_token();
    test_omitted_refresh_token_is_kept();
    test_clock_skew_on_resource();
    test_clock_skew_on_refresh();
    test_clock_small_difference_is_ignored();
    test_clock_learnt_during_refresh();
    test_rotation_is_persisted();
    test_persist_failure();
    test_moved_account_is_signed_out();
    test_bad_metadata_is_not_signed_out();
    test_refused_lookup_is_not_signed_out();
    test_another_servers_metadata_is_refused();
    test_unusable_reply_keeps_rotated_token();
    test_refused_reply_keeps_nothing();
    test_rotated_token_store_is_retried();
    test_each_attempt_has_a_fresh_assertion();
    WF_TEST_SUMMARY();
}
