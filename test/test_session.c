/**
 * test_session.c — unit tests for the session module.
 *
 * Tests the lifecycle and argument validation that can be done
 * without a live PDS. Login and refresh are checked offline through the
 * client's test handler (wf_xrpc_set_handler), which replies with a canned
 * status and body and never opens a connection. Get and delete are left as
 * integration tests.
 */

#include "wolfram/failure.h"
#include "wolfram/session.h"
#include "test.h"

#include <assert.h>
#include <stdlib.h>
#include <string.h>

static void test_session_create_free(void) {
    wf_session *session = wf_session_new("https://eurosky.social");
    assert(session != NULL);
    assert(wf_session_has_session(session) == 0);
    assert(session->has_session == 0);
    wf_session_free(session);
}

static void test_session_free_null(void) {
    /* Should not crash */
    wf_session_free(NULL);
}

static void test_session_new_null_url(void) {
    wf_session *session = wf_session_new(NULL);
    assert(session == NULL);
    (void)session;
}

static void test_session_new_empty_url(void) {
    wf_session *session = wf_session_new("");
    assert(session == NULL);
    (void)session;
}

static void test_session_login_null_args(void) {
    wf_session *session = wf_session_new("https://eurosky.social");
    assert(session != NULL);

    assert(wf_session_login(session, NULL, "pass") == WF_ERR_INVALID_ARG);
    assert(wf_session_login(session, "user", NULL) == WF_ERR_INVALID_ARG);
    assert(wf_session_login(NULL, "user", "pass") == WF_ERR_INVALID_ARG);
    assert(wf_session_has_session(session) == 0);

    wf_session_free(session);
}

static void test_session_refresh_no_session(void) {
    wf_session *session = wf_session_new("https://eurosky.social");
    assert(session != NULL);

    assert(wf_session_refresh(session) == WF_ERR_INVALID_ARG);
    assert(wf_session_refresh(NULL) == WF_ERR_INVALID_ARG);

    wf_session_free(session);
}

static void test_session_resume_invalid_data(void) {
    wf_session *session = wf_session_new("https://eurosky.social");
    wf_session_data data = {0};
    assert(session != NULL);
    (void)data;

    assert(wf_session_resume(NULL, &data) == WF_ERR_INVALID_ARG);
    assert(wf_session_resume(session, NULL) == WF_ERR_INVALID_ARG);
    assert(wf_session_resume(session, &data) == WF_ERR_INVALID_ARG);
    assert(wf_session_has_session(session) == 0);
    wf_session_free(session);
}

static void test_session_get_no_session(void) {
    wf_session *session = wf_session_new("https://eurosky.social");
    assert(session != NULL);

    assert(wf_session_get(session) == WF_ERR_INVALID_ARG);
    assert(wf_session_get(NULL) == WF_ERR_INVALID_ARG);

    wf_session_free(session);
}

static void test_session_delete_no_session(void) {
    wf_session *session = wf_session_new("https://eurosky.social");
    assert(session != NULL);

    assert(wf_session_delete(session) == WF_ERR_INVALID_ARG);
    assert(wf_session_delete(NULL) == WF_ERR_INVALID_ARG);

    wf_session_free(session);
}

static void test_session_has_session_null(void) {
    assert(wf_session_has_session(NULL) == 0);
}

static void free_data(wf_session_data *d) {
    free(d->access_jwt);
    free(d->refresh_jwt);
    free(d->handle);
    free(d->did);
    free(d->pds_url);
}

