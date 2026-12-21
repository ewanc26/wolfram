/* test_colibri_host.c -- wolfram/colibri_host.h. */

#include "wolfram/colibri_host.h"

#include "test.h"

#include <string.h>

static void check_parse_mode(void) {
    const char *n = "{\"mode\":\"native\"}";
    const char *p = "{\"mode\":\"polyfill\"}";
    const char *m = "{\"mode\":\"migrating\"}";
    WF_CHECK(wf_colibri_parse_host_mode(n, strlen(n)) ==
             WF_COLIBRI_HOST_NATIVE);
    WF_CHECK(wf_colibri_parse_host_mode(p, strlen(p)) ==
             WF_COLIBRI_HOST_POLYFILL);
    WF_CHECK(wf_colibri_parse_host_mode(m, strlen(m)) ==
             WF_COLIBRI_HOST_MIGRATING);

    const char *x = "{\"mode\":\"future\"}";
    const char *arr = "[]";
    const char *bad = "{nope";
    WF_CHECK(wf_colibri_parse_host_mode(x, strlen(x)) ==
             WF_COLIBRI_HOST_UNKNOWN);
    WF_CHECK(wf_colibri_parse_host_mode(arr, strlen(arr)) ==
             WF_COLIBRI_HOST_UNKNOWN);
    WF_CHECK(wf_colibri_parse_host_mode(bad, strlen(bad)) ==
             WF_COLIBRI_HOST_UNKNOWN);
    WF_CHECK(wf_colibri_parse_host_mode(NULL, 0) == WF_COLIBRI_HOST_UNKNOWN);
}

static void check_routing(void) {
    WF_CHECK(wf_colibri_write_via_pds(WF_COLIBRI_HOST_NATIVE));
    WF_CHECK(wf_colibri_write_via_pds(WF_COLIBRI_HOST_UNKNOWN));
    WF_CHECK(!wf_colibri_write_via_pds(WF_COLIBRI_HOST_POLYFILL));
    WF_CHECK(!wf_colibri_write_via_pds(WF_COLIBRI_HOST_MIGRATING));
}

static void check_mismatch(void) {
    WF_CHECK(wf_colibri_host_mismatch("RepoNotHosted", 400));
    WF_CHECK(wf_colibri_host_mismatch("MethodNotImplemented", 400));
    WF_CHECK(wf_colibri_host_mismatch("SpacesUnsupported", 400));
    WF_CHECK(wf_colibri_host_mismatch(NULL, 501));
    WF_CHECK(!wf_colibri_host_mismatch("InvalidRequest", 400));
    WF_CHECK(!wf_colibri_host_mismatch(NULL, 500));

    WF_CHECK(wf_colibri_space_unserved(
        "InvalidRequest",
        "No service configured for com.atproto.space.createRecord"));
    WF_CHECK(wf_colibri_space_unserved(
        "InvalidRequest",
        "No service configured for com.atproto.space.putRecord"));
    WF_CHECK(!wf_colibri_space_unserved(
        "InvalidRequest", "No service configured for com.example.thing"));
    WF_CHECK(!wf_colibri_space_unserved("InvalidRequest",
                                        "did and cid are required"));
    WF_CHECK(!wf_colibri_space_unserved(
        "RepoNotHosted",
        "No service configured for com.atproto.space.createRecord"));
    WF_CHECK(!wf_colibri_space_unserved(
        NULL, "No service configured for com.atproto.space.createRecord"));
    WF_CHECK(!wf_colibri_space_unserved("InvalidRequest", NULL));
}

static void check_canonical(void) {
    char out[128];
    WF_CHECK(wf_colibri_canonical_space("at://did:plc:a/space/x/y", out,
                                        sizeof out));
    WF_CHECK(strcmp(out, "at:space/did:plc:a/x/y") == 0);
    WF_CHECK(wf_colibri_canonical_space("at://did:plc:a/space/a/b/c/d/e", out,
                                        sizeof out));
    WF_CHECK(strcmp(out, "at:space/did:plc:a/a/b/c/d/e") == 0);
    /* Not 2 or 5 segments, or empty segments: left alone. */
    WF_CHECK(
        wf_colibri_canonical_space("at://did:plc:a/space/x", out, sizeof out));
    WF_CHECK(strcmp(out, "at://did:plc:a/space/x") == 0);
    WF_CHECK(wf_colibri_canonical_space("at://did:plc:a/space/x//y", out,
                                        sizeof out));
    WF_CHECK(strcmp(out, "at://did:plc:a/space/x//y") == 0);
    WF_CHECK(
        wf_colibri_canonical_space("at:space/did:plc:a/x/y", out, sizeof out));
    WF_CHECK(strcmp(out, "at:space/did:plc:a/x/y") == 0);
    WF_CHECK(wf_colibri_canonical_space(NULL, out, sizeof out));
    WF_CHECK(out[0] == '\0');
    WF_CHECK(!wf_colibri_canonical_space("at://did:plc:a/space/x/y", out, 8));
    WF_CHECK(!wf_colibri_canonical_space("x", NULL, 4));
    WF_CHECK(!wf_colibri_canonical_space("x", out, 0));
}

int main(void) {
    check_parse_mode();
    check_routing();
    check_mismatch();
    check_canonical();
    WF_TEST_SUMMARY();
}
