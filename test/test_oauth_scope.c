/* wf_oauth_scope_allows: one table of granted scopes against needs. */

#include "test.h"
#include "wolfram/oauth/scope.h"

#include <stdlib.h>
#include <string.h>

#define ME "did:plc:alice"
#define AUD "did:web:api.example.com%23appview"
#define AUD_RAW "did:web:api.example.com#appview"

enum { NO = 0, YES = 1, BAD = 2, CANNOT = 3 };

typedef struct {
    const char *granted; /* "atproto" is added */
    const char *required;
    int want;
} row;

static const row rows[] = {
    /* atproto and named scopes */
    {"", "atproto", YES},
    {"transition:generic", "transition:generic", YES},
    {"transition:generic", "repo:a.b.c", NO},
    {"transition:generic", "blob:image/png", NO},
    {"", "transition:email", NO},
    /* repo */
    {"repo:a.b.c", "repo:a.b.c", YES},
    {"repo:a.b.c", "repo?collection=a.b.c&action=delete", YES},
    {"repo:a.b.c?action=create", "repo:a.b.c?action=create", YES},
    {"repo:a.b.c?action=create", "repo:a.b.c?action=delete", NO},
    {"repo:a.b.c?action=create", "repo:a.b.c", NO},
    {"repo?action=update&collection=a.b.c", "repo:a.b.c?action=update", YES},
    {"repo:*", "repo:a.b.c", YES},
    {"repo:a.b.c", "repo:*", NO},
    {"repo:a.b.c repo:a.b.d", "repo?collection=a.b.c&collection=a.b.d", YES},
    {"repo:a.b.c", "repo?collection=a.b.c&collection=a.b.d", NO},
    {"repo:a.b.c?action=create repo:a.b.c?action=delete",
     "repo:a.b.c?action=create&action=delete", YES},
    {"repo:a.b.c", "repo:a.b.c repo:a.b.d", NO},
    {"repo:a.b.c?", "repo:a.b.c", YES},
    /* malformed grants give nothing */
    {"repo:a.b.c?colour=red", "repo:a.b.c", NO},
    {"repo:a.b.c?action=erase", "repo:a.b.c?action=create", NO},
    {"repo:a.b.c?collection=a.b.d", "repo:a.b.d", NO},
    {"repo:a.b.*", "repo:a.b.c", NO},
    {"repo:%zz repo", "repo:a.b.c", NO},
    {"repo:*%00x", "repo:a.b.c", NO},
    /* rpc */
    {"rpc:a.b.c?aud=" AUD, "rpc:a.b.c?aud=" AUD_RAW, YES},
    {"rpc?aud=" AUD "&lxm=a.b.c", "rpc:a.b.c?aud=" AUD, YES},
    {"rpc:a.b.c?aud=*", "rpc:a.b.c?aud=" AUD, YES},
    {"rpc:a.b.c?aud=" AUD, "rpc:a.b.c?aud=*", NO},
    {"rpc:*?aud=" AUD, "rpc:a.b.c?aud=" AUD, YES},
    {"rpc:a.b.c?aud=" AUD, "rpc:a.b.d?aud=" AUD, NO},
    {"rpc:a.b.c?aud=did:web:other.example%23appview", "rpc:a.b.c?aud=" AUD, NO},
    {"rpc:*?aud=*", "rpc:a.b.c?aud=" AUD, NO},
    {"rpc:a.b.c", "rpc:a.b.c?aud=" AUD, NO},
    {"rpc:a.b.c?aud=did:web:api.example.com", "rpc:a.b.c?aud=" AUD, NO},
    {"rpc:a.b.c?aud=" AUD "&aud=" AUD, "rpc:a.b.c?aud=" AUD, NO},
    /* blob */
    {"blob:*/*", "blob:image/png", YES},
    {"blob:image/*", "blob:IMAGE/PNG", YES},
    {"blob:image/*", "blob:image/*", YES},
    {"blob:image/*", "blob:video/mp4", NO},
    {"blob:image/png", "blob:image/*", NO},
    {"blob:image/png", "blob:image/pngx", NO},
    {"blob:*/png", "blob:image/png", NO},
    {"blob?accept=video/*&accept=text/html", "blob:text/html blob:video/mp4",
     YES},
    {"blob:image/svg+xml", "blob:image/svg+xml", YES},
    {"blob?accept=image/svg%2Bxml", "blob:image/svg+xml", YES},
    {"blob?accept=image/png&accept=image/svg+xml", "blob:image/png", NO},
    {"blob?accept=image/png&accept=image/p*g", "blob:image/png", NO},
    {"blob?accept=image/png&accept=im*/*", "blob:image/png", NO},
    {"blob:image/*", "blob:image/p*g", BAD},
    /* account and identity */
    {"account:email", "account:email", YES},
    {"account:email", "account:email?action=manage", NO},
    {"account:email?action=manage", "account:email", YES},
    {"account?attr=repo&action=manage", "account:repo?action=manage", YES},
    {"account:email", "account:repo", NO},
    {"account:*", "account:email", NO},
    {"identity:handle", "identity:handle", YES},
    {"identity:*", "identity:handle", YES},
    {"identity:handle", "identity:*", NO},
    /* space */
    {"space:a.b.c?authority=" ME "&collection=a.b.m",
     "space:a.b.c?collection=a.b.m&action=create", YES},
    {"space:a.b.c?collection=a.b.m",
     "space:a.b.c?authority=" ME "&collection=a.b.m&action=create", YES},
    {"space:a.b.c?authority=*&collection=a.b.m",
     "space:a.b.c?authority=did:plc:bob&collection=a.b.m&action=update", YES},
    {"space:a.b.c?collection=a.b.m",
     "space:a.b.c?authority=did:plc:bob&collection=a.b.m&action=update", NO},
    {"space:a.b.c?skey=x&collection=a.b.m",
     "space:a.b.c?collection=a.b.m&action=create", NO},
    {"space:a.b.c?skey=x&collection=a.b.m",
     "space:a.b.c?skey=x&collection=a.b.m&action=create", YES},
    {"space:a.b.c?action=read", "space:a.b.c?action=read_self", YES},
    {"space:a.b.c?action=read_self", "space:a.b.c?action=read", NO},
    {"space:a.b.c", "space:a.b.c?action=read", YES},
    {"space:a.b.c", "space:a.b.c?collection=a.b.m&action=create", NO},
    {"space:a.b.c?manage=update", "space:a.b.c?action=read&manage=update", YES},
    {"space:a.b.c", "space:a.b.c?action=read&manage=update", NO},
    {"space:*?collection=*", "space:a.b.c?collection=a.b.m", YES},
    /* what cannot be asked */
    {"include:a.b.c", "include:a.b.c", CANNOT},
    {"space:a.b.c", "space:a.b.c", CANNOT},
    {"space:a.b.c", "space:a.b.c?action=create", CANNOT},
    {"", "", BAD},
    {"", "   ", BAD},
    {"", "repos:a.b.c", BAD},
    {"", "repo", BAD},
    {"", "repo:a.b.c?colour=red", BAD},
    {"repo:a.b.c", "repo:a.b.d repo:", BAD},
    {"", "rpc:*?aud=*", BAD},
};