static void test_session_data_json_roundtrip(void) {
    wf_session_data in = {0};
    in.access_jwt = "acc";
    in.refresh_jwt = "ref";
    in.handle = "alice.example.com";
    in.did = "did:plc:abc";
    in.pds_url = "https://pds.example.com";

    char *json = NULL;
    assert(wf_session_data_to_json(&in, &json) == WF_OK);
    assert(json && !strchr(json, '\n'));

    wf_session_data out;
    assert(wf_session_data_from_json(json, strlen(json), &out) == WF_OK);
    assert(strcmp(out.access_jwt, "acc") == 0);
    assert(strcmp(out.refresh_jwt, "ref") == 0);
    assert(strcmp(out.handle, "alice.example.com") == 0);
    assert(strcmp(out.did, "did:plc:abc") == 0);
    assert(strcmp(out.pds_url, "https://pds.example.com") == 0);
    free_data(&out);
    free(json);

    in.pds_url = NULL;
    assert(wf_session_data_to_json(&in, &json) == WF_OK);
    assert(wf_session_data_from_json(json, strlen(json), &out) == WF_OK);
    assert(out.pds_url == NULL);
    free_data(&out);
    free(json);
}

static void test_session_data_json_rejects_bad_input(void) {
    wf_session_data out;
    char *json = NULL;
    wf_session_data in = {0};

    assert(wf_session_data_to_json(&in, &json) == WF_ERR_INVALID_ARG);
    assert(wf_session_data_to_json(NULL, &json) == WF_ERR_INVALID_ARG);
    assert(wf_session_data_from_json(NULL, 0, &out) == WF_ERR_INVALID_ARG);
    assert(wf_session_data_from_json("not json", 8, &out) == WF_ERR_PARSE);
    assert(out.access_jwt == NULL);
    const char *missing =
        "{\"accessJwt\":\"a\",\"handle\":\"h\",\"did\":\"d\"}";
    assert(wf_session_data_from_json(missing, strlen(missing), &out) ==
           WF_ERR_PARSE);
    const char *badpds =
        "{\"accessJwt\":\"a\",\"refreshJwt\":\"r\",\"handle\":\"h\","
        "\"did\":\"d\",\"pdsUrl\":5}";
    assert(wf_session_data_from_json(badpds, strlen(badpds), &out) ==
           WF_ERR_PARSE);
    assert(out.pds_url == NULL);
}

/* ── login and refresh status mapping (offline) ─────────────── */

/* One canned reply for the client's test handler: a transport failure when
 * `transport` is not WF_OK, otherwise an HTTP reply with `status` and `body`.
 */
struct session_reply {
    wf_status transport;
    long status;
    const char *body;
};

static struct session_reply session_reply_next;

static wf_status session_reply_handler(void *userdata, const char *method,
                                       const char *url,
                                       const char *content_type,
                                       const char *body, size_t body_len,
                                       const wf_http_header *headers,
                                       size_t header_count, wf_response *out) {
    const struct session_reply *r = (const struct session_reply *)userdata;
    (void)method;
    (void)url;
    (void)content_type;
    (void)body;
    (void)body_len;
    (void)headers;
    (void)header_count;
    if (r->transport != WF_OK) return r->transport;
    out->status = r->status;
    if (r->body) {
        out->body = strdup(r->body);
        out->body_len = strlen(r->body);
    }
    return (r->status >= 200 && r->status < 300) ? WF_OK : WF_ERR_HTTP;
}

static wf_session *session_with_reply(wf_status transport, long status,
                                      const char *body) {
    wf_session *session = wf_session_new("https://pds.example.com");
    assert(session != NULL);
    session_reply_next.transport = transport;
    session_reply_next.status = status;
    session_reply_next.body = body;
    wf_xrpc_set_handler(session->client, session_reply_handler,
                        &session_reply_next);
    return session;
}

static wf_session *logged_in_session_with_reply(wf_status transport,
                                                long status, const char *body) {
    wf_session *session = session_with_reply(transport, status, body);
    session->data.access_jwt = strdup("acc");
    session->data.refresh_jwt = strdup("ref");
    session->data.handle = strdup("alice.example.com");
    session->data.did = strdup("did:plc:abc");
    session->has_session = 1;
    return session;
}

static void test_session_login_success_records_200(void) {
    wf_session *session =
        session_with_reply(WF_OK, 200,
                           "{\"accessJwt\":\"a\",\"refreshJwt\":\"r\","
                           "\"handle\":\"alice.example.com\","
                           "\"did\":\"did:plc:abc\"}");
    wf_status st = wf_session_login(session, "alice.example.com", "pw");
    assert(st == WF_OK);
    assert(wf_session_has_session(session) == 1);
    assert(wf_session_last_http_status(session) == 200);
    assert(wf_session_last_xrpc_error(session) == NULL);
    wf_session_free(session);
}

