/*
 * test_oauth_relay.c -- oauth/relay.h against the shared vectors in
 * test/vectors/oauth_relay.json, with the relay as an in-process handler and a
 * fake clock (no network). Also asserts that no state or code reaches stderr.
 */

#include "wolfram/oauth/relay.h"

#include "test.h"

#include <cJSON.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifndef WF_TEST_VECTOR_DIR
#define WF_TEST_VECTOR_DIR "test/vectors"
#endif

#define CHECK_STR(a, b) WF_CHECK((a) && strcmp((a), (b)) == 0)

static char STATE[128], CODE[128], ISS[128], MATCH[16], TYPED[128];

static void load_vectors(void) {
    char buf[2048];
    FILE *f = fopen(WF_TEST_VECTOR_DIR "/oauth_relay.json", "rb");
    size_t n = f ? fread(buf, 1, sizeof(buf) - 1, f) : 0;
    cJSON *root;
    if (f) fclose(f);
    buf[n] = '\0';
    root = cJSON_Parse(buf);
#define LOAD(dst, key)                                                         \
    do {                                                                       \
        const cJSON *v_ = cJSON_GetObjectItemCaseSensitive(root, key);         \
        WF_CHECK(cJSON_IsString(v_));                                          \
        if (cJSON_IsString(v_))                                                \
            snprintf(dst, sizeof(dst), "%s", v_->valuestring);                 \
    } while (0)
    LOAD(STATE, "state");
    LOAD(CODE, "code");
    LOAD(ISS, "iss");
    LOAD(MATCH, "match");
    LOAD(TYPED, "typed");
    cJSON_Delete(root);
}

static void test_codes(void) {
    char match[WF_OAUTH_MATCH_CODE_SIZE], code[WF_OAUTH_RELAY_CODE_MAX];
    char spaced[256], bad[256], small[4];
    size_t i, n = 0;

    WF_CHECK(wf_oauth_match_code(STATE, match) == WF_OK);
    CHECK_STR(match, MATCH);
    WF_CHECK(wf_oauth_match_code("", match) == WF_ERR_INVALID_ARG);
    WF_CHECK(match[0] == '\0');

    WF_CHECK(wf_oauth_typed_code_check(TYPED, STATE, ISS, code, sizeof(code)) ==
             WF_OK);
    CHECK_STR(code, CODE);

    spaced[n++] = ' ';
    for (i = 0; TYPED[i]; i++) {
        spaced[n++] = TYPED[i];
        if (i % 4 == 3) spaced[n++] = ' ';
    }
    spaced[n] = '\0';
    WF_CHECK(wf_oauth_typed_code_check(spaced, STATE, ISS, code,
                                       sizeof(code)) == WF_OK);
    CHECK_STR(code, CODE);

#define REFUSED(typed, state, iss)                                             \
    do {                                                                       \
        strcpy(code, "x");                                                     \
        WF_CHECK(wf_oauth_typed_code_check(typed, state, iss, code,            \
                                           sizeof(code)) == WF_ERR_PARSE);     \
        WF_CHECK(code[0] == '\0');                                             \
    } while (0)
    REFUSED(TYPED, "another-state", ISS);
    REFUSED(TYPED, STATE, "https://evil.example");
    REFUSED(CODE, STATE, ISS);
    REFUSED(".47943552", STATE, ISS);
    REFUSED("", STATE, ISS);
    snprintf(bad, sizeof(bad), "%s0", TYPED);
    REFUSED(bad, STATE, ISS);
    snprintf(bad, sizeof(bad), "%s", TYPED);
    bad[0] = 'd';
    REFUSED(bad, STATE, ISS);
    WF_CHECK(wf_oauth_typed_code_check(TYPED, STATE, ISS, small,
                                       sizeof(small)) == WF_ERR_PARSE);
    WF_CHECK(small[0] == '\0');
}

static wf_status parse(const char *json, wf_oauth_relay_answer *a) {
    return wf_oauth_relay_parse_take(json, strlen(json), a);
}

