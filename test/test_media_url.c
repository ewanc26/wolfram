/* test_media_url.c -- wolfram/media_url.h. */

#include "wolfram/media_url.h"

#include "test.h"

#include <string.h>

#define BASE                                                                   \
    "https://pds.example/xrpc/"                                                \
    "blob.get?viewer=did:plc:v&exp=1796300100&sig=abc"

static void check_set_variant(void) {
    char out[256];
    WF_CHECK(wf_media_url_set_variant(BASE, "thumbnail", out, sizeof out));
    WF_CHECK(strcmp(out, BASE "&variant=thumbnail") == 0);

    WF_CHECK(wf_media_url_set_variant(BASE "&variant=timeline", "thumbnail",
                                      out, sizeof out));
    WF_CHECK(strcmp(out, BASE "&variant=thumbnail") == 0);

    WF_CHECK(wf_media_url_set_variant("https://x.test/b?did=d#frag",
                                      "thumbnail", out, sizeof out));
    WF_CHECK(strcmp(out, "https://x.test/b?did=d&variant=thumbnail#frag") == 0);

    /* Unsigned link (no query) is not rewritten. */
    WF_CHECK(!wf_media_url_set_variant("https://x.test/b", "thumbnail", out,
                                       sizeof out));
    WF_CHECK(out[0] == '\0');
    /* Does not fit. */
    WF_CHECK(!wf_media_url_set_variant(BASE, "thumbnail", out, 16));
    WF_CHECK(out[0] == '\0');
    /* NULL arguments and zero capacity. */
    WF_CHECK(!wf_media_url_set_variant(NULL, "thumbnail", out, sizeof out));
    WF_CHECK(!wf_media_url_set_variant(BASE, NULL, out, sizeof out));
    WF_CHECK(!wf_media_url_set_variant(BASE, "thumbnail", NULL, sizeof out));
    WF_CHECK(!wf_media_url_set_variant(BASE, "thumbnail", out, 0));
}

static void check_expiry(void) {
    WF_CHECK(wf_media_url_expiry(BASE) == 1796300100);
    WF_CHECK(wf_media_url_expiry("https://x.test/b?exp=") == 0);
    WF_CHECK(wf_media_url_expiry("https://x.test/b?exp=12a") == 0);
    WF_CHECK(wf_media_url_expiry("https://x.test/b") == 0);
    WF_CHECK(wf_media_url_expiry(NULL) == 0);
    WF_CHECK(wf_media_url_expiry("https://x.test/b?exp=99999999999999999999") ==
             0);
    /* A value named like exp but longer is not exp. */
    WF_CHECK(wf_media_url_expiry("https://x.test/b?expx=5") == 0);
}

static void check_key(void) {
    char out[128];
    WF_CHECK(wf_media_url_key(
        "https://pds.example/blob.get?did=did:plc:abc&cid=bafy1&sig=x", out,
        sizeof out));
    WF_CHECK(strcmp(out, "did:plc:abc bafy1") == 0);
    WF_CHECK(!wf_media_url_key("https://pds.example/blob.get?did=did:plc:abc",
                               out, sizeof out));
    WF_CHECK(out[0] == '\0');
    WF_CHECK(!wf_media_url_key("https://pds.example/blob.get?cid=bafy1", out,
                               sizeof out));
    WF_CHECK(!wf_media_url_key(NULL, out, sizeof out));
    WF_CHECK(!wf_media_url_key("https://x.test/?did=a&cid=b", NULL, 16));
    /* "a b" needs 4 bytes including NUL. */
    WF_CHECK(!wf_media_url_key("https://x.test/?did=a&cid=b", out, 3));
    WF_CHECK(wf_media_url_key("https://x.test/?did=a&cid=b", out, 4));
}

int main(void) {
    check_set_variant();
    check_expiry();
    check_key();
    WF_TEST_SUMMARY();
}
