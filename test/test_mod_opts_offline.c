/*
 * wf_mod_opts_from_json against wf_agent_moderate_init_opts: the same replies,
 * once through the handler seam and once from the cache, must decide alike.
 */
#include <stdlib.h>
#include <string.h>

#include "test.h"
#include "wolfram/agent.h"

#define ME "did:plc:me"
#define LABELER "did:plc:labeler1"

static const char PREFS[] =
    "{\"preferences\":["
    "{\"$type\":\"app.bsky.actor.defs#labelersPref\",\"labelers\":"
    "[{\"did\":\"" LABELER "\"},{\"did\":\"did:plc:uncached\"}]},"
    "{\"$type\":\"app.bsky.actor.defs#contentLabelPref\",\"labelerDid\":"
    "\"" LABELER "\",\"label\":\"rude\",\"visibility\":\"hide\"}]}";
static const char RECORD[] =
    "{\"uri\":\"at://" LABELER "/app.bsky.labeler.service/self\",\"value\":"
    "{\"policies\":{\"labelValueDefinitions\":[{\"identifier\":\"rude\","
    "\"blurs\":\"content\",\"severity\":\"alert\",\"defaultSetting\":"
    "\"ignore\"}]}}}";
static const char BARE_RECORD[] =
    "{\"policies\":{\"labelValueDefinitions\":[{\"identifier\":\"rude\","
    "\"blurs\":\"content\",\"severity\":\"alert\"}]}}";

static wf_status handler(void *ud, const char *method, const char *url,
                         const char *content_type, const char *body,
                         size_t body_len, const wf_http_header *headers,
                         size_t header_count, wf_response *out) {
    const int *offline = ud;
    (void)method;
    (void)content_type;
    (void)body;
    (void)body_len;
    (void)headers;
    (void)header_count;
    const char *reply = NULL;
    if (offline && *offline)
        reply = NULL;
    else if (strstr(url, "getPreferences"))
        reply = PREFS;
    else if (strstr(url, "labeler1"))
        reply = RECORD;
    out->status = reply ? 200 : 400;
    out->body = strdup(reply ? reply : "{}");
    out->body_len = strlen(out->body);
    return reply ? WF_OK : WF_ERR_HTTP;
}

/* Whether a post carrying the labeler's "rude" label is filtered from lists. */
static int filtered(const wf_mod_opts *opts) {
    wf_mod_label label = {0};
    label.src = (char *)LABELER;
    label.uri = (char *)"at://did:plc:author/app.bsky.feed.post/1";
    label.val = (char *)"rude";
    wf_mod_subject_post post = {0};
    post.uri = label.uri;
    post.author.did = "did:plc:author";
    post.labels = &label;
    post.label_count = 1;

    wf_mod_decision d = {0};
    wf_mod_ui ui = {0};
    WF_CHECK(wf_mod_decide_post(&d, &post, opts) == WF_OK);
    WF_CHECK(wf_mod_decision_ui(&d, WF_MOD_CTX_CONTENT_LIST, &ui) == WF_OK);
    int result = ui.filter_count > 0;
    wf_mod_ui_free(&ui);
    wf_mod_decision_free(&d);
    return result;
}

static void test_matches_online(void) {
    wf_agent *agent = wf_agent_new("https://pds.invalid");
    WF_CHECK(agent != NULL);
    if (!agent) return;
    WF_CHECK(wf_agent_set_bearer(agent, "token", "me.example.com", ME) ==
             WF_OK);
    wf_xrpc_set_handler(wf_agent_get_xrpc_client(agent), handler, NULL);

    wf_mod_opts online, offline;
    WF_CHECK(wf_agent_moderate_init_opts(agent, &online) == WF_OK);
    wf_mod_labeler_record records[] = {{"did:plc:stranger", RECORD},
                                       {LABELER, RECORD}};
    WF_CHECK(wf_mod_opts_from_json(&offline, ME, PREFS, records, 2) == WF_OK);

    WF_CHECK(offline.label_def_count == online.label_def_count);
    WF_CHECK(offline.prefs.labeler_count == 2);
    WF_CHECK(filtered(&online));
    WF_CHECK(filtered(&offline));
    const wf_mod_label_def *def =
        wf_mod_find_label_def(&offline, "rude", LABELER);
    WF_CHECK(def && def->defined_by && strcmp(def->defined_by, LABELER) == 0);

    wf_mod_opts_free(&online);
    wf_mod_opts_free(&offline);
    WF_CHECK(offline.label_defs == NULL && offline.label_def_count == 0);
    wf_agent_free(agent);
}

/* The online path does not report a failed fetch; a client that wants to fall
 * back to its cache has to notice by itself. */
static void test_online_failure_is_silent(void) {
    wf_agent *agent = wf_agent_new("https://pds.invalid");
    WF_CHECK(agent != NULL);
    if (!agent) return;
    WF_CHECK(wf_agent_set_bearer(agent, "token", "me.example.com", ME) ==
             WF_OK);
    int offline = 1;
    wf_xrpc_set_handler(wf_agent_get_xrpc_client(agent), handler, &offline);

    wf_mod_label_def *global = NULL;
    size_t global_count = 0;
    WF_CHECK(wf_mod_global_label_defs(&global, &global_count) == WF_OK);
    wf_mod_label_defs_free(global, global_count);

    wf_mod_opts opts;
    WF_CHECK(wf_agent_moderate_init_opts(agent, &opts) == WF_OK);
    WF_CHECK(opts.prefs.labeler_count == 0);
    WF_CHECK(opts.label_def_count == global_count);
    wf_mod_opts_free(&opts);
    wf_agent_free(agent);
}

