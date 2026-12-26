/*
 * test_oauth_signin.c -- console sign-in end to end against a mock identity,
 * data and authorization server. No network is used.
 */

#include "test.h"
#include "../src/agent/_agent_struct.h"
#include "wolfram/agent.h"
#include "wolfram/auth_client.h"
#include "wolfram/crypto.h"
#include "wolfram/identity.h"
#include "wolfram/oauth.h"
#include "wolfram/server_typed.h"
#include "wolfram/xrpc.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define CLIENT_ID "https://app.example/client.json"
#define REDIRECT "https://app.example/callback"

typedef struct {
    /* How the fake world misbehaves. */
    int handle_unclaimed;
    int handle_not_primary;
    /* Only the pushed request and token replies carry the server's clock. */
    int date_on_posts_only;
    const char *token_sub; /* NULL: the account that was asked for */
    const char *granted;   /* the token's scope; NULL: "atproto" */
    long skew;
    /* What it saw. */
    int par_calls;
    int token_calls;
    int revoke_calls;
    int saw_login_hint;
    char response_mode[16];
    int saw_dpop_on_all;
    int verifier_matched;
    char challenge[64];
    char par_scope[256];
    char revoked[64];
    /* XRPC calls made on the signed-in session. */
    int xrpc_calls;
    int expire_next; /* refuse the next one as an expired token */
    int persisted;
    int refuse_refresh;
    int break_refresh;
    int moved; /* the DID document now names another PDS */
    /* The PDS now names another authorization server. */
    int auth_moved;
    char xrpc_method[8];
    char xrpc_url[256];
    char xrpc_authorization[64];
    char xrpc_proxy[64];
    size_t xrpc_body_len;
} world;

/* One form field, percent-decoded. */
static int form_get(const char *body, size_t len, const char *name, char *out,
                    size_t cap) {
    size_t name_len = strlen(name), i = 0, n = 0;
    while (i < len) {
        size_t end = i;
        while (end < len && body[end] != '&') end++;
        if (end - i > name_len && memcmp(body + i, name, name_len) == 0 &&
            body[i + name_len] == '=') {
            for (size_t j = i + name_len + 1; j < end && n + 1 < cap; j++) {
                if (body[j] == '%' && j + 2 < end) {
                    char hex[3] = {body[j + 1], body[j + 2], 0};
                    out[n++] = (char)strtol(hex, NULL, 16);
                    j += 2;
                } else {
                    out[n++] = body[j];
                }
            }
            out[n] = '\0';
            return 1;
        }
        i = end + 1;
    }
    out[0] = '\0';
    return 0;
}

static wf_status reply(wf_response *out, long status, const char *body) {
    out->status = status;
    out->body = strdup(body);
    out->body_len = strlen(body);
    return status < 300 ? WF_OK : WF_ERR_HTTP;
}