static void test_session_login_refusals(void) {
    wf_session *session;
    wf_status st;

    /* 401: wrong password or identifier. */
    session = session_with_reply(WF_OK, 401,
                                 "{\"error\":\"AuthenticationRequired\"}");
    st = wf_session_login(session, "alice", "bad");
    assert(st == WF_ERR_AUTH);
    assert(wf_session_last_http_status(session) == 401);
    assert(strcmp(wf_session_last_xrpc_error(session),
                  "AuthenticationRequired") == 0);
    wf_session_free(session);

    /* 400 AuthFactorTokenRequired: the 2FA prompt. It is an auth outcome, not
     * an XRPC error, and the name stays available. */
    session = session_with_reply(
        WF_OK, 400,
        "{\"error\":\"AuthFactorTokenRequired\","
        "\"message\":\"Email-based authentication factor is required\"}");
    st = wf_session_login(session, "alice", "pw");
    assert(st == WF_ERR_AUTH);
    assert(wf_session_last_http_status(session) == 400);
    assert(strcmp(wf_session_last_xrpc_error(session),
                  "AuthFactorTokenRequired") == 0);
    /* The client's last error keeps the server's message, as before. */
    assert(strcmp(wf_xrpc_last_error(session->client),
                  "Email-based authentication factor is required") == 0);
    wf_session_free(session);

    /* 403 with an authentication error name is an auth outcome too. */
    session = session_with_reply(WF_OK, 403, "{\"error\":\"InvalidToken\"}");
    st = wf_session_login(session, "alice", "pw");
    assert(st == WF_ERR_AUTH);
    assert(wf_session_last_http_status(session) == 403);
    wf_session_free(session);

    /* 403 without one is a refusal the service made for another reason. */
    session = session_with_reply(WF_OK, 403, "{\"error\":\"Forbidden\"}");
    st = wf_session_login(session, "alice", "pw");
    assert(st == WF_ERR_HTTP);
    assert(wf_session_last_http_status(session) == 403);
    wf_session_free(session);

    /* 400 with no authentication error is a bad request, not an auth outcome.
     */
    session = session_with_reply(WF_OK, 400, "{\"error\":\"InvalidRequest\"}");
    st = wf_session_login(session, "alice", "pw");
    assert(st == WF_ERR_HTTP);
    assert(wf_session_last_http_status(session) == 400);
    wf_session_free(session);

    /* 429: the service is rate-limiting logins. */
    session =
        session_with_reply(WF_OK, 429, "{\"error\":\"RateLimitExceeded\"}");
    st = wf_session_login(session, "alice", "pw");
    assert(st == WF_ERR_RATE_LIMIT);
    assert(wf_session_last_http_status(session) == 429);
    wf_session_free(session);
}

static void test_session_login_server_errors(void) {
    wf_session *session;
    wf_status st;

    /* 5xx stays WF_ERR_HTTP with the status kept, so it is not read as a
     * refusal or as a network failure. */
    session =
        session_with_reply(WF_OK, 500, "{\"error\":\"InternalServerError\"}");
    st = wf_session_login(session, "alice", "pw");
    assert(st == WF_ERR_HTTP);
    assert(wf_session_last_http_status(session) == 500);
    assert(strcmp(wf_session_last_xrpc_error(session), "InternalServerError") ==
           0);
    assert(wf_failure_classify(st, wf_session_last_http_status(session),
                               wf_session_last_xrpc_error(session)) ==
           WF_FAIL_SERVER);
    wf_session_free(session);

    /* A 503 with no body has no error name, and still classifies as server. */
    session = session_with_reply(WF_OK, 503, NULL);
    st = wf_session_login(session, "alice", "pw");
    assert(st == WF_ERR_HTTP);
    assert(wf_session_last_http_status(session) == 503);
    assert(wf_session_last_xrpc_error(session) == NULL);
    assert(wf_failure_classify(st, wf_session_last_http_status(session),
                               wf_session_last_xrpc_error(session)) ==
           WF_FAIL_SERVER);
    wf_session_free(session);

    /* No response at all: a network failure, with no HTTP status. */
    session = session_with_reply(WF_ERR_NETWORK, 0, NULL);
    st = wf_session_login(session, "alice", "pw");
    assert(st == WF_ERR_NETWORK);
    assert(wf_session_last_http_status(session) == 0);
    assert(wf_session_last_xrpc_error(session) == NULL);
    assert(wf_failure_classify(st, wf_session_last_http_status(session),
                               wf_session_last_xrpc_error(session)) ==
           WF_FAIL_NETWORK);
    wf_session_free(session);
}

