/* test_colibri_typed_messages.c -- wolfram/colibri_typed.h, listMessages. */

#include "wolfram/colibri_typed.h"

#include "test.h"

#include <string.h>

static const char *BODY =
    "{\"messages\":["
    "{\"uri\":\"at://did:plc:a/x/"
    "1\",\"rkey\":\"1\",\"createdAt\":\"2026-12-01T10:00:00Z\","
    "\"author\":{\"did\":\"did:plc:a\",\"handle\":\"a.test\",\"displayName\":"
    "\"Ann\"},"
    "\"text\":\"hi\",\"updatedAt\":\"2026-12-01T10:01:00Z\","
    "\"attachments\":[{\"url\":\"https://m/1\",\"mimeType\":\"image/"
    "png\",\"width\":4,"
    "\"height\":3,\"size\":10,\"spoiler\":true,\"alt\":\"pic\"},{\"url\":\"\","
    "\"mimeType\":\"x\"}],"
    "\"embeds\":[{\"uri\":\"https://l.test/a\",\"title\":\"T\","
    "\"image\":{\"url\":\"https://i/1\",\"width\":8,\"height\":6}}],"
    "\"suppressedEmbeds\":[\"https://s.test\"],"
    "\"labels\":[{\"val\":\"embeds-suppressed\",\"scope\":[\"https://"
    "q.test\"]}],"
    "\"forward\":{\"sourceName\":\"Src\",\"text\":\"fwd\","
    "\"attachments\":[{\"url\":\"https://m/2\",\"mimeType\":\"video/mp4\"}],"
    "\"embeds\":[{\"uri\":\"https://f.test\"}]}},"
    "{\"uri\":\"at://did:plc:a/x/2\",\"createdAt\":\"2026-12-01T10:02:00Z\","
    "\"author\":{\"did\":\"did:plc:b\"}},"
    "{\"createdAt\":\"x\",\"author\":{\"did\":\"did:plc:c\"}},"
    "{\"uri\":\"at://did:plc:a/x/4\",\"createdAt\":\"x\"}"
    "]}";

static void check_messages(void) {
    wf_colibri_message_list list;
    WF_CHECK(wf_colibri_parse_messages(BODY, strlen(BODY), &list) == WF_OK);
    WF_CHECK(list.count ==
             2); /* the two entries missing uri/author/createdAt are skipped */

    wf_colibri_message *m = &list.items[0];
    WF_CHECK(strcmp(m->uri, "at://did:plc:a/x/1") == 0);
    WF_CHECK(strcmp(m->author_display_name, "Ann") == 0);
    WF_CHECK(strcmp(m->text, "hi") == 0);
    WF_CHECK(m->updated_at != NULL);
    WF_CHECK(m->attachments.count == 1); /* the blank-url entry is not kept */
    WF_CHECK(m->attachments.items[0].width == 4 &&
             m->attachments.items[0].height == 3);
    WF_CHECK(m->attachments.items[0].size == 10 &&
             m->attachments.items[0].spoiler);
    WF_CHECK(m->embeds.count == 1);
    WF_CHECK(strcmp(m->embeds.items[0].image_url, "https://i/1") == 0);
    WF_CHECK(m->embeds.items[0].image_width == 8);
    WF_CHECK(m->suppressed_count == 1);
    WF_CHECK(m->labels.count == 1 && m->labels.items[0].scope_nonempty);
    WF_CHECK(strcmp(m->labels.items[0].scope[0], "https://q.test") == 0);
    WF_CHECK(m->forward != NULL);
    WF_CHECK(strcmp(m->forward->source_name, "Src") == 0);
    WF_CHECK(m->forward->attachments.count == 1);
    WF_CHECK(m->forward->embeds.count == 1);
    WF_CHECK(m->forward->embeds.items[0].image_url == NULL);

    wf_colibri_message *n = &list.items[1];
    WF_CHECK(n->rkey == NULL && n->author_handle == NULL && n->text == NULL);
    WF_CHECK(n->updated_at == NULL && n->forward == NULL);
    WF_CHECK(n->attachments.count == 0 && n->embeds.count == 0);
    WF_CHECK(n->suppressed_count == 0 && n->labels.count == 0);

    wf_colibri_message_list_free(&list);
    WF_CHECK(list.items == NULL && list.count == 0);
}

static void check_errors(void) {
    wf_colibri_message_list list;
    const char *bad = "{\"messages\":{}}";
    WF_CHECK(wf_colibri_parse_messages(bad, strlen(bad), &list) ==
             WF_ERR_PARSE);
    WF_CHECK(list.items == NULL && list.count == 0);
    WF_CHECK(wf_colibri_parse_messages(NULL, 0, &list) == WF_ERR_INVALID_ARG);
    wf_colibri_message_list_free(NULL);
}

int main(void) {
    check_messages();
    check_errors();
    WF_TEST_SUMMARY();
}