static void test_replies(void) {
    wf_oauth_relay_answer a;
    wf_oauth_callback_params p;
    char body[64], long_reply[2048], filler[800];

    WF_CHECK(wf_oauth_relay_build_take("abc", body, sizeof(body)) == WF_OK);
    CHECK_STR(body, "{\"state\":\"abc\"}");
    WF_CHECK(wf_oauth_relay_build_take(STATE, body, 16) == WF_ERR_INVALID_ARG);
    WF_CHECK(wf_oauth_relay_build_take("", body, sizeof(body)) ==
             WF_ERR_INVALID_ARG);

    WF_CHECK(parse("{\"status\":\"pending\"}", &a) == WF_OK &&
             a.state == WF_OAUTH_RELAY_PENDING);
    WF_CHECK(parse("{\"status\":\"consumed\"}", &a) == WF_OK &&
             a.state == WF_OAUTH_RELAY_CONSUMED);

    WF_CHECK(parse("{\"status\":\"complete\",\"code\":\"c\",\"iss\":\"i\"}",
                   &a) == WF_OK);
    wf_oauth_relay_answer_params(&a, "s", &p);
    CHECK_STR(p.state, "s");
    CHECK_STR(p.code, "c");
    CHECK_STR(p.issuer, "i");
    WF_CHECK(!p.error && !p.error_description && !p.response);

    WF_CHECK(parse("{\"status\":\"complete\",\"iss\":\"i\",\"error\":"
                   "\"access_denied\",\"error_description\":\"no\"}",
                   &a) == WF_OK);
    wf_oauth_relay_answer_params(&a, "s", &p);
    WF_CHECK(!p.code);
    CHECK_STR(p.error, "access_denied");
    CHECK_STR(p.error_description, "no");

    WF_CHECK(parse("{\"status\":\"complete\",\"iss\":\"i\",\"code\":\"c\","
                   "\"error\":null}",
                   &a) == WF_OK);
    CHECK_STR(a.code, "c");
    WF_CHECK(parse("{\"status\":\"complete\",\"iss\":\"i\",\"code\":null,"
                   "\"error\":\"e\"}",
                   &a) == WF_OK);
    CHECK_STR(a.error, "e");

    /* An oversized description is dropped, not a lost reply. */
    memset(filler, 'x', sizeof(filler) - 1);
    filler[sizeof(filler) - 1] = '\0';
    snprintf(long_reply, sizeof(long_reply),
             "{\"status\":\"complete\",\"iss\":\"i\",\"error\":\"e\","
             "\"error_description\":\"%s\"}",
             filler);
    WF_CHECK(parse(long_reply, &a) == WF_OK && a.error[0] &&
             !a.error_description[0]);
    /* An oversized code is not truncated. */
    snprintf(long_reply, sizeof(long_reply),
             "{\"status\":\"complete\",\"iss\":\"i\",\"code\":\"%s\"}", filler);
    WF_CHECK(parse(long_reply, &a) == WF_ERR_PARSE && !a.code[0] &&
             !a.issuer[0]);

    {
        static const char *const bad[] = {
            "<html>",
            "[]",
            "{}",
            "{\"status\":7}",
            "{\"status\":\"later\"}",
            "{\"status\":\"complete\"}",
            "{\"status\":\"complete\",\"code\":\"c\"}",
            "{\"status\":\"complete\",\"iss\":\"i\"}",
            "{\"status\":\"complete\",\"iss\":\"i\",\"code\":7}",
            "{\"status\":\"complete\",\"iss\":\"i\",\"code\":\"\"}",
            ("{\"status\":\"complete\",\"iss\":\"i\",\"code\":\"c\","
             "\"error\":\"e\"}"),
        };
        size_t i;
        for (i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
            WF_CHECK(parse(bad[i], &a) == WF_ERR_PARSE);
            WF_CHECK(!a.code[0] && !a.issuer[0] && !a.error[0]);
        }
    }
}

/* ---- the wait, against a scripted relay and a fake clock ------------- */

typedef struct step {
    long http; /* 0: the network fails */
    const char *body;
} step;

typedef struct sim {
    uint32_t now, start;
    const step *steps; /* the last one repeats */
    size_t step_count, polls;
    uint32_t poll_at[128];
    uint32_t cancel_at, typed_at, typed_again_at; /* ms after start; 0: never */
    const char *typed, *typed_again;
    int cancel_during_poll, cancelled;
    int consumed, rejected;
    char events[32]; /* one letter for each event, in order */
} sim;