static void test_session_refresh_success_records_200(void) {
    wf_session *session =
        logged_in_session_with_reply(WF_OK, 200,
                                     "{\"accessJwt\":\"a2\",\"refreshJwt\":"
                                     "\"r2\",\"handle\":\"alice.example.com\","
                                     "\"did\":\"did:plc:abc\"}");
    assert(wf_session_refresh(session) == WF_OK);
    assert(wf_session_has_session(session) == 1);
    assert(wf_session_last_http_status(session) == 200);
    assert(strcmp(session->data.access_jwt, "a2") == 0);
    wf_session_free(session);
}

static void test_session_refresh_failures(void) {
    wf_session *session;
    wf_status st;

    /* An expired refresh token drops the session: WF_ERR_AUTH. */
    session = logged_in_session_with_reply(WF_OK, 400,
                                           "{\"error\":\"ExpiredToken\"}");
    st = wf_session_refresh(session);
    assert(st == WF_ERR_AUTH);
    assert(wf_session_has_session(session) == 0);
    assert(wf_session_last_http_status(session) == 400);
    wf_session_free(session);

    /* A 5xx keeps the session and its access token, so the caller can retry. */
    session = logged_in_session_with_reply(
        WF_OK, 500, "{\"error\":\"InternalServerError\"}");
    st = wf_session_refresh(session);
    assert(st == WF_ERR_HTTP);
    assert(wf_session_has_session(session) == 1);
    assert(wf_session_last_http_status(session) == 500);
    assert(strcmp(session->data.access_jwt, "acc") == 0);
    assert(wf_failure_classify(st, wf_session_last_http_status(session),
                               wf_session_last_xrpc_error(session)) ==
           WF_FAIL_SERVER);
    wf_session_free(session);

    /* A 429 keeps the session and says to wait. */
    session = logged_in_session_with_reply(WF_OK, 429,
                                           "{\"error\":\"RateLimitExceeded\"}");
    st = wf_session_refresh(session);
    assert(st == WF_ERR_RATE_LIMIT);
    assert(wf_session_has_session(session) == 1);
    assert(wf_session_last_http_status(session) == 429);
    wf_session_free(session);

    /* A transport failure keeps the session and reports no status. */
    session = logged_in_session_with_reply(WF_ERR_NETWORK, 0, NULL);
    st = wf_session_refresh(session);
    assert(st == WF_ERR_NETWORK);
    assert(wf_session_has_session(session) == 1);
    assert(wf_session_last_http_status(session) == 0);
    wf_session_free(session);
}

int main(void) {
    test_session_create_free();
    test_session_free_null();
    test_session_new_null_url();
    test_session_new_empty_url();
    test_session_login_null_args();
    test_session_data_json_roundtrip();
    test_session_data_json_rejects_bad_input();
    test_session_refresh_no_session();
    test_session_resume_invalid_data();
    test_session_get_no_session();
    test_session_delete_no_session();
    test_session_has_session_null();
    test_session_login_success_records_200();
    test_session_login_refusals();
    test_session_login_server_errors();
    test_session_refresh_success_records_200();
    test_session_refresh_failures();

    printf("session tests: all passed\n");
    return 0;
}