static wf_status handler(void *ud, const char *method, const char *url,
                         const char *content_type, const char *body,
                         size_t body_len, const wf_http_header *headers,
                         size_t header_count, wf_response *out) {
    world *w = ud;
    char value[512];
    int has_dpop = 0;
    (void)content_type;
    if (w->skew && (!w->date_on_posts_only || body_len))
        out->server_date = (unsigned long)(time(NULL) + w->skew);
    for (size_t i = 0; i < header_count; i++)
        if (strcmp(headers[i].name, "DPoP") == 0) has_dpop = 1;

    if (strstr(url, "/xrpc/")) {
        w->xrpc_calls++;
        w->saw_dpop_on_all = w->saw_dpop_on_all && has_dpop;
        w->xrpc_authorization[0] = w->xrpc_proxy[0] = '\0';
        for (size_t i = 0; i < header_count; i++) {
            if (strcmp(headers[i].name, "Authorization") == 0)
                snprintf(w->xrpc_authorization, sizeof(w->xrpc_authorization),
                         "%s", headers[i].value);
            if (strcmp(headers[i].name, "atproto-proxy") == 0)
                snprintf(w->xrpc_proxy, sizeof(w->xrpc_proxy), "%s",
                         headers[i].value);
        }
        snprintf(w->xrpc_method, sizeof(w->xrpc_method), "%s", method);
        snprintf(w->xrpc_url, sizeof(w->xrpc_url), "%s", url);
        w->xrpc_body_len = body_len;
        if (strstr(url, "getServiceAuth"))
            return reply(out, 200, "{\"token\":\"SERVICE\"}");
        if (w->expire_next) {
            w->expire_next = 0;
            return reply(out, 401, "{\"error\":\"invalid_token\"}");
        }
        return reply(out, 200, "{}");
    }

    if (strstr(url, "/.well-known/atproto-did"))
        return reply(out, 200, "did:plc:alice\n");
    if (strstr(url, "plc.directory") && w->moved)
        return reply(out, 200,
                     "{\"id\":\"did:plc:alice\",\"alsoKnownAs\":[\"at://"
                     "alice.example\"],"
                     "\"service\":[{\"id\":\"#atproto_pds\",\"type\":"
                     "\"AtprotoPersonalDataServer\",\"serviceEndpoint\":"
                     "\"https://new-pds.example\"}]}");
    if (strstr(url, "plc.directory") && w->handle_not_primary)
        return reply(
            out, 200,
            "{\"id\":\"did:plc:alice\",\"alsoKnownAs\":[\"at://new.example\","
            "\"at://alice.example\"],\"service\":[{\"id\":\"#atproto_pds\","
            "\"type\":\"AtprotoPersonalDataServer\",\"serviceEndpoint\":"
            "\"https://pds.example\"}]}");
    if (strstr(url, "plc.directory"))
        return reply(
            out, 200,
            w->handle_unclaimed
                ? "{\"id\":\"did:plc:alice\",\"alsoKnownAs\":[\"at://"
                  "mallory.example\"],\"service\":[{\"id\":\"#atproto_pds\","
                  "\"type\":\"AtprotoPersonalDataServer\",\"serviceEndpoint\":"
                  "\"https://pds.example\"}]}"
                : "{\"id\":\"did:plc:alice\",\"alsoKnownAs\":[\"at://"
                  "alice.example\"],\"service\":[{\"id\":\"#atproto_pds\","
                  "\"type\":\"AtprotoPersonalDataServer\",\"serviceEndpoint\":"
                  "\"https://pds.example\"}]}");
    if (strstr(url, "oauth-protected-resource") && w->auth_moved)
        return reply(out, 200,
                     "{\"resource\":\"https://pds.example\","
                     "\"authorization_servers\":"
                     "[\"https://auth2.example\"]}");
    if (strstr(url, "oauth-protected-resource"))
        return reply(out, 200,
                     strstr(url, "new-pds.example")
                         ? "{\"resource\":\"https://new-pds.example\","
                           "\"authorization_servers\":"
                           "[\"https://auth.example\"]}"
                         : "{\"resource\":\"https://pds.example\","
                           "\"authorization_servers\":"
                           "[\"https://auth.example\"]}");
    if (strstr(url, "oauth-authorization-server") && w->auth_moved &&
        strstr(url, "auth2.example"))
        return reply(
            out, 200,
            "{\"issuer\":\"https://auth2.example\","
            "\"authorization_endpoint\":\"https://auth2.example/authorize\","
            "\"token_endpoint\":\"https://auth2.example/token\","
            "\"pushed_authorization_request_endpoint\":\"https://auth2.example/"
            "par\",\"response_types_supported\":[\"code\"],"
            "\"grant_types_supported\":[\"authorization_code\",\"refresh_"
            "token\"],\"code_challenge_methods_supported\":[\"S256\"],"
            "\"token_endpoint_auth_methods_supported\":[\"none\","
            "\"private_key_jwt\"],"
            "\"token_endpoint_auth_signing_alg_values_supported\":[\"ES256\"],"
            "\"scopes_supported\":[\"atproto\"],"
            "\"dpop_signing_alg_values_supported\":[\"ES256\"],"
            "\"authorization_response_iss_parameter_supported\":true,"
            "\"require_pushed_authorization_requests\":true,"
            "\"client_id_metadata_document_supported\":true}");
    if (strstr(url, "oauth-authorization-server"))
        return reply(
            out, 200,
            "{\"issuer\":\"https://auth.example\","
            "\"authorization_endpoint\":\"https://auth.example/authorize\","
            "\"token_endpoint\":\"https://auth.example/token\","
            "\"revocation_endpoint\":\"https://auth.example/revoke\","
            "\"pushed_authorization_request_endpoint\":\"https://auth.example/"
            "par\",\"response_types_supported\":[\"code\"],"
            "\"grant_types_supported\":[\"authorization_code\",\"refresh_"
            "token\"],\"code_challenge_methods_supported\":[\"S256\"],"
            "\"token_endpoint_auth_methods_supported\":[\"none\","
            "\"private_key_jwt\"],"
            "\"token_endpoint_auth_signing_alg_values_supported\":[\"ES256\"],"
            "\"scopes_supported\":[\"atproto\"],"
            "\"dpop_signing_alg_values_supported\":[\"ES256\"],"
            "\"response_modes_supported\":[\"query\",\"fragment\"],"
            "\"authorization_response_iss_parameter_supported\":true,"
            "\"require_pushed_authorization_requests\":true,"
            "\"client_id_metadata_document_supported\":true}");
    if (strcmp(url, CLIENT_ID) == 0)
        return reply(out, 200,
                     "{\"client_id\":\"" CLIENT_ID "\","
                     "\"application_type\":\"native\","
                     "\"scope\":\"atproto repo:app.bsky.feed.post\","
                     "\"redirect_uris\":[\"" REDIRECT "\"],"
                     "\"response_types\":[\"code\"],"
                     "\"grant_types\":[\"authorization_code\","
                     "\"refresh_token\"],"
                     "\"token_endpoint_auth_method\":\"none\","
                     "\"dpop_bound_access_tokens\":true}");
    w->saw_dpop_on_all = w->saw_dpop_on_all && has_dpop;
    if (strstr(url, "/par")) {
        if (++w->par_calls == 1) {
            out->dpop_nonce = strdup("nonce-1");
            return reply(out, 400, "{\"error\":\"use_dpop_nonce\"}");
        }
        form_get(body, body_len, "code_challenge", w->challenge,
                 sizeof(w->challenge));
        form_get(body, body_len, "scope", w->par_scope, sizeof(w->par_scope));
        form_get(body, body_len, "response_mode", w->response_mode,
                 sizeof(w->response_mode));
        form_get(body, body_len, "login_hint", value, sizeof(value));
        w->saw_login_hint = strcmp(value, "alice.example") == 0;
        return reply(out, 201,
                     "{\"request_uri\":\"urn:ietf:params:oauth:request_uri:x\","
                     "\"expires_in\":90}");
    }
    if (strstr(url, "/token")) {
        unsigned char digest[32];
        char *challenge = NULL;
        char token[768];
        w->token_calls++;
        if (w->break_refresh) return reply(out, 503, "{}");
        if (w->refuse_refresh)
            return reply(out, 400, "{\"error\":\"invalid_grant\"}");
        form_get(body, body_len, "code_verifier", value, sizeof(value));
        if (wf_crypto_sha256((const unsigned char *)value, strlen(value),
                             digest) == WF_OK &&
            wf_crypto_base64url_encode(digest, sizeof(digest), &challenge) ==
                WF_OK)
            w->verifier_matched = strcmp(challenge, w->challenge) == 0;
        free(challenge);
        snprintf(token, sizeof(token),
                 "{\"access_token\":\"ACCESS\",\"token_type\":\"DPoP\","
                 "\"sub\":\"%s\",\"scope\":\"%s\","
                 "\"refresh_token\":\"REFRESH\",\"expires_in\":3600}",
                 w->token_sub ? w->token_sub : "did:plc:alice",
                 w->granted ? w->granted : "atproto");
        return reply(out, 200, token);
    }
    if (strstr(url, "/revoke")) {
        w->revoke_calls++;
        form_get(body, body_len, "token", w->revoked, sizeof(w->revoked));
        return reply(out, 200, "{}");
    }
    return reply(out, 404, "{}");
}