static wf_status relay(void *ud, const char *method, const char *url,
                       const char *ctype, const char *body, size_t len,
                       const wf_http_header *headers, size_t header_count,
                       wf_response *out) {
    sim *s = ud;
    const step *st;
    char want[256];
    (void)ctype;
    (void)headers;
    (void)header_count;
    WF_CHECK(strcmp(method, "POST") == 0);
    CHECK_STR(url, "https://croft.click/xrpc/click.croft.oauth.takeCallback");
    snprintf(want, sizeof(want), "{\"state\":\"%s\"}", STATE);
    WF_CHECK(len == strlen(want) && memcmp(body, want, len) == 0);
    st = &s->steps[s->polls < s->step_count ? s->polls : s->step_count - 1];
    if (s->polls < 128) s->poll_at[s->polls] = s->now - s->start;
    s->polls++;
    if (s->cancel_during_poll) s->cancelled = 1;
    if (st->http < 0) return WF_ERR_ALLOC;
    if (!st->http) return WF_ERR_NETWORK;
    out->status = st->http;
    out->body = strdup(st->body);
    out->body_len = strlen(st->body);
    return st->http < 300 ? WF_OK : WF_ERR_HTTP;
}

static uint32_t sim_now(void *ud) {
    return ((sim *)ud)->now;
}
static void sim_sleep(unsigned ms, void *ud) {
    ((sim *)ud)->now += ms;
}
static int sim_cancel(void *ud) {
    sim *s = ud;
    return s->cancelled || (s->cancel_at && s->now - s->start >= s->cancel_at);
}
static int sim_typed(char *out, size_t cap, void *ud) {
    sim *s = ud;
    uint32_t at = s->now - s->start;
    if (s->typed_at && at >= s->typed_at) {
        s->typed_at = 0;
        snprintf(out, cap, "%s", s->typed);
        return 1;
    }
    if (s->typed_again_at && at >= s->typed_again_at) {
        s->typed_again_at = 0;
        snprintf(out, cap, "%s", s->typed_again);
        return 1;
    }
    return 0;
}
static void sim_event(wf_oauth_relay_event event, void *ud) {
    sim *s = ud;
    if (event == WF_OAUTH_RELAY_EVENT_CONSUMED) s->consumed++;
    if (event == WF_OAUTH_RELAY_EVENT_TYPED_REJECTED) s->rejected++;
    size_t n = strlen(s->events);
    if (n + 1 < sizeof(s->events))
        s->events[n] = event == WF_OAUTH_RELAY_EVENT_CONSUMED         ? 'c'
                       : event == WF_OAUTH_RELAY_EVENT_TYPED_REJECTED ? 't'
                       : event == WF_OAUTH_RELAY_EVENT_RATE_LIMITED   ? 'l'
                       : event == WF_OAUTH_RELAY_EVENT_UNREACHABLE    ? 'u'
                                                                      : '?';
}

static wf_status drive(sim *s, int with_relay, int64_t expires,
                       wf_oauth_relay_answer *out) {
    wf_oauth_relay_hooks hooks = {sim_now,   sim_sleep, sim_cancel,
                                  sim_typed, sim_event, s};
    wf_oauth_relay_request request = {STATE, ISS, expires};
    wf_xrpc_client *client = NULL;
    wf_status status;
    if (with_relay) {
        client = wf_xrpc_client_new(WF_OAUTH_RELAY_SERVICE);
        wf_xrpc_set_handler(client, relay, s);
    }
    s->start = s->now;
    memset(out, 0x5a, sizeof(*out));
    status = wf_oauth_relay_wait(client, &request, &hooks, out);
    wf_xrpc_client_free(client);
    return status;
}

static int wiped(const wf_oauth_relay_answer *a) {
    const unsigned char *p = (const unsigned char *)a;
    size_t i;
    for (i = 0; i < sizeof(*a); i++)
        if (p[i]) return 0;
    return 1;
}

#define PENDING                                                                \
    { 200, "{\"status\":\"pending\"}" }
#define LIMITED                                                                \
    { 429, "{\"error\":\"RateLimitExceeded\"}" }

