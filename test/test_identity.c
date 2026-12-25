/**
 * test_identity.c — unit tests for identity module.
 *
 * Tests DID method sniffing, DID document handling, and argument
 * validation. Network-dependent resolution tests are not included here
 * (they're slow, flaky, and belong in integration tests if needed).
 */

#include "wolfram/identity.h"
#include "wolfram/xrpc.h"
#include "test.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef WF_TEST_FIXTURE_DIR
#define WF_TEST_FIXTURE_DIR "test/fixtures"
#endif

/* DID document served by the offline test handler below. */
static const char *g_did_doc = NULL;
/* Incremented on every request the handler actually serves -- lets the
 * cache tests below tell a cache hit (no request reaches the handler) from
 * a miss (it does) without needing to inspect the cache's internals. */
static int g_did_doc_requests = 0;
/* When non-zero, the handler fails the request instead of serving
 * g_did_doc, for testing the stale-cache fallback on a fetch error. */
static int g_did_doc_fail = 0;

/* Test seam handler (see wf_xrpc_set_handler): returns the canned DID
 * document for any GET, so wf_did_resolve / wf_did_resolve_service can be
 * exercised without network I/O. */
static wf_status did_doc_handler(void *userdata, const char *method,
                                 const char *url, const char *content_type,
                                 const char *body, size_t body_len,
                                 const wf_http_header *headers,
                                 size_t header_count, wf_response *out) {
    (void)userdata;
    (void)method;
    (void)url;
    (void)content_type;
    (void)body;
    (void)body_len;
    (void)headers;
    (void)header_count;

    g_did_doc_requests++;
    if (g_did_doc_fail) {
        out->status = 500;
        return WF_ERR_HTTP;
    }

    size_t len = strlen(g_did_doc);
    out->body = malloc(len + 1);
    if (!out->body) {
        return WF_ERR_ALLOC;
    }
    memcpy(out->body, g_did_doc, len + 1);
    out->body_len = len;
    out->status = 200;
    return WF_OK;
}