static wf_status no_dns(void *userdata, const char *qname, char **out_did) {
    (void)userdata;
    (void)qname;
    (void)out_did;
    return WF_ERR_NOT_FOUND;
}

static wf_xrpc_client *start(world *w) {
    wf_xrpc_client *client = wf_xrpc_client_new("https://pds.example");
    wf_xrpc_set_handler(client, handler, w);
    w->saw_dpop_on_all = 1;
    wf_did_cache_clear();
    wf_oauth_clock_reset();
    return client;
}

static wf_status begin(wf_xrpc_client *client, const char *scope,
                       wf_oauth_signin *signin) {
    wf_oauth_signin_options options = {0};
    options.handle = "@Alice.Example";
    options.client_id = CLIENT_ID;
    options.scope = scope;
    return wf_oauth_signin_begin(client, &options, signin);
}

static wf_status complete(wf_xrpc_client *client, const wf_oauth_signin *signin,
                          const char *state, const char *issuer,
                          wf_oauth_authorization_complete_result *done) {
    wf_oauth_callback_params params = {0};
    params.state = state ? state : signin->state;
    params.code = "CODE";
    params.issuer = issuer;
    return wf_oauth_signin_complete(client, CLIENT_ID, NULL, &params,
                                    signin->state, signin->state_json,
                                    strlen(signin->state_json), done);
}