static void test_partial_and_bad_input(void) {
    wf_mod_opts opts;
    wf_mod_label_def *global = NULL;
    size_t global_count = 0;
    WF_CHECK(wf_mod_global_label_defs(&global, &global_count) == WF_OK);
    wf_mod_label_defs_free(global, global_count);

    /* No record, an unreadable one, one with no definitions: all skipped. */
    const char *unread[] = {NULL, "{not json", "{\"value\":{}}"};
    for (size_t i = 0; i < 3; i++) {
        wf_mod_labeler_record r = {LABELER, unread[i]};
        WF_CHECK(wf_mod_opts_from_json(&opts, ME, PREFS, &r, 1) == WF_OK);
        WF_CHECK(opts.label_def_count == global_count);
        WF_CHECK(!filtered(&opts));
        wf_mod_opts_free(&opts);
    }
    WF_CHECK(wf_mod_opts_from_json(&opts, NULL, PREFS, NULL, 0) == WF_OK);
    WF_CHECK(opts.user_did == NULL && opts.label_def_count == global_count);
    wf_mod_opts_free(&opts);

    wf_mod_labeler_record bare = {LABELER, BARE_RECORD};
    WF_CHECK(wf_mod_opts_from_json(&opts, ME, PREFS, &bare, 1) == WF_OK);
    WF_CHECK(opts.label_def_count == global_count + 1);
    wf_mod_opts_free(&opts);

    WF_CHECK(wf_mod_opts_from_json(&opts, ME, "{not json", NULL, 0) ==
             WF_ERR_INVALID_ARG);
    WF_CHECK(opts.label_defs == NULL && opts.user_did == NULL);
    WF_CHECK(wf_mod_opts_from_json(&opts, ME, NULL, NULL, 0) ==
             WF_ERR_INVALID_ARG);
    WF_CHECK(wf_mod_opts_from_json(&opts, ME, PREFS, NULL, 1) ==
             WF_ERR_INVALID_ARG);
    WF_CHECK(wf_mod_opts_from_json(NULL, ME, PREFS, NULL, 0) ==
             WF_ERR_INVALID_ARG);
    wf_mod_opts_free(NULL);
}

/* A client may subscribe to a labeler after parsing, as it does for Bluesky's
 * own. What the account saved about that labeler has to apply then. */
static const char BSKY_PREFS[] =
    "{\"preferences\":["
    "{\"$type\":\"app.bsky.actor.defs#adultContentPref\",\"enabled\":true},"
    "{\"$type\":\"app.bsky.actor.defs#contentLabelPref\",\"labelerDid\":"
    "\"" WF_MOD_BSKY_LABELER_DID "\",\"label\":\"porn\",\"visibility\":"
    "\"ignore\"},"
    "{\"$type\":\"app.bsky.actor.defs#contentLabelPref\",\"labelerDid\":"
    "\"" WF_MOD_BSKY_LABELER_DID "\",\"label\":\"nudity\",\"visibility\":"
    "\"hide\"}]}";

static size_t causes(const wf_mod_opts *opts, const char *val) {
    wf_mod_label label = {0};
    label.src = (char *)WF_MOD_BSKY_LABELER_DID;
    label.uri = (char *)"at://did:plc:author/app.bsky.feed.post/1";
    label.val = (char *)val;
    wf_mod_subject_post post = {0};
    post.uri = label.uri;
    post.author.did = "did:plc:author";
    post.labels = &label;
    post.label_count = 1;

    wf_mod_decision d = {0};
    WF_CHECK(wf_mod_decide_post(&d, &post, opts) == WF_OK);
    size_t n = d.cause_count;
    wf_mod_decision_free(&d);
    return n;
}

static void test_labeler_added_after_parsing(void) {
    wf_mod_opts opts;
    WF_CHECK(wf_mod_opts_from_json(&opts, ME, BSKY_PREFS, NULL, 0) == WF_OK);

    /* The preferences alone subscribe to nothing. */
    WF_CHECK(opts.prefs.labeler_count == 0);
    WF_CHECK(causes(&opts, "porn") == 0);
    WF_CHECK(causes(&opts, "nudity") == 0);

    wf_mod_labeler_pref *grown =
        realloc(opts.prefs.labelers, sizeof(wf_mod_labeler_pref));
    WF_CHECK(grown != NULL);
    if (grown) {
        memset(grown, 0, sizeof(*grown));
        grown->did = strdup(WF_MOD_BSKY_LABELER_DID);
        opts.prefs.labelers = grown;
        opts.prefs.labeler_count = opts.prefs.labeler_cap = 1;

        /* porn defaults to hide and nudity to ignore: both were changed. */
        WF_CHECK(causes(&opts, "porn") == 0);
        WF_CHECK(causes(&opts, "nudity") == 1);
    }
    wf_mod_opts_free(&opts);
}

int main(void) {
    test_labeler_added_after_parsing();
    test_matches_online();
    test_online_failure_is_silent();
    test_partial_and_bad_input();
    WF_TEST_SUMMARY();
}
