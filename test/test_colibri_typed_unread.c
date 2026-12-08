/* test_colibri_typed_unread.c -- wolfram/colibri_typed.h, listUnreadStatus. */

#include "wolfram/colibri_typed.h"

#include "test.h"

#include <string.h>

static void check_statuses(void) {
    const char *body =
        "{\"statuses\":["
        "{\"channel\":\"at://did:plc:a/space/x/y\",\"hasUnread\":true,"
        "\"unreadMentions\":2,\"cursor\":\"3kabc\"},"
        "{\"channel\":\"at:space/did:plc:a/x/"
        "z\",\"hasUnread\":false,\"unreadMentions\":0},"
        "{\"channel\":\"at:space/did:plc:a/x/q\",\"hasUnread\":true},"
        "{\"hasUnread\":true,\"unreadMentions\":1}]}";
    wf_colibri_unread_list list;
    WF_CHECK(wf_colibri_parse_unread_statuses(body, strlen(body), &list) ==
             WF_OK);
    WF_CHECK(list.count ==
             2); /* missing unreadMentions and missing channel skipped */
    WF_CHECK(strcmp(list.items[0].channel, "at:space/did:plc:a/x/y") == 0);
    WF_CHECK(list.items[0].has_unread && list.items[0].unread_mentions == 2);
    WF_CHECK(strcmp(list.items[0].cursor, "3kabc") == 0);
    WF_CHECK(!list.items[1].has_unread && list.items[1].unread_mentions == 0);
    WF_CHECK(list.items[1].cursor == NULL);
    wf_colibri_unread_list_free(&list);
    WF_CHECK(list.items == NULL && list.count == 0);
}

static void check_errors(void) {
    wf_colibri_unread_list list;
    const char *bad = "{\"statuses\":{}}";
    WF_CHECK(wf_colibri_parse_unread_statuses(bad, strlen(bad), &list) ==
             WF_ERR_PARSE);
    WF_CHECK(list.items == NULL && list.count == 0);
    WF_CHECK(wf_colibri_parse_unread_statuses(NULL, 0, &list) ==
             WF_ERR_INVALID_ARG);
    wf_colibri_unread_list_free(NULL);
}

int main(void) {
    check_statuses();
    check_errors();
    WF_TEST_SUMMARY();
}