static void test_sign_in_refresh_and_out(void) {
    world w = {0};
    w.skew = 3600;
    wf_xrpc_client *client = start(&w);
    wf_oauth_signin signin = {0};
    wf_oauth_authorization_complete_result done = {0};

    WF_CHECK(begin(client, NULL, &signin) == WF_OK);
    if (!signin.state_json) {
        wf_xrpc_client_free(client);
        return;
    }
    WF_CHECK(strcmp(signin.handle, "alice.example") == 0);
    WF_CHECK(strcmp(signin.did, "did:plc:alice") == 0);
    WF_CHECK(signin.issuer &&
             strcmp(signin.issuer, "https://auth.example") == 0);
    WF_CHECK(w.par_calls == 2); /* the nonce retry */
    WF_CHECK(w.saw_login_hint);
    WF_CHECK(strcmp(w.response_mode, "query") == 0);
    WF_CHECK(strcmp(w.par_scope, "atproto repo:app.bsky.feed.post") == 0);
    WF_CHECK(signin.url_expires_in == 90);
    WF_CHECK(strncmp(signin.authorization_url,
                     "https://auth.example/authorize?client_id=", 41) == 0);
    WF_CHECK(wf_oauth_clock_offset() > 3500);

    WF_CHECK(complete(client, &signin, NULL, "https://auth.example", &done) ==
             WF_OK);
    WF_CHECK(w.verifier_matched);
    WF_CHECK(w.saw_dpop_on_all);
    WF_CHECK(done.session.subject &&
             strcmp(done.session.subject, "did:plc:alice") == 0);
    WF_CHECK(done.session.expires_at > (int64_t)time(NULL) + 3600 + 3500);
    WF_CHECK(done.session_json != NULL);

    WF_CHECK(wf_oauth_signout(client, CLIENT_ID, &done.session) == WF_OK);
    WF_CHECK(w.revoke_calls == 1);
    WF_CHECK(strcmp(w.revoked, "REFRESH") == 0);

    wf_oauth_authorization_complete_result_free(&done);
    wf_oauth_signin_free(&signin);
    wf_xrpc_client_free(client);
    wf_oauth_clock_reset();
}

static int allows(const char *granted, const char *required) {
    int allowed = 0;
    WF_CHECK(wf_oauth_scope_allows(granted, required, "did:plc:alice",
                                   &allowed) == WF_OK);
    return allowed;
}

/* The server here lists no "transition:" scope at all. What it grants is what
 * the caller is told, at sign-in and again after a refresh. */