static char *read_entire_file(const char *path, size_t *len_out) {
    FILE *fp = fopen(path, "rb");
    char *buf = NULL;
    long size;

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

    size_t len = (size_t)size;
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

/* Helper to create a minimal client for testing argument validation. */
static wf_xrpc_client *test_client(void) {
    return wf_xrpc_client_new("https://example.com");
}

static long g_refusal_status = 0;

static wf_status refusal_handler(void *userdata, const char *method,
                                 const char *url, const char *content_type,
                                 const char *body, size_t body_len,
                                 const wf_http_header *headers,
                                 size_t header_count, wf_response *out) {
    (void)userdata;
    (void)method;
    (void)url;
    (void)content_type;
    (void)body;
    (void)body_len;
    (void)headers;
    (void)header_count;
    out->status = g_refusal_status;
    return WF_ERR_HTTP;
}

/* The HTTP status behind a refused DID lookup reaches the caller. */
static void test_resolve_raw_status(void) {
    wf_xrpc_client *client = wf_xrpc_client_new("https://example.com");
    char *json = NULL;
    long status = -1;

    wf_did_cache_clear();
    wf_xrpc_set_handler(client, refusal_handler, NULL);
    g_refusal_status = 410;
    WF_CHECK(wf_did_resolve_raw_status(client, "did:plc:gone", &json,
                                       &status) == WF_ERR_HTTP);
    WF_CHECK(status == 410 && json == NULL);
    g_refusal_status = 503;
    WF_CHECK(wf_did_resolve_raw_status(client, "did:plc:gone", &json,
                                       &status) == WF_ERR_HTTP);
    WF_CHECK(status == 503);
    WF_CHECK(wf_did_resolve_raw_status(client, "did:plc:gone", &json, NULL) ==
             WF_ERR_HTTP);
    status = -1;
    WF_CHECK(wf_did_resolve_raw_status(NULL, "did:plc:gone", &json, &status) ==
             WF_ERR_INVALID_ARG);
    WF_CHECK(status == 0);
    wf_xrpc_client_free(client);
}

static char *test_strdup(const char *s) {
    if (!s) return NULL;
    size_t n = strlen(s) + 1;
    char *b = malloc(n);
    if (b) memcpy(b, s, n);
    return b;
}

/* Records the URL the handler was called with (for asserting did:web URL
 * construction) and returns the canned DID document. */
static char *g_last_url = NULL;

static wf_status did_doc_url_handler(void *userdata, const char *method,
                                     const char *url, const char *content_type,
                                     const char *body, size_t body_len,
                                     const wf_http_header *headers,
                                     size_t header_count, wf_response *out) {
    (void)userdata;
    (void)method;
    (void)content_type;
    (void)body;
    (void)body_len;
    (void)headers;
    (void)header_count;

    free(g_last_url);
    g_last_url = test_strdup(url);

    size_t len = strlen(g_did_doc);
    out->body = malloc(len + 1);
    if (!out->body) {
        return WF_ERR_ALLOC;
    }
    memcpy(out->body, g_did_doc, len + 1);
    out->body_len = len;
    out->status = 200;
    return WF_OK;
}

/* Returns a configurable well-known atproto-did body (no trailing newline
 * required) so the well-known handle fallback can be exercised offline. */
static const char *g_well_known_body = NULL;
static size_t g_well_known_len = 0;

static wf_status well_known_handler(void *userdata, const char *method,
                                    const char *url, const char *content_type,
                                    const char *body, size_t body_len,
                                    const wf_http_header *headers,
                                    size_t header_count, wf_response *out) {
    (void)userdata;
    (void)method;
    (void)url;
    (void)content_type;
    (void)body;
    (void)body_len;
    (void)headers;
    (void)header_count;

    size_t len = g_well_known_len;
    out->body = malloc(len + 1);
    if (!out->body) {
        return WF_ERR_ALLOC;
    }
    memcpy(out->body, g_well_known_body, len);
    out->body[len] = '\0';
    out->body_len = len;
    out->status = 200;
    return WF_OK;
}

/* 1 when the did:plc directory is exactly `want`. */
static int plc_directory_is(const char *want) {
    char *got = NULL;
    int same;
    if (wf_did_plc_directory(&got) != WF_OK || !got) return 0;
    same = strcmp(got, want) == 0;
    free(got);
    return same;
}

/* DNS TXT seam (wf_handle_set_dns_txt_resolver): the embedding code answers. */
static int g_seam_calls = 0;
static char g_seam_qname[256];

static wf_status seam_dns_resolver(void *userdata, const char *qname,
                                   char **out_did) {
    (void)userdata;
    g_seam_calls++;
    snprintf(g_seam_qname, sizeof g_seam_qname, "%s", qname);
    *out_did = strdup("did:plc:seam");
    return *out_did ? WF_OK : WF_ERR_ALLOC;
}

/* The .well-known lookup refuses, so the DNS answer is the only one. */
static wf_status
refuse_well_known_handler(void *userdata, const char *method, const char *url,
                          const char *content_type, const char *body,
                          size_t body_len, const wf_http_header *headers,
                          size_t header_count, wf_response *out) {
    (void)userdata;
    (void)method;
    (void)url;
    (void)content_type;
    (void)body;
    (void)body_len;
    (void)headers;
    (void)header_count;
    out->status = 404;
    return WF_ERR_HTTP;
}

/* Both lookups answered by the caller: DNS by the resolver, .well-known by the
 * client's handler, with whatever each is told to say. */
typedef struct {
    wf_status dns;
    wf_status well_known;
    char url[256];
} seam_answers;

static wf_status answering_dns(void *userdata, const char *qname,
                               char **out_did) {
    (void)qname;
    (void)out_did;
    return ((const seam_answers *)userdata)->dns;
}

static wf_status answering_well_known(void *userdata, const char *method,
                                      const char *url, const char *content_type,
                                      const char *body, size_t body_len,
                                      const wf_http_header *headers,
                                      size_t header_count, wf_response *out) {
    (void)method;
    (void)content_type;
    (void)body;
    (void)body_len;
    (void)headers;
    (void)header_count;
    seam_answers *answers = userdata;
    snprintf(answers->url, sizeof answers->url, "%s", url);
    if (answers->well_known == WF_OK) {
        out->status = 200;
        out->body = strdup("did:plc:wellknown\n");
        out->body_len = out->body ? strlen(out->body) : 0;
    } else if (answers->well_known == WF_ERR_HTTP) {
        out->status = 404;
    }
    return answers->well_known;
}

static void test_both_lookups_mocked(wf_xrpc_client *client) {
    static const struct {
        wf_status dns, well_known, expected;
    } cases[] = {
        /* No DNS answer: the .well-known file decides. */
        {WF_ERR_NOT_FOUND, WF_OK, WF_OK},
        {WF_ERR_NETWORK, WF_OK, WF_OK},
        /* Offline, or partly: the caller hears it was the network. */
        {WF_ERR_NETWORK, WF_ERR_NETWORK, WF_ERR_NETWORK},
        {WF_ERR_NOT_FOUND, WF_ERR_NETWORK, WF_ERR_NETWORK},
        {WF_ERR_NETWORK, WF_ERR_HTTP, WF_ERR_NETWORK},
        /* No record, and the host answered that it has no file. */
        {WF_ERR_NOT_FOUND, WF_ERR_HTTP, WF_ERR_HTTP},
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        seam_answers answers = {cases[i].dns, cases[i].well_known, ""};
        wf_xrpc_set_handler(client, answering_well_known, &answers);
        wf_handle_set_dns_txt_resolver(answering_dns, &answers);
        char *did = NULL;
        WF_CHECK(wf_handle_resolve(client, "seam.test", &did) ==
                 cases[i].expected);
        WF_CHECK(strcmp(answers.url,
                        "https://seam.test/.well-known/atproto-did") == 0);
        if (cases[i].expected == WF_OK)
            WF_CHECK(did != NULL && strcmp(did, "did:plc:wellknown") == 0);
        else
            WF_CHECK(did == NULL);
        free(did);
    }
    wf_handle_set_dns_txt_resolver(NULL, NULL);
    wf_xrpc_set_handler(client, NULL, NULL);
}

/* Anything that is not a handle is refused before a lookup. */
static int g_lookups;

static wf_status counting_dns(void *userdata, const char *qname,
                              char **out_did) {
    (void)userdata;
    (void)qname;
    (void)out_did;
    g_lookups++;
    return WF_ERR_NOT_FOUND;
}

static wf_status counting_well_known(void *userdata, const char *method,
                                     const char *url, const char *content_type,
                                     const char *body, size_t body_len,
                                     const wf_http_header *headers,
                                     size_t header_count, wf_response *out) {
    (void)userdata;
    (void)method;
    (void)url;
    (void)content_type;
    (void)body;
    (void)body_len;
    (void)headers;
    (void)header_count;
    g_lookups++;
    out->status = 404;
    return WF_ERR_HTTP;
}

static void test_bad_handle_is_not_looked_up(wf_xrpc_client *client) {
    static const char *const bad[] = {
        "example.com:8443/a?b=",
        "user@example.com/path#",
        "example.com/path",
        "example.com:8443",
        "example.com?q=1",
        "example.com#f",
        "user@example.com",
        "exa%2Fmple.com",
        "example.com\r\nX: y",
        "exa mple.com",
        "127.0.0.1",
        "[::1]",
        "localhost",
        ".example.com",
        "example..com",
        "@example.com",
    };
    wf_xrpc_set_handler(client, counting_well_known, NULL);
    wf_handle_set_dns_txt_resolver(counting_dns, NULL);
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        char *did = NULL;
        g_lookups = 0;
        WF_CHECK(wf_handle_resolve(client, bad[i], &did) == WF_ERR_INVALID_ARG);
        WF_CHECK(g_lookups == 0);
        WF_CHECK(did == NULL);
        free(did);
    }
    /* A handle is still looked up both ways. */
    char *did = NULL;
    g_lookups = 0;
    WF_CHECK(wf_handle_resolve(client, "Alice.Example.com", &did) ==
             WF_ERR_HTTP);
    WF_CHECK(g_lookups == 2);
    wf_handle_set_dns_txt_resolver(NULL, NULL);
    wf_xrpc_set_handler(client, NULL, NULL);
}