static void test_wait(void) {
    wf_oauth_relay_answer a;
    char complete[256];
    snprintf(complete, sizeof(complete),
             "{\"status\":\"complete\",\"code\":\"%s\",\"iss\":\"%s\"}", CODE,
             ISS);

    { /* The relay answers on the third poll. */
        const step steps[] = {PENDING, PENDING, {200, complete}};
        sim s = {.steps = steps, .step_count = 3};
        WF_CHECK(drive(&s, 1, 600, &a) == WF_OK);
        WF_CHECK(a.state == WF_OAUTH_RELAY_COMPLETE);
        CHECK_STR(a.code, CODE);
        CHECK_STR(a.issuer, ISS);
        WF_CHECK(s.polls == 3 && s.poll_at[0] == 3000 && s.poll_at[1] == 6000 &&
                 s.poll_at[2] == 9000);
    }
    { /* A 429 doubles the wait, up to 30 s. */
        const step steps[] = {LIMITED, LIMITED, LIMITED,
                              LIMITED, LIMITED, {200, complete}};
        sim s = {.steps = steps, .step_count = 6};
        WF_CHECK(drive(&s, 1, 0, &a) == WF_OK);
        WF_CHECK(s.polls == 6);
        CHECK_STR(s.events, "l");
        WF_CHECK(s.poll_at[0] == 3000 && s.poll_at[1] == 9000 &&
                 s.poll_at[2] == 21000 && s.poll_at[3] == 45000 &&
                 s.poll_at[4] == 75000 && s.poll_at[5] == 105000);
    }
    { /* A relay that is not there never ends the wait: typing works. */
        const step steps[] = {
            {404, "<html>"}, {500, ""}, {0, NULL}, {-1, NULL}, {200, "<html>"}};
        sim s = {
            .steps = steps, .step_count = 5, .typed = TYPED, .typed_at = 20000};
        WF_CHECK(drive(&s, 1, 0, &a) == WF_OK);
        WF_CHECK(s.polls == 6 && s.rejected == 0);
        CHECK_STR(s.events, "u");
        CHECK_STR(a.code, CODE);
        CHECK_STR(a.issuer, ISS);
    }
    { /* No relay client: typing only, and a wrong code can be retyped. */
        sim s = {.typed = "nonsense",
                 .typed_at = 500,
                 .typed_again = TYPED,
                 .typed_again_at = 1000};
        WF_CHECK(drive(&s, 0, 0, &a) == WF_OK);
        WF_CHECK(s.rejected == 1 && s.polls == 0);
        CHECK_STR(s.events, "t");
        CHECK_STR(a.code, CODE);
    }
    { /* A read poll arms the event again, and the relay can still answer. */
        const step steps[] = {
            {500, ""}, {500, ""}, PENDING, {0, NULL}, {200, complete}};
        sim s = {.steps = steps, .step_count = 5};
        WF_CHECK(drive(&s, 1, 0, &a) == WF_OK);
        CHECK_STR(s.events, "uu");
        CHECK_STR(a.code, CODE);
    }
    { /* Each kind of failure is said once, however they alternate. */
        const step steps[] = {
            LIMITED, {500, ""}, LIMITED, {500, ""}, {200, complete}};
        sim s = {.steps = steps, .step_count = 5};
        WF_CHECK(drive(&s, 1, 0, &a) == WF_OK);
        CHECK_STR(s.events, "lu");
    }
    { /* A failing relay with nobody listening is harmless. */
        const step steps[] = {{500, ""}, LIMITED, {200, complete}};
        sim s = {.steps = steps, .step_count = 3};
        wf_oauth_relay_hooks hooks = {
            .now_ms = sim_now, .sleep_ms = sim_sleep, .userdata = &s};
        wf_oauth_relay_request request = {STATE, ISS, 0};
        wf_xrpc_client *client = wf_xrpc_client_new(WF_OAUTH_RELAY_SERVICE);
        wf_xrpc_set_handler(client, relay, &s);
        WF_CHECK(wf_oauth_relay_wait(client, &request, &hooks, &a) == WF_OK);
        WF_CHECK(s.polls == 3);
        wf_xrpc_client_free(client);
    }
    { /* A lost reply is said once, and the relay is not asked again. */
        const step steps[] = {{200, "{\"status\":\"consumed\"}"}};
        sim s = {
            .steps = steps, .step_count = 1, .typed = TYPED, .typed_at = 30000};
        WF_CHECK(drive(&s, 1, 0, &a) == WF_OK);
        WF_CHECK(s.consumed == 1 && s.polls == 1);
        CHECK_STR(a.code, CODE);
    }
    { /* Another server's reply stops the sign-in. */
        const step steps[] = {{200, "{\"status\":\"complete\",\"code\":\"c\","
                                    "\"iss\":\"https://evil.example\"}"}};
        sim s = {.steps = steps, .step_count = 1};
        WF_CHECK(drive(&s, 1, 0, &a) == WF_ERR_PARSE);
        WF_CHECK(wiped(&a));
    }
    { /* A refusal comes back to be given to the sign-in. */
        char denied[256];
        snprintf(denied, sizeof(denied),
                 "{\"status\":\"complete\",\"iss\":\"%s\","
                 "\"error\":\"access_denied\"}",
                 ISS);
        const step steps[] = {{200, denied}};
        sim s = {.steps = steps, .step_count = 1};
        WF_CHECK(drive(&s, 1, 0, &a) == WF_OK);
        WF_CHECK(!a.code[0]);
        CHECK_STR(a.error, "access_denied");
    }
    { /* Cancel between polls, and while a call is out. */
        const step pending[] = {PENDING};
        const step done[] = {{200, complete}};
        sim s = {.steps = pending, .step_count = 1, .cancel_at = 7000};
        sim t = {.steps = done, .step_count = 1, .cancel_during_poll = 1};
        WF_CHECK(drive(&s, 1, 0, &a) == WF_ERR_STATE);
        WF_CHECK(s.polls == 2 && wiped(&a));
        WF_CHECK(drive(&t, 1, 0, &a) == WF_ERR_STATE);
        WF_CHECK(t.polls == 1 && wiped(&a));
        /* A cancel during a failing call reports nothing. */
        const step down[] = {{500, ""}};
        sim u = {.steps = down, .step_count = 1, .cancel_during_poll = 1};
        WF_CHECK(drive(&u, 1, 0, &a) == WF_ERR_STATE);
        CHECK_STR(u.events, "");
    }
    { /* The window is the shorter of 5 minutes and the request's life. */
        const step steps[] = {PENDING};
        sim s = {.steps = steps, .step_count = 1};
        sim t = {.steps = steps, .step_count = 1};
        sim u = {.steps = steps, .step_count = 1};
        WF_CHECK(drive(&s, 1, 0, &a) == WF_ERR_TIMEOUT);
        WF_CHECK(s.now - s.start == 300000 && s.polls == 99 && wiped(&a));
        WF_CHECK(drive(&t, 1, 60, &a) == WF_ERR_TIMEOUT);
        WF_CHECK(t.now - t.start == 60000 && t.polls == 19);
        WF_CHECK(drive(&u, 1, INT64_MAX, &a) == WF_ERR_TIMEOUT);
        WF_CHECK(u.now - u.start == 300000);
    }
    { /* The millisecond clock wraps part way. */
        const step steps[] = {PENDING, PENDING, {200, complete}};
        sim s = {.steps = steps, .step_count = 3, .now = UINT32_MAX - 4000};
        WF_CHECK(drive(&s, 1, 0, &a) == WF_OK);
        WF_CHECK(s.poll_at[2] == 9000);
    }
    { /* Missing pieces are refused. */
        wf_oauth_relay_request request = {STATE, ISS, 0};
        wf_oauth_relay_hooks hooks = {0};
        WF_CHECK(wf_oauth_relay_wait(NULL, &request, &hooks, &a) ==
                 WF_ERR_INVALID_ARG);
        WF_CHECK(wf_oauth_relay_take(NULL, STATE, &a) == WF_ERR_INVALID_ARG);
    }
}

int main(void) {
    char log_path[] = "/tmp/wf_oauth_relay_XXXXXX";
    char log[8192];
    int fd, saved;
    FILE *f;
    size_t n;

    load_vectors();
    /* Before the first log call, so that a debug line would be caught. */
    setenv("WOLFRAM_LOG_LEVEL", "debug", 1);

    /* wf_log writes to stderr; so do failed checks, which are replayed. */
    fd = mkstemp(log_path);
    saved = dup(STDERR_FILENO);
    fflush(stderr);
    WF_CHECK(fd >= 0 && saved >= 0 && dup2(fd, STDERR_FILENO) >= 0);
    test_codes();
    test_replies();
    test_wait();
    fflush(stderr);
    dup2(saved, STDERR_FILENO);
    close(saved);
    close(fd);

    f = fopen(log_path, "rb");
    n = f ? fread(log, 1, sizeof(log) - 1, f) : 0;
    if (f) fclose(f);
    log[n] = '\0';
    remove(log_path);
    fputs(log, stderr);
    if (!wf_test_fail_count) {
        WF_CHECK(!strstr(log, STATE));
        WF_CHECK(!strstr(log, CODE));
    }

    WF_TEST_SUMMARY();
}