static void test_granted_scope_is_not_what_was_asked(void) {
    static const char asked[] =
        "atproto include:app.bsky.authFullApp?aud=did:web:api.bsky.app%23"
        "bsky_appview";
    static const char expanded[] =
        "atproto repo:app.bsky.feed.post repo:app.bsky.feed.like";
    static const char narrower[] = "atproto repo:app.bsky.feed.post";
    world w = {0};
    w.granted = expanded;
    wf_xrpc_client *client = start(&w);
    wf_oauth_signin signin = {0};
    wf_oauth_authorization_complete_result done = {0};

    WF_CHECK(begin(client, asked, &signin) == WF_OK);
    if (!signin.state_json) {
        wf_xrpc_client_free(client);
        return;
    }
    WF_CHECK(strcmp(w.par_scope, asked) == 0);
    WF_CHECK(complete(client, &signin, NULL, "https://auth.example", &done) ==
             WF_OK);
    /* The set comes back as its permissions, with no "include:" left. */
    WF_CHECK(done.session.scope && strcmp(done.session.scope, expanded) == 0);
    WF_CHECK(done.session_json && strstr(done.session_json, expanded));
    WF_CHECK(done.session_json && !strstr(done.session_json, "include:"));
    if (done.session.scope) {
        WF_CHECK(allows(done.session.scope, "repo:app.bsky.feed.like"));
        WF_CHECK(!allows(done.session.scope, "repo:app.bsky.graph.follow"));
        int allowed = 1;
        WF_CHECK(wf_oauth_scope_allows(done.session.scope, asked + 8, NULL,
                                       &allowed) == WF_ERR_UNSUPPORTED);
        WF_CHECK(!allowed);
    }

    /* A refresh may grant less again; the session says so. */
    wf_oauth_resource_metadata resource = {0};
    wf_oauth_server_metadata server = {0};
    wf_oauth_client_auth auth = {0};
    auth.client_id = CLIENT_ID;
    w.granted = narrower;
    WF_CHECK(wf_oauth_discover(client, "https://pds.example", &resource,
                               &server) == WF_OK);
    WF_CHECK(wf_oauth_session_refresh(client, &server, &auth, &done.session,
                                      wf_oauth_now()) == WF_OK);
    WF_CHECK(done.session.scope && strcmp(done.session.scope, narrower) == 0);
    if (done.session.scope)
        WF_CHECK(!allows(done.session.scope, "repo:app.bsky.feed.like"));

    wf_oauth_resource_metadata_free(&resource);
    wf_oauth_server_metadata_free(&server);
    wf_oauth_authorization_complete_result_free(&done);
    wf_oauth_signin_free(&signin);
    wf_xrpc_client_free(client);
    wf_oauth_clock_reset();
}

/* The clock is first seen to be wrong on the push itself. */
static void test_clock_learnt_from_the_push(void) {
    world w = {0};
    w.skew = 3600;
    w.date_on_posts_only = 1;
    wf_xrpc_client *client = start(&w);
    wf_oauth_signin signin = {0};
    wf_oauth_authorization_complete_result done = {0};

    WF_CHECK(begin(client, NULL, &signin) == WF_OK);
    if (!signin.state_json) {
        wf_xrpc_client_free(client);
        return;
    }
    WF_CHECK(complete(client, &signin, NULL, "https://auth.example", &done) ==
             WF_OK);
    WF_CHECK(done.session.expires_at > (int64_t)time(NULL) + 3600 + 3500);
    wf_oauth_authorization_complete_result_free(&done);
    wf_oauth_signin_free(&signin);
    wf_xrpc_client_free(client);
    wf_oauth_clock_reset();
}

static void test_fragment_callback_on_request(void) {
    world w = {0};
    wf_xrpc_client *client = start(&w);
    wf_oauth_signin signin = {0};
    wf_oauth_signin_options options = {0};
    options.handle = "alice.example";
    options.client_id = CLIENT_ID;
    options.prefer_fragment = 1;
    WF_CHECK(wf_oauth_signin_begin(client, &options, &signin) == WF_OK);
    WF_CHECK(strcmp(w.response_mode, "fragment") == 0);
    wf_oauth_signin_free(&signin);
    wf_xrpc_client_free(client);
}