static void check(const char *granted, const char *required, int want) {
    int allowed = 7;
    wf_status s = wf_oauth_scope_allows(granted, required, ME, &allowed);
    int got = s == WF_OK                ? allowed
              : s == WF_ERR_INVALID_ARG ? BAD
              : s == WF_ERR_UNSUPPORTED ? CANNOT
                                        : -1;
    if (got != want)
        fprintf(stderr, "granted \"%s\" required \"%s\": got %d, want %d\n",
                granted, required, got, want);
    WF_CHECK(got == want);
}

static void test_table(void) {
    size_t i;
    for (i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
        char granted[512];
        snprintf(granted, sizeof(granted), "atproto %s", rows[i].granted);
        check(granted, rows[i].required, rows[i].want);
    }
}

static void test_without_atproto_or_subject(void) {
    int allowed = 1;
    check("repo:a.b.c", "repo:a.b.c", NO);
    check("", "atproto", NO);
    WF_CHECK(wf_oauth_scope_allows("atproto space:a.b.c?authority=" ME,
                                   "space:a.b.c?action=read", NULL,
                                   &allowed) == WF_OK);
    WF_CHECK(allowed == 0);
    WF_CHECK(wf_oauth_scope_allows("atproto", "atproto", "alice", &allowed) ==
             WF_ERR_INVALID_ARG);
    WF_CHECK(wf_oauth_scope_allows(NULL, "atproto", NULL, &allowed) ==
             WF_ERR_INVALID_ARG);
    WF_CHECK(wf_oauth_scope_allows("atproto", "atproto", NULL, NULL) ==
             WF_ERR_INVALID_ARG);
}

/* A permission set expands to far more than any fixed buffer would hold. */
static void test_long_permission(void) {
    size_t cap = 8192, n;
    char *granted = malloc(cap);
    int i;
    if (!granted) return;
    n = (size_t)snprintf(granted, cap, "%s", "atproto rpc?aud=" AUD);
    for (i = 0; i < 100; i++)
        n += (size_t)snprintf(granted + n, cap - n,
                              "&lxm=app.example.method%c%c", 'a' + i / 26,
                              'a' + i % 26);
    check(granted, "rpc:app.example.methoddv?aud=" AUD, YES);
    check(granted, "rpc:app.example.methodzz?aud=" AUD, NO);
    free(granted);
}

int main(void) {
    test_table();
    test_without_atproto_or_subject();
    test_long_permission();
    WF_TEST_SUMMARY();
}
