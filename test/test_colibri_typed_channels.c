/* test_colibri_typed_channels.c -- wolfram/colibri_typed.h, listChannels. */

#include "wolfram/colibri_typed.h"

#include "test.h"

#include <string.h>

static void check_channels(void) {
    const char *body =
        "{\"channels\":["
        "{\"space\":\"at://did:plc:a/space/x/y\",\"name\":\"general\","
        "\"description\":\"hi\",\"category\":\"rk1\","
        "\"type\":\"social.colibri.beta.channel.text\"},"
        "{\"space\":\"at:space/did:plc:a/x/z\",\"name\":\"plain\"},"
        "{\"name\":\"no space\"},"
        "{\"space\":\"at:space/did:plc:a/x/q\"},"
        "7]}";
    wf_colibri_channel_list list;
    WF_CHECK(wf_colibri_parse_channels(body, strlen(body), &list) == WF_OK);
    WF_CHECK(list.count == 2);
    WF_CHECK(strcmp(list.items[0].space, "at:space/did:plc:a/x/y") == 0);
    WF_CHECK(strcmp(list.items[0].name, "general") == 0);
    WF_CHECK(strcmp(list.items[0].description, "hi") == 0);
    WF_CHECK(strcmp(list.items[0].category, "rk1") == 0);
    WF_CHECK(strcmp(list.items[0].type, "social.colibri.beta.channel.text") ==
             0);
    WF_CHECK(strcmp(list.items[1].space, "at:space/did:plc:a/x/z") == 0);
    WF_CHECK(list.items[1].description == NULL);
    WF_CHECK(list.items[1].category == NULL);
    WF_CHECK(list.items[1].type == NULL);
    wf_colibri_channel_list_free(&list);
    WF_CHECK(list.items == NULL && list.count == 0);
}

static void check_errors(void) {
    wf_colibri_channel_list list;
    const char *bad = "{\"channels\":{}}";
    WF_CHECK(wf_colibri_parse_channels(bad, strlen(bad), &list) ==
             WF_ERR_PARSE);
    WF_CHECK(list.items == NULL && list.count == 0);
    WF_CHECK(wf_colibri_parse_channels(NULL, 0, &list) == WF_ERR_INVALID_ARG);
    wf_colibri_channel_list_free(NULL);
}

int main(void) {
    check_channels();
    check_errors();
    WF_TEST_SUMMARY();
}