static void test_bad_callbacks_exchange_nothing(void) {
    world w = {0};
    wf_xrpc_client *client = start(&w);
    wf_oauth_signin signin = {0};
    wf_oauth_authorization_complete_result done = {0};

    WF_CHECK(begin(client, NULL, &signin) == WF_OK);
    if (!signin.state_json) {
        wf_xrpc_client_free(client);
        return;
    }
    WF_CHECK(complete(client, &signin, "forged", "https://auth.example",
                      &done) == WF_ERR_PARSE);
    wf_oauth_authorization_complete_result_free(&done);
    WF_CHECK(complete(client, &signin, NULL, "https://evil.example", &done) ==
             WF_ERR_PARSE);
    wf_oauth_authorization_complete_result_free(&done);
    WF_CHECK(complete(client, &signin, NULL, NULL, &done) == WF_ERR_PARSE);
    wf_oauth_authorization_complete_result_free(&done);
    WF_CHECK(w.token_calls == 0);
    wf_oauth_signin_free(&signin);
    wf_xrpc_client_free(client);
}

/* The person approving on the phone was signed in as someone else. */
static void test_wrong_account_is_refused_and_revoked(void) {
    world w = {0};
    w.token_sub = "did:plc:bob";
    wf_xrpc_client *client = start(&w);
    wf_oauth_signin signin = {0};
    wf_oauth_authorization_complete_result done = {0};

    WF_CHECK(begin(client, NULL, &signin) == WF_OK);
    if (!signin.state_json) {
        wf_xrpc_client_free(client);
        return;
    }
    WF_CHECK(complete(client, &signin, NULL, "https://auth.example", &done) ==
             WF_ERR_PERMISSION);
    WF_CHECK(done.session_json == NULL);
    WF_CHECK(w.revoke_calls == 1);
    WF_CHECK(strcmp(w.revoked, "REFRESH") == 0);
    wf_oauth_authorization_complete_result_free(&done);
    wf_oauth_signin_free(&signin);
    wf_xrpc_client_free(client);
}

/* At sign-in a second authorization server is a failed check, not a dead
 * session: there is none yet. */
static void test_server_changed_during_sign_in(void) {
    world w = {0};
    wf_xrpc_client *client = start(&w);
    wf_oauth_signin signin = {0};
    wf_oauth_authorization_complete_result done = {0};

    WF_CHECK(begin(client, NULL, &signin) == WF_OK);
    if (!signin.state_json) {
        wf_xrpc_client_free(client);
        return;
    }
    w.auth_moved = 1;
    WF_CHECK(complete(client, &signin, NULL, "https://auth.example", &done) ==
             WF_ERR_PARSE);
    WF_CHECK(done.session_json == NULL);
    WF_CHECK(w.revoke_calls == 1);
    wf_oauth_authorization_complete_result_free(&done);
    wf_oauth_signin_free(&signin);
    wf_xrpc_client_free(client);
}

static void test_refused_before_any_authorization(void) {
    world w = {0};
    wf_xrpc_client *client = start(&w);
    wf_oauth_signin signin = {0};
    wf_oauth_signin_options options = {0};

    WF_CHECK(begin(client, "atproto transition:generic", &signin) ==
             WF_ERR_INVALID_ARG);
    options.client_id = CLIENT_ID;
    options.handle = "did:plc:alice";
    WF_CHECK(wf_oauth_signin_begin(client, &options, &signin) ==
             WF_ERR_INVALID_ARG);
    w.handle_unclaimed = 1;
    WF_CHECK(begin(client, NULL, &signin) == WF_ERR_HANDLE_RESOLVE);
    w.handle_unclaimed = 0;
    w.handle_not_primary = 1;
    wf_did_cache_clear();
    WF_CHECK(begin(client, NULL, &signin) == WF_ERR_HANDLE_RESOLVE);
    WF_CHECK(w.par_calls == 0);
    WF_CHECK(signin.authorization_url == NULL);
    wf_xrpc_client_free(client);
}

static wf_status persist(void *userdata, const char *session_json) {
    world *w = userdata;
    (void)session_json;
    w->persisted++;
    return WF_OK;
}

