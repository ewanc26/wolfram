/*
 * test_feed_typed.c — tests for the typed feed parser (getTimeline shape).
 */

#include "wolfram/feed_typed.h"
#include "wolfram/muted_words.h"
#include "wolfram/moderation.h"
#include "test.h"

#include <cJSON.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef WF_TEST_FIXTURE_DIR
#define WF_TEST_FIXTURE_DIR "test/fixtures"
#endif

static char *read_entire_file(const char *path, size_t *len_out) {
    FILE *fp = fopen(path, "rb");
    char *buf = NULL;
    long size;
    size_t len;

    if (!fp) return NULL;
    if (fseek(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        return NULL;
    }
    size = ftell(fp);
    if (size < 0) {
        fclose(fp);
        return NULL;
    }
    if (fseek(fp, 0, SEEK_SET) != 0) {
        fclose(fp);
        return NULL;
    }

    len = (size_t)size;
    buf = malloc(len + 1);
    if (!buf) {
        fclose(fp);
        return NULL;
    }
    if (len > 0 && fread(buf, 1, len, fp) != len) {
        free(buf);
        fclose(fp);
        return NULL;
    }
    buf[len] = '\0';
    fclose(fp);
    if (len_out) *len_out = len;
    return buf;
}

static char *load_fixture(const char *name, size_t *len_out) {
    char path[1024];
    snprintf(path, sizeof(path), "%s/%s", WF_TEST_FIXTURE_DIR, name);
    return read_entire_file(path, len_out);
}

/* The author's `viewer.following` reaches every parser of a postView, and is
 * what an exclude-following muted word needs. */
#define FOLLOW_URI "at://did:plc:me/app.bsky.graph.follow/3k"
#define POST_BY(author_viewer)                                                 \
    "{\"uri\":\"at://did:plc:a/app.bsky.feed.post/1\",\"cid\":\"c\","          \
    "\"author\":{\"did\":\"did:plc:a\",\"handle\":\"a.test\"" author_viewer    \
    "},"                                                                       \
    "\"record\":{\"text\":\"spoiler\"}}"

static void test_author_following(void) {
    static const char followed[] =
        POST_BY(",\"viewer\":{\"following\":\"" FOLLOW_URI "\"}");
    static const char *const not_followed[] = {
        POST_BY(""),
        POST_BY(",\"viewer\":{}"),
        POST_BY(",\"viewer\":{\"following\":true}"),
        POST_BY(",\"viewer\":null"),
        /* The post's own viewer is not the author's. */
        "{\"viewer\":{\"following\":\"" FOLLOW_URI "\"},"
        "\"author\":{\"did\":\"did:plc:a\"}}",
    };
    char json[1024];
    wf_agent_feed_list feed = {0};
    wf_agent_post_list posts = {0};

    snprintf(json, sizeof json, "{\"feed\":[{\"post\":%s}]}", followed);
    WF_CHECK(wf_agent_parse_feed(json, strlen(json), &feed) == WF_OK);
    WF_CHECK(feed.item_count == 1);
    if (feed.item_count == 1) {
        const char *uri = feed.items[0].post.author_following;
        WF_CHECK(uri != NULL && strcmp(uri, FOLLOW_URI) == 0);
    }
    wf_agent_feed_list_free(&feed);

    snprintf(json, sizeof json, "{\"posts\":[%s]}", followed);
    WF_CHECK(wf_agent_parse_posts(json, strlen(json), &posts) == WF_OK);
    WF_CHECK(posts.post_count == 1);
    if (posts.post_count == 1) {
        const char *uri = posts.posts[0].author_following;
        WF_CHECK(uri != NULL && strcmp(uri, FOLLOW_URI) == 0);

        wf_muted_list muted = {0};
        WF_CHECK(wf_muted_list_add(&muted, "spoiler", true, false, true, NULL));
        WF_CHECK(!wf_muted_list_match(&muted, "spoiler", NULL, 0,
                                      posts.posts[0].author_following != NULL));
        WF_CHECK(wf_muted_list_match(&muted, "spoiler", NULL, 0, false));
    }
    wf_agent_post_list_free(&posts);

    for (size_t i = 0; i < sizeof not_followed / sizeof not_followed[0]; i++) {
        snprintf(json, sizeof json, "{\"posts\":[%s]}", not_followed[i]);
        WF_CHECK(wf_agent_parse_posts(json, strlen(json), &posts) == WF_OK);
        WF_CHECK(posts.post_count == 1);
        if (posts.post_count == 1)
            WF_CHECK(posts.posts[0].author_following == NULL);
        wf_agent_post_list_free(&posts);
    }
}

int main(void) {
    test_author_following();
    /* Invalid args. */
    wf_agent_feed_list list = {0};
    WF_CHECK(wf_agent_parse_feed(NULL, 0, &list) == WF_ERR_INVALID_ARG);
    WF_CHECK(wf_agent_parse_feed("{}", 2, NULL) == WF_ERR_INVALID_ARG);

    /* Malformed JSON. */
    WF_CHECK(wf_agent_parse_feed("{not json", 8, &list) == WF_ERR_PARSE);

    /* Missing required `feed` array. */
    WF_CHECK(wf_agent_parse_feed("{\"cursor\":\"x\"}", 14, &list) ==
             WF_ERR_PARSE);

    /* Parse the fixture. */
    size_t len = 0;
    char *json = load_fixture("timeline.json", &len);
    WF_CHECK(json != NULL);

    if (json) {
        wf_status st = wf_agent_parse_feed(json, len, &list);
        WF_CHECK(st == WF_OK);
        WF_CHECK(list.item_count == 3);
        WF_CHECK(list.cursor && strcmp(list.cursor, "cursor-abc-123") == 0);

        /* Item 0: simple post with viewer.like. */
        wf_agent_feed_item *it0 = &list.items[0];
        WF_CHECK(strcmp(it0->post.uri,
                        "at://did:plc:alice/app.bsky.feed.post/aaa111") == 0);
        WF_CHECK(strcmp(it0->post.cid, "bafyreighpostaaaa1111111111111111111111"
                                       "111111111111111111aaa") == 0);
        WF_CHECK(strcmp(it0->post.author.did, "did:plc:alice") == 0);
        WF_CHECK(strcmp(it0->post.author.handle, "alice.bsky.social") == 0);
        WF_CHECK(strcmp(it0->post.author.display_name, "Alice") == 0);
        WF_CHECK(it0->post.record != NULL);
        WF_CHECK(it0->post.embed == NULL);
        WF_CHECK(it0->post.has_reply_count && it0->post.reply_count == 3);
        WF_CHECK(it0->post.has_repost_count && it0->post.repost_count == 5);
        WF_CHECK(it0->post.has_like_count && it0->post.like_count == 42);
        WF_CHECK(it0->post.has_quote_count && it0->post.quote_count == 1);
        WF_CHECK(strcmp(it0->post.indexed_at, "2024-01-01T00:00:01.000Z") == 0);
        WF_CHECK(it0->post.viewer.like &&
                 strcmp(it0->post.viewer.like,
                        "at://did:plc:me/app.bsky.feed.like/like1") == 0);
        WF_CHECK(it0->post.viewer.has_reply_disabled &&
                 it0->post.viewer.reply_disabled == 0);
        WF_CHECK(it0->reason == NULL);
        WF_CHECK(it0->reply == NULL);

        /* Item 1: post with embed + reply ref + feedContext. */
        wf_agent_feed_item *it1 = &list.items[1];
        WF_CHECK(it1->post.embed != NULL);
        WF_CHECK(it1->post.has_bookmark_count && it1->post.bookmark_count == 2);
        WF_CHECK(it1->reply != NULL);
        WF_CHECK(it1->feed_context &&
                 strcmp(it1->feed_context, "ctx-bob-42") == 0);

        /* Item 2: reason repost + viewer.repost/bookmarked/pinned. */
        wf_agent_feed_item *it2 = &list.items[2];
        WF_CHECK(it2->reason != NULL);
        WF_CHECK(it2->post.viewer.repost &&
                 strcmp(it2->post.viewer.repost,
                        "at://did:plc:me/app.bsky.feed.repost/myrepost") == 0);
        WF_CHECK(it2->post.viewer.has_bookmarked &&
                 it2->post.viewer.bookmarked == 1);
        WF_CHECK(it2->post.viewer.has_pinned && it2->post.viewer.pinned == 0);
        WF_CHECK(it2->post.has_like_count && it2->post.like_count == 100);

        wf_agent_feed_list_free(&list);
        WF_CHECK(list.items == NULL);
        WF_CHECK(list.item_count == 0);
        WF_CHECK(list.cursor == NULL);

        free(json);
    }

    /* Wrapper arg validation (no network; NULL agent/args rejected). */
    wf_agent *agent = wf_agent_new("https://example.com");
    WF_CHECK(agent != NULL);
    wf_agent_feed_list wlist = {0};
    WF_CHECK(wf_agent_get_timeline_typed(NULL, 10, NULL, &wlist) ==
             WF_ERR_INVALID_ARG);
    WF_CHECK(wf_agent_get_timeline_typed(agent, 10, NULL, NULL) ==
             WF_ERR_INVALID_ARG);
    WF_CHECK(wf_agent_get_timeline_typed(agent, 101, NULL, &wlist) ==
             WF_ERR_INVALID_ARG);
    WF_CHECK(wf_agent_get_author_feed_typed(agent, NULL, 10, NULL, NULL,
                                            NULL) == WF_ERR_INVALID_ARG);
    WF_CHECK(wf_agent_get_quotes_typed(agent, NULL, 10, NULL, &wlist) ==
             WF_ERR_INVALID_ARG);
    WF_CHECK(wf_agent_get_quotes_typed(agent, "at://x", 10, NULL, NULL) ==
             WF_ERR_INVALID_ARG);
    WF_CHECK(wf_agent_get_author_feed_typed(agent, "did:plc:alice", 101, NULL,
                                            NULL,
                                            &wlist) == WF_ERR_INVALID_ARG);
    /* filter must be one of the upstream enum values */
    WF_CHECK(wf_agent_get_author_feed_typed(agent, "did:plc:alice", 10, NULL,
                                            "not_a_real_filter",
                                            &wlist) == WF_ERR_INVALID_ARG);
    WF_CHECK(wf_agent_get_quotes_typed(agent, "at://x", 101, NULL, &wlist) ==
             WF_ERR_INVALID_ARG);

    /* quotes body uses the "posts" key (same feedViewPost shape as feed). */
    {
        size_t qlen = 0;
        char *qjson = load_fixture("quotes.json", &qlen);
        WF_CHECK(qjson != NULL);
        if (qjson) {
            wf_agent_feed_list qlist = {0};
            WF_CHECK(wf_agent_parse_feed_key(qjson, qlen, "posts", &qlist) ==
                     WF_OK);
            WF_CHECK(qlist.item_count == 1);
            if (qlist.item_count == 1) {
                WF_CHECK(qlist.items[0].post.uri &&
                         strstr(qlist.items[0].post.uri, "quoted1") != NULL);
                WF_CHECK(qlist.items[0].post.has_like_count &&
                         qlist.items[0].post.like_count == 3);
            }
            wf_agent_feed_list_free(&qlist);
            free(qjson);
        }
    }
    wf_agent_free(agent);

    /* feed skeleton limit bounds */
    {
        wf_agent_skeleton_list slist = {0};
        wf_agent *sentinel = (wf_agent *)1;
        WF_CHECK(wf_agent_get_feed_skeleton_typed(sentinel, "at://x", 101, NULL,
                                                  &slist) ==
                 WF_ERR_INVALID_ARG);
    }

    /* getPosts: bare array of postView under "posts". */
    {
        size_t plen = 0;
        char *pjson = load_fixture("posts.json", &plen);
        WF_CHECK(pjson != NULL);
        if (pjson) {
            wf_agent_post_list plist = {0};
            WF_CHECK(wf_agent_parse_posts(pjson, plen, &plist) == WF_OK);
            WF_CHECK(plist.post_count == 2);
            if (plist.post_count == 2) {
                WF_CHECK(plist.posts[0].uri &&
                         strstr(plist.posts[0].uri, "postA") != NULL);
                WF_CHECK(plist.posts[0].has_like_count &&
                         plist.posts[0].like_count == 7);
                WF_CHECK(plist.posts[0].record != NULL);
                WF_CHECK(plist.posts[0].author.handle &&
                         strcmp(plist.posts[0].author.handle,
                                "alice.bsky.social") == 0);
                WF_CHECK(plist.posts[1].like_count == 0 &&
                         plist.posts[1].has_like_count == 0);
                WF_CHECK(plist.posts[1].author.display_name == NULL);
            }
            wf_agent_post_list_free(&plist);
            WF_CHECK(plist.posts == NULL && plist.post_count == 0);
            free(pjson);
        }
    }

    /* getFeedSkeleton: array of {post, reason?} under "feed". */
    {
        size_t slen = 0;
        char *sjson = load_fixture("feed_skeleton.json", &slen);
        WF_CHECK(sjson != NULL);
        if (sjson) {
            wf_agent_skeleton_list slist = {0};
            WF_CHECK(wf_agent_parse_feed_skeleton(sjson, slen, &slist) ==
                     WF_OK);
            WF_CHECK(slist.post_count == 2);
            WF_CHECK(slist.cursor &&
                     strcmp(slist.cursor, "skeleton-cursor-5") == 0);
            WF_CHECK(slist.req_id && strcmp(slist.req_id, "req-xyz-987") == 0);
            if (slist.post_count == 2) {
                WF_CHECK(slist.posts[0].post &&
                         strstr(slist.posts[0].post, "sk1") != NULL);
                WF_CHECK(slist.posts[0].reason != NULL);
                WF_CHECK(slist.posts[1].reason == NULL);
                WF_CHECK(slist.posts[1].post &&
                         strstr(slist.posts[1].post, "sk2") != NULL);
            }
            wf_agent_skeleton_list_free(&slist);
            free(sjson);
        }
    }

    /* describeFeedGenerator: did + feeds[] + owned links. */
    {
        size_t dlen = 0;
        char *djson = load_fixture("describe_feed_generator.json", &dlen);
        WF_CHECK(djson != NULL);
        if (djson) {
            wf_agent_feed_gen_describe desc = {0};
            WF_CHECK(wf_agent_parse_describe_feed_generator(djson, dlen,
                                                            &desc) == WF_OK);
            WF_CHECK(desc.did && strcmp(desc.did, "did:plc:generator1") == 0);
            WF_CHECK(desc.feed_count == 2);
            if (desc.feed_count == 2) {
                WF_CHECK(desc.feeds[0].uri &&
                         strstr(desc.feeds[0].uri, "hot") != NULL);
                WF_CHECK(desc.feeds[1].uri &&
                         strstr(desc.feeds[1].uri, "new") != NULL);
            }
            WF_CHECK(desc.links != NULL);
            wf_agent_feed_gen_describe_free(&desc);
            WF_CHECK(desc.did == NULL && desc.feeds == NULL &&
                     desc.feed_count == 0 && desc.links == NULL);
            free(djson);
        }
    }

    /* Parser arg validation for the new endpoints. */
    {
        wf_agent_post_list plist = {0};
        WF_CHECK(wf_agent_parse_posts(NULL, 0, &plist) == WF_ERR_INVALID_ARG);
        WF_CHECK(wf_agent_parse_posts("{}", 2, NULL) == WF_ERR_INVALID_ARG);
        WF_CHECK(wf_agent_parse_posts("not json", 8, &plist) == WF_ERR_PARSE);
        WF_CHECK(wf_agent_parse_posts("{\"cursor\":\"x\"}", 13, &plist) ==
                 WF_ERR_PARSE);

        wf_agent_skeleton_list slist = {0};
        WF_CHECK(wf_agent_parse_feed_skeleton(NULL, 0, &slist) ==
                 WF_ERR_INVALID_ARG);
        WF_CHECK(wf_agent_parse_feed_skeleton("{}", 2, NULL) ==
                 WF_ERR_INVALID_ARG);
        WF_CHECK(wf_agent_parse_feed_skeleton("{}", 2, &slist) == WF_ERR_PARSE);

        wf_agent_feed_gen_describe desc = {0};
        WF_CHECK(wf_agent_parse_describe_feed_generator(NULL, 0, &desc) ==
                 WF_ERR_INVALID_ARG);
        WF_CHECK(wf_agent_parse_describe_feed_generator("{}", 2, NULL) ==
                 WF_ERR_INVALID_ARG);
        WF_CHECK(wf_agent_parse_describe_feed_generator("not json", 8, &desc) ==
                 WF_ERR_PARSE);
    }

    /* Wrapper arg validation (offline; NULL agent/args rejected). */
    {
        wf_agent *a = wf_agent_new("https://example.com");
        WF_CHECK(a != NULL);
        const char *uris[] = {"at://did:plc:alice/app.bsky.feed.post/x"};
        wf_agent_post_list plist = {0};
        WF_CHECK(wf_agent_get_posts_typed(NULL, uris, 1, &plist) ==
                 WF_ERR_INVALID_ARG);
        WF_CHECK(wf_agent_get_posts_typed(a, NULL, 1, &plist) ==
                 WF_ERR_INVALID_ARG);
        WF_CHECK(wf_agent_get_posts_typed(a, uris, 0, &plist) ==
                 WF_ERR_INVALID_ARG);
        WF_CHECK(wf_agent_get_posts_typed(a, uris, 1, NULL) ==
                 WF_ERR_INVALID_ARG);

        wf_agent_skeleton_list slist = {0};
        WF_CHECK(wf_agent_get_feed_skeleton_typed(
                     NULL, "at://x", 10, NULL, &slist) == WF_ERR_INVALID_ARG);
        WF_CHECK(wf_agent_get_feed_skeleton_typed(a, NULL, 10, NULL, &slist) ==
                 WF_ERR_INVALID_ARG);
        WF_CHECK(wf_agent_get_feed_skeleton_typed(a, "at://x", 10, NULL,
                                                  NULL) == WF_ERR_INVALID_ARG);

        wf_agent_feed_gen_describe desc = {0};
        WF_CHECK(wf_agent_describe_feed_generator_typed(NULL, &desc) ==
                 WF_ERR_INVALID_ARG);
        WF_CHECK(wf_agent_describe_feed_generator_typed(a, NULL) ==
                 WF_ERR_INVALID_ARG);
        wf_agent_free(a);
    }

    /* Post and author labels are kept, and read by the moderation parser;
     * a non-array `labels` is dropped rather than kept as something else. */
    {
        const char *lj =
            "{\"feed\":[{\"post\":{\"uri\":\"at://did:plc:a/app.bsky.feed."
            "post/1\",\"cid\":\"c\",\"author\":{\"did\":\"did:plc:a\","
            "\"handle\":\"a.test\",\"labels\":[{\"src\":\"did:plc:l\","
            "\"uri\":\"did:plc:a\",\"val\":\"!warn\"}]},\"record\":{},"
            "\"labels\":[{\"src\":\"did:plc:l\",\"uri\":\"at://x\","
            "\"val\":\"porn\"},{\"src\":\"did:plc:l\"}],"
            "\"indexedAt\":\"2026-01-01T00:00:00Z\"}},"
            "{\"post\":{\"uri\":\"at://did:plc:a/app.bsky.feed.post/2\","
            "\"cid\":\"c\",\"author\":{\"did\":\"did:plc:a\","
            "\"handle\":\"a.test\"},\"record\":{},\"labels\":\"bad\","
            "\"indexedAt\":\"2026-01-01T00:00:00Z\"}}]}";
        wf_agent_feed_list ll = {0};
        WF_CHECK(wf_agent_parse_feed(lj, strlen(lj), &ll) == WF_OK);
        WF_CHECK(ll.item_count == 2);
        if (ll.item_count == 2) {
            wf_mod_label *labs = NULL;
            size_t n = 0;
            WF_CHECK(wf_mod_labels_from_cjson(
                         &labs, &n, ll.items[0].post.labels) == WF_OK);
            WF_CHECK(n == 1 && strcmp(labs[0].val, "porn") == 0);
            wf_mod_labels_free(labs, n);
            WF_CHECK(wf_mod_labels_from_cjson(
                         &labs, &n, ll.items[0].post.author_labels) == WF_OK);
            WF_CHECK(n == 1 && strcmp(labs[0].val, "!warn") == 0);
            wf_mod_labels_free(labs, n);
            WF_CHECK(ll.items[1].post.labels == NULL);
            WF_CHECK(ll.items[1].post.author_labels == NULL);
            WF_CHECK(wf_mod_labels_from_cjson(&labs, &n, NULL) ==
                     WF_ERR_INVALID_ARG);
        }
        wf_agent_feed_list_free(&ll);
    }

    WF_TEST_SUMMARY();
}