int main(void) {
    /* This file resolves the same DID strings (e.g. "did:plc:chatdid")
     * repeatedly against many different hand-crafted documents via the
     * mock handler below -- it is testing resolution/parsing behavior,
     * not caching, so the DID document cache must be disabled or every
     * resolution past the first of a given DID would serve stale content
     * from an earlier sub-test instead of reaching the mock. */
    wf_did_cache_configure(0, 0);

    /* --- DID method sniffing --- */
    WF_CHECK(wf_did_method_of("did:plc:ofrbh253gwicbkc5nktqepol") ==
             WF_DID_METHOD_PLC);
    WF_CHECK(wf_did_method_of("did:web:example.com") == WF_DID_METHOD_WEB);
    WF_CHECK(wf_did_method_of("not-a-did") == WF_DID_METHOD_UNKNOWN);
    WF_CHECK(wf_did_method_of(NULL) == WF_DID_METHOD_UNKNOWN);

    /* --- wf_did_resolve argument validation --- */
    wf_xrpc_client *client = test_client();
    wf_did_document doc = {0};

    WF_CHECK(wf_did_resolve(NULL, "did:plc:abc", &doc) == WF_ERR_INVALID_ARG);
    WF_CHECK(wf_did_resolve(client, NULL, &doc) == WF_ERR_INVALID_ARG);
    WF_CHECK(wf_did_resolve(client, "did:plc:abc", NULL) == WF_ERR_INVALID_ARG);
    WF_CHECK(wf_did_resolve(client, "did:unknown:abc", &doc) ==
             WF_ERR_INVALID_ARG);
    WF_CHECK(wf_did_resolve(client, "did:web:", &doc) == WF_ERR_INVALID_ARG);

    /* --- wf_did_document_free is safe with NULL / zeroed struct --- */
    wf_did_document_free(NULL);
    wf_did_document_free(&doc);

    /* --- wf_handle_resolve argument validation --- */
    char *out_did = NULL;
    WF_CHECK(wf_handle_resolve(NULL, "example.com", &out_did) ==
             WF_ERR_INVALID_ARG);
    WF_CHECK(wf_handle_resolve(client, NULL, &out_did) == WF_ERR_INVALID_ARG);
    WF_CHECK(wf_handle_resolve(client, "example.com", NULL) ==
             WF_ERR_INVALID_ARG);
    WF_CHECK(wf_handle_resolve(client, "", &out_did) == WF_ERR_INVALID_ARG);

    /* --- DNS TXT seam: an installed resolver answers, and is removed again ---
     */
    wf_xrpc_set_handler(client, refuse_well_known_handler, NULL);
    wf_handle_set_dns_txt_resolver(seam_dns_resolver, NULL);
    {
        char *seam_did = NULL;
        g_seam_calls = 0;
        WF_CHECK(wf_handle_resolve(client, "seam.test", &seam_did) == WF_OK);
        WF_CHECK(seam_did != NULL && strcmp(seam_did, "did:plc:seam") == 0);
        WF_CHECK(g_seam_calls == 1);
        WF_CHECK(strcmp(g_seam_qname, "_atproto.seam.test") == 0);
        free(seam_did);
    }
    wf_handle_set_dns_txt_resolver(NULL, NULL);
    wf_xrpc_set_handler(client, NULL, NULL);

    test_both_lookups_mocked(client);
    test_bad_handle_is_not_looked_up(client);

    /* TXT chunks are joined per record; unrelated records are ignored. */
    const wf_dns_txt_chunk chunked[] = {
        {(const unsigned char *)"noise", 5, 1},
        {(const unsigned char *)"did=did:plc:", 12, 1},
        {(const unsigned char *)"abc123", 6, 0},
    };
    WF_CHECK(wf_handle_parse_dns_txt(chunked, 3, &out_did) == WF_OK);
    WF_CHECK(out_did != NULL && strcmp(out_did, "did:plc:abc123") == 0);
    free(out_did);
    out_did = NULL;

    const wf_dns_txt_chunk multiple[] = {
        {(const unsigned char *)"did=did:plc:first", 17, 1},
        {(const unsigned char *)"did=did:web:second", 18, 1},
    };
    WF_CHECK(wf_handle_parse_dns_txt(multiple, 2, &out_did) == WF_ERR_PARSE);
    WF_CHECK(out_did == NULL);

    const wf_dns_txt_chunk missing_prefix[] = {
        {(const unsigned char *)"did:plc:abc", 11, 1},
    };
    WF_CHECK(wf_handle_parse_dns_txt(missing_prefix, 1, &out_did) ==
             WF_ERR_PARSE);

    const wf_dns_txt_chunk invalid_did[] = {
        {(const unsigned char *)"did=not-a-did", 13, 1},
    };
    WF_CHECK(wf_handle_parse_dns_txt(invalid_did, 1, &out_did) == WF_ERR_PARSE);

    const wf_dns_txt_chunk continuation_first[] = {
        {(const unsigned char *)"did=did:plc:abc", 15, 0},
    };
    WF_CHECK(wf_handle_parse_dns_txt(continuation_first, 1, &out_did) ==
             WF_ERR_PARSE);
    WF_CHECK(wf_handle_parse_dns_txt(NULL, 0, &out_did) == WF_ERR_INVALID_ARG);

    /* --- DID document struct lifecycle --- */
    wf_did_document doc2 = {0};
    doc2.did = strdup("did:plc:test");
    doc2.pds_endpoint = strdup("https://pds.example.com");
    doc2.signing_key = strdup("z6Mkxyz...");
    doc2.method = WF_DID_METHOD_PLC;
    WF_CHECK(doc2.did != NULL);
    WF_CHECK(doc2.pds_endpoint != NULL);
    WF_CHECK(doc2.signing_key != NULL);
    wf_did_document_free(&doc2);
    WF_CHECK(doc2.did == NULL);
    WF_CHECK(doc2.pds_endpoint == NULL);
    WF_CHECK(doc2.signing_key == NULL);
    WF_CHECK(doc2.method == WF_DID_METHOD_UNKNOWN);

    /* --- wf_did_resolve_service (offline, via test handler) --- */
    char *doc_json = NULL;
    {
        char path[1024];
        snprintf(path, sizeof(path), "%s/did_doc_chat.json",
                 WF_TEST_FIXTURE_DIR);
        doc_json = read_entire_file(path, NULL);
    }
    WF_CHECK(doc_json != NULL);

    g_did_doc = doc_json;
    wf_xrpc_set_handler(client, did_doc_handler, NULL);

    /* Argument validation. */
    char *ep = NULL;
    WF_CHECK(wf_did_resolve_service(NULL, "did:plc:chatdid", "BskyChatService",
                                    &ep) == WF_ERR_INVALID_ARG);
    WF_CHECK(wf_did_resolve_service(client, NULL, "BskyChatService", &ep) ==
             WF_ERR_INVALID_ARG);
    WF_CHECK(wf_did_resolve_service(client, "did:plc:chatdid", NULL, &ep) ==
             WF_ERR_INVALID_ARG);
    WF_CHECK(wf_did_resolve_service(client, "did:plc:chatdid",
                                    "BskyChatService",
                                    NULL) == WF_ERR_INVALID_ARG);

    /* Resolves the BskyChatService endpoint. */
    WF_CHECK(wf_did_resolve_service(client, "did:plc:chatdid",
                                    "BskyChatService", &ep) == WF_OK);
    WF_CHECK(ep != NULL && strcmp(ep, "https://chat.example.com") == 0);
    free(ep);

    wf_did_document doc3 = {0};

    /* The resolved DID document also exposes the feed-generator endpoint. */
    WF_CHECK(wf_did_resolve(client, "did:plc:chatdid", &doc3) == WF_OK);
    WF_CHECK(doc3.feedgen_endpoint != NULL &&
             strcmp(doc3.feedgen_endpoint, "https://feed.example.com") == 0);
    wf_did_document_free(&doc3);

    /* Resolves the AtprotoChatProxy endpoint. */
    ep = NULL;
    WF_CHECK(wf_did_resolve_service(client, "did:plc:chatdid",
                                    "AtprotoChatProxy", &ep) == WF_OK);
    WF_CHECK(ep != NULL && strcmp(ep, "https://proxy.example.com") == 0);
    free(ep);

    /* Non-existent service type yields WF_ERR_NOT_FOUND with NULL out. */
    ep = NULL;
    WF_CHECK(wf_did_resolve_service(client, "did:plc:chatdid", "DoesNotExist",
                                    &ep) == WF_ERR_NOT_FOUND);
    WF_CHECK(ep == NULL);

    /* Matching type alone is insufficient: select the canonical service ID,
     * accepting its absolute form. */
    g_did_doc = "{\"id\":\"did:plc:chatdid\",\"service\":["
                "{\"id\":\"#attacker\",\"type\":\"BskyChatService\","
                "\"serviceEndpoint\":\"https://evil.example\"},"
                "{\"id\":\"did:plc:chatdid#bsky_chat\","
                "\"type\":\"BskyChatService\","
                "\"serviceEndpoint\":\"https://chat.good.example\"}]}";
    WF_CHECK(wf_did_resolve_service(client, "did:plc:chatdid",
                                    "BskyChatService", &ep) == WF_OK);
    WF_CHECK(ep && strcmp(ep, "https://chat.good.example") == 0);
    free(ep);
    ep = NULL;

    g_did_doc =
        "{\"id\":\"did:plc:chatdid\",\"service\":["
        "{\"id\":\"#atproto_pds\",\"type\":\"AtprotoPersonalDataServer\","
        "\"serviceEndpoint\":\"file:///etc/passwd\"}]}";
    WF_CHECK(wf_did_resolve(client, "did:plc:chatdid", &doc3) == WF_OK);
    WF_CHECK(doc3.pds_endpoint == NULL);
    wf_did_document_free(&doc3);
    WF_CHECK(wf_did_resolve_service(client, "did:plc:chatdid",
                                    "AtprotoPersonalDataServer",
                                    &ep) == WF_ERR_NOT_FOUND);
    WF_CHECK(ep == NULL);

    g_did_doc =
        "{\"id\":\"did:plc:chatdid\",\"service\":["
        "{\"id\":\"#bsky_chat\",\"type\":\"BskyChatService\","
        "\"serviceEndpoint\":\"https://chat.good.example\"},"
        "{\"id\":\"did:plc:chatdid#bsky_chat\",\"type\":\"BskyChatService\","
        "\"serviceEndpoint\":\"https://chat.bad.example\"}]}";
    WF_CHECK(wf_did_resolve(client, "did:plc:chatdid", &doc3) == WF_ERR_PARSE);
    WF_CHECK(wf_did_resolve_service(client, "did:plc:chatdid",
                                    "BskyChatService", &ep) == WF_ERR_PARSE);
    WF_CHECK(ep == NULL);

    g_did_doc =
        "{\"id\":\"did:plc:chatdid\",\"service\":["
        "{\"id\":\"#atproto_pds\",\"type\":\"AtprotoPersonalDataServer\","
        "\"serviceEndpoint\":{\"uri\":\"https://pds.good.example\"}}]}";
    WF_CHECK(wf_did_resolve(client, "did:plc:chatdid", &doc3) == WF_OK);
    WF_CHECK(doc3.pds_endpoint == NULL);
    wf_did_document_free(&doc3);

    g_did_doc = "{\"id\":\"did:plc:chatdid\",\"service\":["
                "{\"id\":\"did:plc:other#custom\",\"type\":\"BskyChatService\","
                "\"serviceEndpoint\":\"https://chat.good.example\"}]}";
    WF_CHECK(wf_did_resolve(client, "did:plc:chatdid", &doc3) == WF_OK);
    WF_CHECK(doc3.pds_endpoint == NULL);
    WF_CHECK(doc3.feedgen_endpoint == NULL);
    WF_CHECK(doc3.notif_endpoint == NULL);
    wf_did_document_free(&doc3);

    g_did_doc = "{\"id\":\"did:plc:chatdid\",\"@context\":\"https://www.w3.org/"
                "ns/did/v1\"}";
    WF_CHECK(wf_did_resolve(client, "did:plc:chatdid", &doc3) == WF_OK);
    wf_did_document_free(&doc3);

    g_did_doc =
        "{\"id\":\"did:plc:chatdid\",\"@context\":["
        "\"https://www.w3.org/ns/did/v1\",\"https://example.com/context\"],"
        "\"controller\":[\"did:plc:chatdid\"]}";
    WF_CHECK(wf_did_resolve(client, "did:plc:chatdid", &doc3) == WF_OK);
    wf_did_document_free(&doc3);

    g_did_doc = "{\"id\":\"did:plc:chatdid\",\"@context\":\"https://"
                "example.com/context\"}";
    WF_CHECK(wf_did_resolve(client, "did:plc:chatdid", &doc3) == WF_ERR_PARSE);

    g_did_doc =
        "{\"id\":\"did:plc:chatdid\",\"@context\":["
        "\"https://example.com/context\",\"https://www.w3.org/ns/did/v1\"]}";
    WF_CHECK(wf_did_resolve(client, "did:plc:chatdid", &doc3) == WF_ERR_PARSE);

    g_did_doc = "{\"id\":\"did:plc:chatdid\",\"controller\":\"not-a-did\"}";
    WF_CHECK(wf_did_resolve(client, "did:plc:chatdid", &doc3) == WF_ERR_PARSE);

    g_did_doc = "{\"id\":\"did:plc:chatdid\",\"service\":["
                "{\"id\":\"#bad fragment\",\"type\":\"BskyChatService\","
                "\"serviceEndpoint\":\"https://chat.good.example\"}]}";
    WF_CHECK(wf_did_resolve(client, "did:plc:chatdid", &doc3) == WF_ERR_PARSE);

    g_did_doc = "{\"id\":\"did:plc:chatdid\",\"verificationMethod\":["
                "{\"id\":\"#bad fragment\",\"controller\":\"did:plc:chatdid\","
                "\"type\":\"Multikey\",\"publicKeyMultibase\":"
                "\"zQ3shXjHeiBuRCKmM36cuYnm7YEMzhGnCmCyW92sRJ9pribSF\"}]}";
    WF_CHECK(wf_did_resolve(client, "did:plc:chatdid", &doc3) == WF_ERR_PARSE);

    g_did_doc = "{\"id\":\"did:plc:chatdid\",\"verificationMethod\":["
                "{\"id\":\"#atproto\",\"controller\":\"did:plc:chatdid\","
                "\"type\":\"\",\"publicKeyMultibase\":"
                "\"zQ3shXjHeiBuRCKmM36cuYnm7YEMzhGnCmCyW92sRJ9pribSF\"}]}";
    WF_CHECK(wf_did_resolve(client, "did:plc:chatdid", &doc3) == WF_ERR_PARSE);

    g_did_doc =
        "{\"id\":\"did:plc:chatdid\",\"service\":["
        "{\"id\":\"#atproto_pds\",\"type\":\"AtprotoPersonalDataServer\","
        "\"serviceEndpoint\":{\"uri\":\"not-a-url\"}}]}";
    WF_CHECK(wf_did_resolve(client, "did:plc:chatdid", &doc3) == WF_ERR_PARSE);

    g_did_doc =
        "{\"id\":\"did:plc:chatdid\",\"service\":["
        "{\"id\":\"#atproto_pds\",\"type\":\"AtprotoPersonalDataServer\","
        "\"serviceEndpoint\":[[{\"uri\":\"https://pds.good.example\"}]]}]}";
    WF_CHECK(wf_did_resolve(client, "did:plc:chatdid", &doc3) == WF_ERR_PARSE);

    g_did_doc =
        "{\"id\":\"did:plc:chatdid\",\"service\":{\"id\":\"#atproto_pds\","
        "\"type\":\"AtprotoPersonalDataServer\",\"serviceEndpoint\":"
        "\"https://pds.good.example\"}}";
    WF_CHECK(wf_did_resolve(client, "did:plc:chatdid", &doc3) == WF_ERR_PARSE);

    g_did_doc = "{\"id\":\"did:plc:chatdid\",\"alsoKnownAs\":["
                "\"at://good.example\",\"at://another.example\"]}";
    WF_CHECK(wf_did_resolve(client, "did:plc:chatdid", &doc3) == WF_OK);
    WF_CHECK(doc3.did && strcmp(doc3.did, "did:plc:chatdid") == 0);
    wf_did_document_free(&doc3);

    g_did_doc = "{\"id\":\"did:plc:chatdid\",\"alsoKnownAs\":["
                "\"at://good.example\",\"not-a-url\"]}";
    WF_CHECK(wf_did_resolve(client, "did:plc:chatdid", &doc3) == WF_ERR_PARSE);

    g_did_doc = "{\"id\":\"did:plc:chatdid\",\"authentication\":["
                "\"#atproto\",{\"id\":\"did:plc:chatdid#atproto\","
                "\"controller\":\"did:plc:chatdid\",\"type\":\"Multikey\","
                "\"publicKeyMultibase\":"
                "\"zQ3shXjHeiBuRCKmM36cuYnm7YEMzhGnCmCyW92sRJ9pribSF\"}]}";
    WF_CHECK(wf_did_resolve(client, "did:plc:chatdid", &doc3) == WF_OK);
    WF_CHECK(doc3.signing_key == NULL);
    wf_did_document_free(&doc3);

    g_did_doc = "{\"id\":\"did:plc:chatdid\",\"authentication\":["
                "\"did:plc:chatdid#atproto\"]}";
    WF_CHECK(wf_did_resolve(client, "did:plc:chatdid", &doc3) == WF_OK);
    WF_CHECK(doc3.signing_key == NULL);
    wf_did_document_free(&doc3);

    g_did_doc = "{\"id\":\"did:plc:chatdid\",\"authentication\":["
                "\"#bad fragment\"]}";
    WF_CHECK(wf_did_resolve(client, "did:plc:chatdid", &doc3) == WF_ERR_PARSE);

    g_did_doc = "{\"id\":\"did:plc:chatdid\",\"verificationMethod\":["
                "{\"id\":\"#atproto\",\"type\":\"Multikey\","
                "\"publicKeyMultibase\":"
                "\"zQ3shXjHeiBuRCKmM36cuYnm7YEMzhGnCmCyW92sRJ9pribSF\"}]}";
    WF_CHECK(wf_did_resolve(client, "did:plc:chatdid", &doc3) == WF_ERR_PARSE);

    g_did_doc =
        "{\"id\":\"did:plc:chatdid\",\"service\":["
        "{\"id\":\"#atproto_pds\",\"type\":[\"AtprotoPersonalDataServer\"],"
        "\"serviceEndpoint\":\"https://pds.good.example\"}]}";
    WF_CHECK(wf_did_resolve(client, "did:plc:chatdid", &doc3) == WF_OK);
    WF_CHECK(doc3.pds_endpoint == NULL);
    wf_did_document_free(&doc3);

    g_did_doc = "{\"id\":\"did:plc:other\"}";
    WF_CHECK(wf_did_resolve(client, "did:plc:chatdid", &doc3) == WF_ERR_PARSE);
    WF_CHECK(wf_did_resolve_service_by_id(client, "did:plc:chatdid",
                                          "#bsky_chat", NULL,
                                          &ep) == WF_ERR_PARSE);

    /* Regression: the refactored wf_did_resolve still parses the document. */
    g_did_doc = doc_json;
    WF_CHECK(wf_did_resolve(client, "did:plc:chatdid", &doc3) == WF_OK);
    WF_CHECK(doc3.did != NULL && strcmp(doc3.did, "did:plc:chatdid") == 0);
    wf_did_document_free(&doc3);

    /* Repository signing material is specifically verification method
     * #atproto, never merely the first key controlled by the DID. */
    g_did_doc = "{\"id\":\"did:plc:chatdid\",\"verificationMethod\":["
                "{\"id\":\"#unrelated\",\"controller\":\"did:plc:chatdid\","
                "\"type\":\"Multikey\",\"publicKeyMultibase\":"
                "\"zQ3shXjHeiBuRCKmM36cuYnm7YEMzhGnCmCyW92sRJ9pribSF\"},"
                "{\"id\":\"did:plc:chatdid#atproto\","
                "\"controller\":\"did:plc:chatdid\",\"type\":\"Multikey\","
                "\"publicKeyMultibase\":"
                "\"zQ3shXjHeiBuRCKmM36cuYnm7YEMzhGnCmCyW92sRJ9pribSF\"}]}";
    WF_CHECK(wf_did_resolve(client, "did:plc:chatdid", &doc3) == WF_OK);
    WF_CHECK(
        doc3.signing_key &&
        strcmp(doc3.signing_key,
               "did:key:zQ3shXjHeiBuRCKmM36cuYnm7YEMzhGnCmCyW92sRJ9pribSF") ==
            0);
    wf_did_document_free(&doc3);

    g_did_doc =
        "{\"id\":\"did:plc:chatdid\",\"verificationMethod\":["
        "{\"id\":\"did:plc:other#atproto\",\"controller\":\"did:plc:chatdid\","
        "\"type\":\"Multikey\",\"publicKeyMultibase\":"
        "\"zQ3shXjHeiBuRCKmM36cuYnm7YEMzhGnCmCyW92sRJ9pribSF\"}]}";
    WF_CHECK(wf_did_resolve(client, "did:plc:chatdid", &doc3) == WF_OK);
    WF_CHECK(doc3.signing_key == NULL);
    wf_did_document_free(&doc3);

    g_did_doc = "{\"id\":\"did:plc:chatdid\",\"verificationMethod\":["
                "{\"id\":\"#atproto\",\"controller\":[\"did:plc:chatdid\"],"
                "\"type\":\"Multikey\",\"publicKeyMultibase\":"
                "\"zQ3shXjHeiBuRCKmM36cuYnm7YEMzhGnCmCyW92sRJ9pribSF\"}]}";
    WF_CHECK(wf_did_resolve(client, "did:plc:chatdid", &doc3) == WF_OK);
    WF_CHECK(
        doc3.signing_key &&
        strcmp(doc3.signing_key,
               "did:key:zQ3shXjHeiBuRCKmM36cuYnm7YEMzhGnCmCyW92sRJ9pribSF") ==
            0);
    wf_did_document_free(&doc3);

    g_did_doc = "{\"id\":\"did:plc:chatdid\",\"verificationMethod\":["
                "{\"id\":\"#unrelated\",\"controller\":\"did:plc:chatdid\","
                "\"type\":\"Multikey\",\"publicKeyMultibase\":"
                "\"zQ3shXjHeiBuRCKmM36cuYnm7YEMzhGnCmCyW92sRJ9pribSF\"}]}";
    WF_CHECK(wf_did_resolve(client, "did:plc:chatdid", &doc3) == WF_OK);
    WF_CHECK(doc3.signing_key == NULL);
    wf_did_document_free(&doc3);

    /* --- wf_did_resolve_verification_key (fragment-based key selection) --- */
    {
        char *vk = NULL;

        /* Argument validation. */
        WF_CHECK(wf_did_resolve_verification_key(NULL, "did:plc:chatdid",
                                                 "#atproto",
                                                 &vk) == WF_ERR_INVALID_ARG);
        WF_CHECK(wf_did_resolve_verification_key(client, NULL, "#atproto",
                                                 &vk) == WF_ERR_INVALID_ARG);
        WF_CHECK(wf_did_resolve_verification_key(client, "did:plc:chatdid",
                                                 NULL,
                                                 &vk) == WF_ERR_INVALID_ARG);
        WF_CHECK(wf_did_resolve_verification_key(client, "did:plc:chatdid",
                                                 "atproto",
                                                 &vk) == WF_ERR_INVALID_ARG);
        WF_CHECK(wf_did_resolve_verification_key(client, "did:plc:chatdid",
                                                 "#atproto",
                                                 NULL) == WF_ERR_INVALID_ARG);

        /* #atproto is picked up by fragment and by absolute id. */
        g_did_doc =
            "{\"id\":\"did:plc:chatdid\",\"verificationMethod\":["
            "{\"id\":\"did:plc:chatdid#atproto\",\"controller\":"
            "\"did:plc:chatdid\",\"type\":\"Multikey\",\"publicKeyMultibase\":"
            "\"zQ3shXjHeiBuRCKmM36cuYnm7YEMzhGnCmCyW92sRJ9pribSF\"}]}";
        WF_CHECK(wf_did_resolve_verification_key(client, "did:plc:chatdid",
                                                 "#atproto", &vk) == WF_OK);
        WF_CHECK(
            vk &&
            strcmp(
                vk,
                "did:key:zQ3shXjHeiBuRCKmM36cuYnm7YEMzhGnCmCyW92sRJ9pribSF") ==
                0);
        free(vk);
        vk = NULL;

        /* A labeler document exposes its dedicated #atproto_label key. */
        g_did_doc =
            "{\"id\":\"did:plc:chatdid\",\"verificationMethod\":["
            "{\"id\":\"#atproto\",\"controller\":\"did:plc:chatdid\","
            "\"type\":\"Multikey\",\"publicKeyMultibase\":"
            "\"zQ3shXjHeiBuRCKmM36cuYnm7YEMzhGnCmCyW92sRJ9pribSF\"},"
            "{\"id\":\"did:plc:chatdid#atproto_label\",\"controller\":"
            "\"did:plc:chatdid\",\"type\":\"Multikey\",\"publicKeyMultibase\":"
            "\"zQ3shXjHeiBuRCKmM36cuYnm7YEMzhGnCmCyW92sRJ9pribSF\"}]}";
        WF_CHECK(wf_did_resolve_verification_key(client, "did:plc:chatdid",
                                                 "#atproto_label",
                                                 &vk) == WF_OK);
        WF_CHECK(
            vk &&
            strcmp(
                vk,
                "did:key:zQ3shXjHeiBuRCKmM36cuYnm7YEMzhGnCmCyW92sRJ9pribSF") ==
                0);
        free(vk);
        vk = NULL;
        WF_CHECK(wf_did_resolve_verification_key(client, "did:plc:chatdid",
                                                 "#atproto", &vk) == WF_OK);
        WF_CHECK(
            vk &&
            strcmp(
                vk,
                "did:key:zQ3shXjHeiBuRCKmM36cuYnm7YEMzhGnCmCyW92sRJ9pribSF") ==
                0);
        free(vk);
        vk = NULL;

        /* Unknown / unkeyed methods are WF_ERR_NOT_FOUND with NULL output. */
        WF_CHECK(wf_did_resolve_verification_key(client, "did:plc:chatdid",
                                                 "#nope",
                                                 &vk) == WF_ERR_NOT_FOUND);
        WF_CHECK(vk == NULL);
        g_did_doc = "{\"id\":\"did:plc:chatdid\",\"verificationMethod\":["
                    "{\"id\":\"#atproto\",\"controller\":\"did:plc:chatdid\","
                    "\"type\":\"Multikey\"}]}";
        WF_CHECK(wf_did_resolve_verification_key(client, "did:plc:chatdid",
                                                 "#atproto",
                                                 &vk) == WF_ERR_NOT_FOUND);
        WF_CHECK(vk == NULL);

        /* A document without any verificationMethod is NOT_FOUND. */
        g_did_doc = "{\"id\":\"did:plc:chatdid\"}";
        WF_CHECK(wf_did_resolve_verification_key(client, "did:plc:chatdid",
                                                 "#atproto",
                                                 &vk) == WF_ERR_NOT_FOUND);

        /* A document whose id does not match the requested DID is rejected. */
        g_did_doc = "{\"id\":\"did:plc:other\",\"verificationMethod\":["
                    "{\"id\":\"#atproto\",\"controller\":\"did:plc:other\","
                    "\"type\":\"Multikey\",\"publicKeyMultibase\":"
                    "\"zQ3shXjHeiBuRCKmM36cuYnm7YEMzhGnCmCyW92sRJ9pribSF\"}]}";
        WF_CHECK(wf_did_resolve_verification_key(client, "did:plc:chatdid",
                                                 "#atproto",
                                                 &vk) == WF_ERR_PARSE);
    }

    wf_xrpc_set_handler(client, NULL, NULL);
    free(doc_json);

    /* --- did:web URL construction (FIX 1) --- */
    {
        char path[1024];
        snprintf(path, sizeof(path), "%s/did_doc_chat.json",
                 WF_TEST_FIXTURE_DIR);
        char *web_doc = read_entire_file(path, NULL);
        WF_CHECK(web_doc != NULL);
        g_did_doc = web_doc;
        wf_xrpc_set_handler(client, did_doc_url_handler, NULL);

        wf_did_document doc4 = {0};
        g_did_doc = "{\"id\":\"did:web:example.com\"}";
        WF_CHECK(wf_did_resolve(client, "did:web:example.com", &doc4) == WF_OK);
        WF_CHECK(g_last_url != NULL &&
                 strcmp(g_last_url,
                        "https://example.com/.well-known/did.json") == 0);
        wf_did_document_free(&doc4);

        /* did:web with encoded port uses http for localhost. */
        g_did_doc = "{\"id\":\"did:web:localhost%3A8080\"}";
        WF_CHECK(wf_did_resolve(client, "did:web:localhost%3A8080", &doc4) ==
                 WF_OK);
        WF_CHECK(g_last_url != NULL &&
                 strcmp(g_last_url,
                        "http://localhost:8080/.well-known/did.json") == 0);
        wf_did_document_free(&doc4);

        WF_CHECK(wf_did_resolve(client, "did:web:example.com:path", &doc4) ==
                 WF_ERR_INVALID_ARG);
        WF_CHECK(wf_did_resolve(client, "did:web:localhost:foo", &doc4) ==
                 WF_ERR_INVALID_ARG);
        WF_CHECK(wf_did_resolve(client, "did:web:example.com:", &doc4) ==
                 WF_ERR_INVALID_ARG);
        WF_CHECK(wf_did_resolve(client, "did:web:exam%3Aple.com%3A8080",
                                &doc4) == WF_ERR_INVALID_ARG);
        WF_CHECK(wf_did_resolve(client, "did:web:example.com%3a8080", &doc4) ==
                 WF_ERR_INVALID_ARG);

        g_did_doc =
            "{\"id\":\"did:web:example.com\",\"service\":["
            "{\"id\":\"#atproto_pds\",\"type\":\"AtprotoPersonalDataServer\","
            "\"serviceEndpoint\":\"https://example.com:bad\"}]}";
        WF_CHECK(wf_did_resolve(client, "did:web:example.com", &doc4) ==
                 WF_ERR_PARSE);

        /* Empty host (leading ':') is rejected before any fetch. */
        WF_CHECK(wf_did_resolve(client, "did:web:", &doc4) ==
                 WF_ERR_INVALID_ARG);
        WF_CHECK(wf_did_resolve(client, "did:web::example.com", &doc4) ==
                 WF_ERR_INVALID_ARG);

        wf_xrpc_set_handler(client, NULL, NULL);
        free(web_doc);
    }

    /* --- well-known atproto-did fallback accepts body without trailing
     *     newline (FIX 2) --- */
    {
        char path[1024];
        snprintf(path, sizeof(path), "%s/did_doc_chat.json",
                 WF_TEST_FIXTURE_DIR);
        char *ignored = read_entire_file(path, NULL);
        (void)ignored;
        free(ignored);
        (void)path;

        g_well_known_body = "did:plc:abc";
        g_well_known_len = strlen(g_well_known_body);
        wf_xrpc_set_handler(client, well_known_handler, NULL);

        char *hk_did = NULL;
        WF_CHECK(wf_handle_resolve(client, "resolve.invalid", &hk_did) ==
                 WF_OK);
        WF_CHECK(hk_did != NULL && strcmp(hk_did, "did:plc:abc") == 0);
        free(hk_did);

        wf_xrpc_set_handler(client, NULL, NULL);
    }

    /* --- DID document cache: stale-while-revalidate --- */
    {
        static const char *doc_json =
            "{\"id\":\"did:plc:cachetest\",\"service\":["
            "{\"id\":\"#atproto_pds\",\"type\":\"AtprotoPersonalDataServer\","
            "\"serviceEndpoint\":\"https://pds.example.com\"}]}";
        g_did_doc = doc_json;
        g_did_doc_requests = 0;
        g_did_doc_fail = 0;
        wf_xrpc_set_handler(client, did_doc_handler, NULL);

        /* Fresh entry, well within stale_ttl: the second resolve must be
         * served from cache, not reach the handler again. */
        wf_did_cache_clear();
        wf_did_cache_configure(3600, 86400);
        wf_did_document cache_doc = {0};
        WF_CHECK(wf_did_resolve(client, "did:plc:cachetest", &cache_doc) ==
                 WF_OK);
        WF_CHECK(g_did_doc_requests == 1);
        wf_did_document_free(&cache_doc);

        memset(&cache_doc, 0, sizeof(cache_doc));
        WF_CHECK(wf_did_resolve(client, "did:plc:cachetest", &cache_doc) ==
                 WF_OK);
        WF_CHECK(g_did_doc_requests == 1); /* still 1: served from cache */
        WF_CHECK(cache_doc.pds_endpoint &&
                 strcmp(cache_doc.pds_endpoint, "https://pds.example.com") ==
                     0);
        wf_did_document_free(&cache_doc);

        /* Force "stale" (stale_ttl=0: every call attempts a refresh) while
         * keeping the entry inside max_ttl. The handler now fails, so the
         * refresh attempt fails too -- the stale cached copy must still be
         * served rather than the request failing outright, matching the
         * reference's resilience intent: a transient outage does not have
         * to fail every dependent request. */
        wf_did_cache_configure(0, 86400);
        g_did_doc_fail = 1;
        memset(&cache_doc, 0, sizeof(cache_doc));
        WF_CHECK(wf_did_resolve(client, "did:plc:cachetest", &cache_doc) ==
                 WF_OK);
        WF_CHECK(g_did_doc_requests == 2); /* a refresh was attempted */
        WF_CHECK(cache_doc.pds_endpoint &&
                 strcmp(cache_doc.pds_endpoint, "https://pds.example.com") ==
                     0);
        wf_did_document_free(&cache_doc);

        /* No cache entry at all and the handler fails: nothing to fall
         * back to, so the fetch error must propagate. */
        wf_did_cache_clear();
        memset(&cache_doc, 0, sizeof(cache_doc));
        WF_CHECK(wf_did_resolve(client, "did:plc:cachetest", &cache_doc) !=
                 WF_OK);
        g_did_doc_fail = 0;

        /* max_ttl <= 0 disables caching entirely: every resolve reaches
         * the handler. */
        wf_did_cache_clear();
        wf_did_cache_configure(0, 0);
        g_did_doc_requests = 0;
        memset(&cache_doc, 0, sizeof(cache_doc));
        WF_CHECK(wf_did_resolve(client, "did:plc:cachetest", &cache_doc) ==
                 WF_OK);
        wf_did_document_free(&cache_doc);
        memset(&cache_doc, 0, sizeof(cache_doc));
        WF_CHECK(wf_did_resolve(client, "did:plc:cachetest", &cache_doc) ==
                 WF_OK);
        WF_CHECK(g_did_doc_requests == 2); /* both reached the handler */
        wf_did_document_free(&cache_doc);

        wf_did_cache_clear();
        wf_xrpc_set_handler(client, NULL, NULL);
    }

    /* The did:plc directory defaults to plc.directory and can be changed. */
    WF_CHECK(plc_directory_is("https://plc.directory"));
    WF_CHECK(wf_did_set_plc_directory("https://plc.example.test/") == WF_OK);
    WF_CHECK(plc_directory_is("https://plc.example.test"));
    WF_CHECK(wf_did_set_plc_directory("http://127.0.0.1:2582") == WF_OK);
    WF_CHECK(plc_directory_is("http://127.0.0.1:2582"));
    WF_CHECK(wf_did_set_plc_directory("ftp://plc.example.test") ==
             WF_ERR_INVALID_ARG);
    WF_CHECK(wf_did_set_plc_directory("https://") == WF_ERR_INVALID_ARG);
    WF_CHECK(plc_directory_is("http://127.0.0.1:2582"));
    WF_CHECK(wf_did_plc_directory(NULL) == WF_ERR_INVALID_ARG);
    {
        /* A long URL is kept whole, not dropped back to plc.directory. */
        char long_url[2048];
        memcpy(long_url, "https://", 8);
        memset(long_url + 8, 'p', sizeof(long_url) - 9);
        long_url[sizeof(long_url) - 1] = '\0';
        WF_CHECK(wf_did_set_plc_directory(long_url) == WF_OK);
        WF_CHECK(plc_directory_is(long_url));
    }
    WF_CHECK(wf_did_set_plc_directory(NULL) == WF_OK);
    WF_CHECK(plc_directory_is("https://plc.directory"));

    test_resolve_raw_status();

    wf_xrpc_client_free(client);
    WF_TEST_SUMMARY();
}