static void test_agent_on_the_session(void) {
    world w = {0};
    wf_xrpc_client *client = start(&w);
    wf_oauth_signin signin = {0};
    wf_oauth_authorization_complete_result done = {0};
    wf_oauth_server_metadata server = {0};
    wf_oauth_client_auth client_auth = {CLIENT_ID, NULL, NULL, NULL};
    wf_response res = {0};
    wf_session_data data = {0};

    WF_CHECK(begin(client, NULL, &signin) == WF_OK);
    if (!signin.state_json ||
        complete(client, &signin, NULL, "https://auth.example", &done) !=
            WF_OK) {
        wf_xrpc_client_free(client);
        return;
    }
    WF_CHECK(wf_oauth_server_metadata_get(client, done.session.issuer,
                                          &server) == WF_OK);
    wf_auth_client *auth =
        wf_auth_client_new(client, &done.session, &server, &client_auth);
    wf_auth_client_set_persist(auth, persist, &w);
    wf_agent *agent = wf_agent_new("https://entry.example");
    wf_xrpc_client *data_client = wf_agent_get_xrpc_client(agent);
    wf_xrpc_set_handler(data_client, handler, &w);

    WF_CHECK(wf_agent_set_oauth(agent, auth, "alice.example") == WF_OK);
    WF_CHECK(strcmp(wf_agent_get_did(agent), "did:plc:alice") == 0);
    WF_CHECK(strcmp(wf_agent_get_handle(agent), "alice.example") == 0);
    WF_CHECK(wf_agent_get_session_data(agent, &data) == WF_ERR_STATE);

    WF_CHECK(wf_agent_query_via(agent, "did:web:api.example#bsky_appview",
                                "app.bsky.actor.getProfile", NULL, 0,
                                &res) == WF_OK);
    wf_response_free(&res);
    WF_CHECK(strcmp(w.xrpc_url,
                    "https://pds.example/xrpc/app.bsky.actor.getProfile") == 0);
    WF_CHECK(strcmp(w.xrpc_authorization, "DPoP ACCESS") == 0);
    WF_CHECK(strcmp(w.xrpc_proxy, "did:web:api.example#bsky_appview") == 0);

    WF_CHECK(wf_agent_procedure_via(agent, NULL, "com.example.ping", NULL,
                                    &res) == WF_OK);
    wf_response_free(&res);
    WF_CHECK(strcmp(w.xrpc_method, "POST") == 0);
    WF_CHECK(w.xrpc_body_len == 0);
    WF_CHECK(w.xrpc_proxy[0] == '\0');

    /* A blob with a NUL in it goes whole, and to the PDS even when the
     * session's calls are proxied. */
    wf_xrpc_client_set_proxy(data_client, "did:web:api.example#bsky_appview");
    WF_CHECK(wf_agent_upload_blob(agent, "a\0b", 3, "image/png", &res) ==
             WF_OK);
    wf_response_free(&res);
    WF_CHECK(w.xrpc_body_len == 3);
    WF_CHECK(strcmp(w.xrpc_authorization, "DPoP ACCESS") == 0);
    WF_CHECK(w.xrpc_proxy[0] == '\0');
    wf_xrpc_client_set_proxy(data_client, NULL);

    /* An expired token is refreshed, stored and the call repeated. */
    int calls = w.xrpc_calls, tokens = w.token_calls;
    w.expire_next = 1;
    WF_CHECK(wf_xrpc_query(data_client, "com.example.get", "a=1", &res) ==
             WF_OK);
    wf_response_free(&res);
    WF_CHECK(w.xrpc_calls == calls + 2);
    WF_CHECK(w.token_calls == tokens + 1);
    WF_CHECK(w.persisted == 1);

    /* The chat client is made later and runs on the session too. */
    WF_CHECK(wf_agent_chat_service_resolve(agent) == WF_OK);
    if (agent->chat_client) {
        wf_xrpc_set_handler(agent->chat_client, handler, &w);
        WF_CHECK(wf_xrpc_query(agent->chat_client, "chat.bsky.convo.listConvos",
                               NULL, &res) == WF_OK);
        wf_response_free(&res);
        WF_CHECK(strcmp(w.xrpc_authorization, "DPoP ACCESS") == 0);
        WF_CHECK(strstr(w.xrpc_proxy, "#bsky_chat") != NULL);
    }

    wf_xrpc_pending *pending = NULL;
    WF_CHECK(wf_xrpc_query_async(data_client, "com.example.get", NULL,
                                 &pending) == WF_ERR_STATE);

    /* The token goes to the account's PDS and nowhere else. */
    calls = w.xrpc_calls;
    wf_xrpc_client_set_base_url(data_client, "https://pds.example.evil");
    WF_CHECK(wf_xrpc_query(data_client, "com.example.get", NULL, &res) ==
             WF_ERR_PERMISSION);
    wf_response_free(&res);
    WF_CHECK(w.xrpc_calls == calls);
    wf_xrpc_client_set_base_url(data_client, "https://pds.example");

    /* A service client keeps its own token, not the session. */
    wf_xrpc_client *service = NULL;
    WF_CHECK(wf_agent_service_client_new(agent, "did:web:other.example",
                                         "https://other.example", NULL, 0,
                                         &service) != WF_ERR_PERMISSION);
    if (service) {
        wf_xrpc_set_handler(service, handler, &w);
        WF_CHECK(wf_xrpc_query(service, "com.example.get", NULL, &res) ==
                 WF_OK);
        wf_response_free(&res);
        WF_CHECK(strcmp(w.xrpc_authorization, "Bearer SERVICE") == 0);
        wf_xrpc_client_free(service);
    }

    /* A rejected session is reported as one. */
    w.expire_next = 1;
    w.refuse_refresh = 1;
    WF_CHECK(wf_xrpc_query(data_client, "com.example.get", NULL, &res) ==
             WF_ERR_AUTH);
    WF_CHECK(res.status == 401);
    wf_response_free(&res);
    w.refuse_refresh = 0;

    /* A token server that is merely broken does not end the session. */
    w.expire_next = 1;
    w.break_refresh = 1;
    WF_CHECK(wf_xrpc_query(data_client, "com.example.get", NULL, &res) ==
             WF_ERR_HTTP);
    WF_CHECK(res.status == 0);
    wf_response_free(&res);
    w.break_refresh = 0;

    /* The account has moved: the refresh finds it and the call follows. */
    w.expire_next = 1;
    w.moved = 1;
    WF_CHECK(wf_xrpc_query(data_client, "com.example.get", NULL, &res) ==
             WF_OK);
    wf_response_free(&res);
    WF_CHECK(strcmp(w.xrpc_url,
                    "https://new-pds.example/xrpc/com.example.get") == 0);
    WF_CHECK(wf_xrpc_query(data_client, "com.example.get", NULL, &res) ==
             WF_OK);
    wf_response_free(&res);
    WF_CHECK(strcmp(w.xrpc_url,
                    "https://new-pds.example/xrpc/com.example.get") == 0);

    /* Another sign-in takes over from the session. */
    WF_CHECK(wf_agent_set_bearer(agent, "BEARER", "alice.example",
                                 "did:plc:alice") == WF_OK);
    char *base = wf_xrpc_get_base_url(data_client);
    WF_CHECK(base && strcmp(base, "https://entry.example") == 0);
    free(base);
    WF_CHECK(agent->chat_client == NULL);
    WF_CHECK(wf_xrpc_query(data_client, "com.example.get", NULL, &res) ==
             WF_OK);
    wf_response_free(&res);
    WF_CHECK(strcmp(w.xrpc_authorization, "Bearer BEARER") == 0);

    wf_agent_free(agent);
    wf_auth_client_free(auth);
    wf_oauth_server_metadata_free(&server);
    wf_oauth_authorization_complete_result_free(&done);
    wf_oauth_signin_free(&signin);
    wf_xrpc_client_free(client);
}

int main(void) {
    wf_handle_set_dns_txt_resolver(no_dns, NULL);
    test_sign_in_refresh_and_out();
    test_granted_scope_is_not_what_was_asked();
    test_clock_learnt_from_the_push();
    test_fragment_callback_on_request();
    test_bad_callbacks_exchange_nothing();
    test_wrong_account_is_refused_and_revoked();
    test_server_changed_during_sign_in();
    test_refused_before_any_authorization();
    test_agent_on_the_session();
    WF_TEST_SUMMARY();
}
