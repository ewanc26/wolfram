/* test_colibri_typed.c -- wolfram/colibri_typed.h. */

#include "wolfram/colibri_typed.h"

#include "test.h"

#include <stdio.h>
#include <string.h>

static void check_communities(void) {
    const char *body =
        "{\"communities\":["
        "{\"did\":\"did:plc:a\",\"name\":\"Alpha\",\"handle\":\"alpha.test\","
        "\"managingApp\":\"colibri\"},"
        "{\"did\":\"did:plc:b\"}," /* no name: skipped */
        "\"not an object\","       /* skipped */
        "{\"did\":\"did:plc:c\",\"name\":\"Gamma\"}],"
        "\"unavailable\":[{\"did\":\"did:plc:d\",\"managingApp\":\"x\"},"
        "{\"name\":\"no did\"}]}";
    wf_colibri_community_list list;
    WF_CHECK(wf_colibri_parse_communities(body, strlen(body), &list) == WF_OK);
    WF_CHECK(list.count == 3);
    WF_CHECK(strcmp(list.items[0].did, "did:plc:a") == 0);
    WF_CHECK(strcmp(list.items[0].name, "Alpha") == 0);
    WF_CHECK(strcmp(list.items[0].handle, "alpha.test") == 0);
    WF_CHECK(strcmp(list.items[0].managing_app, "colibri") == 0);
    WF_CHECK(!list.items[0].unavailable);
    WF_CHECK(strcmp(list.items[1].did, "did:plc:c") == 0);
    WF_CHECK(list.items[1].handle == NULL);
    WF_CHECK(list.items[2].unavailable);
    WF_CHECK(strcmp(list.items[2].did, "did:plc:d") == 0);
    WF_CHECK(list.items[2].name == NULL);
    wf_colibri_community_list_free(&list);
    WF_CHECK(list.items == NULL && list.count == 0);
}

static void check_grows_past_initial_capacity(void) {
    /* 20 entries forces the array past its first allocation. */
    char body[4096];
    size_t n = (size_t)snprintf(body, sizeof body, "{\"communities\":[");
    for (int i = 0; i < 20; i++) {
        n += (size_t)snprintf(body + n, sizeof body - n,
                              "%s{\"did\":\"did:plc:%d\",\"name\":\"n%d\"}",
                              i ? "," : "", i, i);
    }
    snprintf(body + n, sizeof body - n, "]}");
    wf_colibri_community_list list;
    WF_CHECK(wf_colibri_parse_communities(body, strlen(body), &list) == WF_OK);
    WF_CHECK(list.count == 20);
    WF_CHECK(strcmp(list.items[19].did, "did:plc:19") == 0);
    wf_colibri_community_list_free(&list);
}

static void check_errors(void) {
    wf_colibri_community_list list;
    const char *bad = "[]";
    WF_CHECK(wf_colibri_parse_communities(bad, strlen(bad), &list) ==
             WF_ERR_PARSE);
    WF_CHECK(list.items == NULL && list.count == 0);
    const char *no_array = "{\"communities\":{}}";
    WF_CHECK(wf_colibri_parse_communities(no_array, strlen(no_array), &list) ==
             WF_ERR_PARSE);
    WF_CHECK(wf_colibri_parse_communities(NULL, 0, &list) ==
             WF_ERR_INVALID_ARG);
    WF_CHECK(wf_colibri_parse_communities("{}", 2, NULL) == WF_ERR_INVALID_ARG);
    wf_colibri_community_list_free(NULL);
}

int main(void) {
    check_communities();
    check_grows_past_initial_capacity();
    check_errors();
    WF_TEST_SUMMARY();
}
