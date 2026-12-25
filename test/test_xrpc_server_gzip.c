/*
 * wf_xrpc_server_set_gzip over a real socket: what is compressed, for whom,
 * and that it decompresses to the identity body.
 */
#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include <zlib.h>

#include "test.h"
#include "wolfram/xrpc_server.h"

#define BODY_LEN 4096
static char g_body[BODY_LEN];

typedef struct {
    const char *type;
    size_t len;
    const char *extra; /* a header name the handler sets, or NULL */
    const char *value; /* that header's value, "x" when NULL */
} shape;

static wf_status handler(void *ctx, const wf_xrpc_request *req,
                         wf_xrpc_response *resp) {
    const shape *s = ctx;
    (void)req;
    wf_xrpc_response_set_body(resp, g_body, s->len);
    if (s->type) resp->content_type = strdup(s->type);
    if (s->extra)
        wf_xrpc_response_add_header(resp, s->extra, s->value ? s->value : "x");
    return WF_OK;
}

typedef struct {
    char head[2048];
    unsigned char body[2 * BODY_LEN];
    size_t body_len;
} reply;

static int get(uint16_t port, const char *nsid, const char *accept, reply *r) {
    memset(r, 0, sizeof(*r));
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
    if (fd < 0 || connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0)
        return 0;
    char req[512];
    int n = snprintf(req, sizeof(req),
                     "GET /xrpc/%s HTTP/1.1\r\nHost: x\r\n%s%s%s"
                     "Connection: close\r\n\r\n",
                     nsid, accept ? "Accept-Encoding: " : "",
                     accept ? accept : "", accept ? "\r\n" : "");
    if (send(fd, req, (size_t)n, 0) != n) return 0;
    char raw[sizeof(r->head) + sizeof(r->body)];
    size_t got = 0;
    ssize_t k;
    while (got < sizeof(raw) - 1 &&
           (k = recv(fd, raw + got, sizeof(raw) - 1 - got, 0)) > 0)
        got += (size_t)k;
    close(fd);
    raw[got] = '\0';
    char *end = strstr(raw, "\r\n\r\n");
    if (!end) return 0;
    size_t head = (size_t)(end - raw) + 2;
    if (head >= sizeof(r->head)) return 0;
    memcpy(r->head, raw, head);
    r->body_len = got - head - 2;
    if (r->body_len > sizeof(r->body)) return 0;
    memcpy(r->body, end + 4, r->body_len);
    return 1;
}

static int gzipped(const reply *r) {
    return strstr(r->head, "\r\nContent-Encoding: gzip\r\n") != NULL;
}

static int varies(const reply *r) {
    return strstr(r->head, "\r\nVary: Accept-Encoding\r\n") != NULL;
}

/* Whether the reply carries exactly this header line. */
static int has_line(const reply *r, const char *line) {
    char want[128];
    snprintf(want, sizeof(want), "\r\n%s\r\n", line);
    return strstr(r->head, want) != NULL;
}

static int unpacks_to(const reply *r, size_t len) {
    unsigned char out[2 * BODY_LEN];
    z_stream z = {0};
    if (inflateInit2(&z, 15 + 16) != Z_OK) return 0;
    z.next_in = (unsigned char *)r->body;
    z.avail_in = (uInt)r->body_len;
    z.next_out = out;
    z.avail_out = sizeof(out);
    int rc = inflate(&z, Z_FINISH);
    size_t n = z.total_out;
    inflateEnd(&z);
    return rc == Z_STREAM_END && n == len && memcmp(out, g_body, len) == 0;
}

int main(void) {
    for (size_t i = 0; i < BODY_LEN; i++) g_body[i] = (char)('a' + i % 7);
    static shape car = {"application/vnd.ipld.car", BODY_LEN, NULL, NULL};
    static shape tiny_car = {"application/vnd.ipld.car", 8, NULL, NULL};
    static shape json = {NULL, BODY_LEN, NULL, NULL};
    static shape small = {NULL, 100, NULL, NULL};
    static shape image = {"image/png", BODY_LEN, NULL, NULL};
    static shape coded = {"text/plain", BODY_LEN, "Content-Encoding", NULL};
    static shape signed_ = {NULL, BODY_LEN, "Content-Digest", NULL};
    static shape tagged = {NULL, BODY_LEN, "ETag", "\"v1\""};
    static shape lower = {NULL, BODY_LEN, "etag", "\"v1\""};
    static shape weak = {NULL, BODY_LEN, "ETag", "W/\"v1\""};
    static shape small_tagged = {NULL, 100, "ETag", "\"v1\""};
    struct {
        const char *nsid;
        shape *s;
    } routes[] = {{"test.car", &car},
                  {"test.tinyCar", &tiny_car},
                  {"test.json", &json},
                  {"test.small", &small},
                  {"test.image", &image},
                  {"test.coded", &coded},
                  {"test.signed", &signed_},
                  {"test.tagged", &tagged},
                  {"test.lower", &lower},
                  {"test.weak", &weak},
                  {"test.smallTagged", &small_tagged}};

    wf_xrpc_server *server = wf_xrpc_server_start("127.0.0.1", 0, 2);
    WF_CHECK(server != NULL);
    if (!server) WF_TEST_SUMMARY();
    uint16_t port = (uint16_t)wf_xrpc_server_port(server);
    for (size_t i = 0; i < sizeof(routes) / sizeof(routes[0]); i++)
        WF_CHECK(wf_xrpc_server_register_query(server, routes[i].nsid, handler,
                                               routes[i].s) == WF_OK);
    wf_xrpc_server_set_auth_callback(server, NULL, NULL);

    static reply r;
    /* Off by default. */
    WF_CHECK(get(port, "test.car", "gzip", &r));
    WF_CHECK(!gzipped(&r) && !varies(&r) && r.body_len == BODY_LEN);

    WF_CHECK(wf_xrpc_server_set_gzip(NULL, 1) == WF_ERR_INVALID_ARG);
    WF_CHECK(wf_xrpc_server_set_gzip(server, 1) == WF_OK);

    const char *takes[] = {"gzip", "br, gzip;q=0.5", "x-gzip", "*"};
    for (size_t i = 0; i < 4; i++) {
        WF_CHECK(get(port, "test.car", takes[i], &r));
        WF_CHECK(gzipped(&r) && varies(&r) && r.body_len < BODY_LEN);
        WF_CHECK(unpacks_to(&r, BODY_LEN));
    }
    const char *refuses[] = {NULL,       "identity",    "br",
                             "gzip;q=0", "*, gzip;q=0", "gzipx"};
    for (size_t i = 0; i < 6; i++) {
        WF_CHECK(get(port, "test.car", refuses[i], &r));
        WF_CHECK(!gzipped(&r) && varies(&r));
        WF_CHECK(r.body_len == BODY_LEN &&
                 memcmp(r.body, g_body, BODY_LEN) == 0);
    }

    WF_CHECK(get(port, "test.tinyCar", "gzip", &r));
    WF_CHECK(gzipped(&r) && unpacks_to(&r, 8));
    WF_CHECK(get(port, "test.json", "gzip", &r));
    WF_CHECK(gzipped(&r) && unpacks_to(&r, BODY_LEN));
    const char *untouched[] = {"test.small", "test.image", "test.coded",
                               "test.signed"};
    for (size_t i = 0; i < 4; i++) {
        WF_CHECK(get(port, untouched[i], "gzip", &r));
        WF_CHECK(!gzipped(&r));
        WF_CHECK(!varies(&r));
        WF_CHECK(r.body_len == (i == 0 ? 100u : BODY_LEN));
    }

    /* A strong ETag names exact bytes, so the gzipped bytes cannot share it
     * with the identity ones. */
    WF_CHECK(get(port, "test.tagged", "gzip", &r));
    WF_CHECK(gzipped(&r) && has_line(&r, "ETag: W/\"v1\""));
    WF_CHECK(!has_line(&r, "ETag: \"v1\""));
    WF_CHECK(get(port, "test.tagged", NULL, &r));
    WF_CHECK(!gzipped(&r) && has_line(&r, "ETag: \"v1\""));
    WF_CHECK(get(port, "test.lower", "gzip", &r));
    WF_CHECK(gzipped(&r) && has_line(&r, "etag: W/\"v1\""));
    WF_CHECK(get(port, "test.weak", "gzip", &r));
    WF_CHECK(gzipped(&r) && has_line(&r, "ETag: W/\"v1\""));
    WF_CHECK(get(port, "test.smallTagged", "gzip", &r));
    WF_CHECK(!gzipped(&r) && has_line(&r, "ETag: \"v1\""));

    WF_CHECK(wf_xrpc_server_set_gzip(server, 0) == WF_OK);
    WF_CHECK(get(port, "test.car", "gzip", &r));
    WF_CHECK(!gzipped(&r));

    wf_xrpc_server_free(server);
    WF_TEST_SUMMARY();
}
