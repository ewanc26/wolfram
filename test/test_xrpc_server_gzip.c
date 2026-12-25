/*
 * wf_xrpc_server_set_gzip over a real socket: what is compressed, for whom,
 * and that it decompresses to the identity body.
 */
#include <arpa/inet.h>
#include <netinet/in.h>
#include <signal.h>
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

/* A large reply is compressed as it is sent. These read one of any size. */
#define LARGE_LEN (3u * 1024 * 1024)
static unsigned char g_large[LARGE_LEN];

static wf_status large_handler(void *ctx, const wf_xrpc_request *req,
                               wf_xrpc_response *resp) {
    (void)ctx;
    (void)req;
    wf_xrpc_response_set_body(resp, (const char *)g_large, LARGE_LEN);
    resp->content_type = strdup("application/vnd.ipld.car");
    return WF_OK;
}

static wf_status sink_begin(void *ctx, const wf_xrpc_request *req, void **out,
                            wf_xrpc_response *resp) {
    (void)req;
    (void)resp;
    *out = ctx;
    return WF_OK;
}

static wf_status sink_write(void *ctx, void *stream, const unsigned char *data,
                            size_t len, wf_xrpc_response *resp) {
    (void)ctx;
    (void)stream;
    (void)data;
    (void)len;
    (void)resp;
    return WF_OK;
}

static wf_status sink_finish(void *ctx, void *stream, wf_xrpc_response *resp) {
    (void)stream;
    return large_handler(ctx, NULL, resp);
}

static void sink_cleanup(void *ctx, void *stream, bool completed) {
    (void)ctx;
    (void)stream;
    (void)completed;
}

static int dial(uint16_t port, const char *request) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
    size_t n = strlen(request);
    if (fd < 0 || connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0 ||
        send(fd, request, n, 0) != (ssize_t)n)
        return -1;
    return fd;
}

/* The whole reply, NUL-terminated; the caller frees it. */
static char *fetch(uint16_t port, const char *request, size_t *len) {
    int fd = dial(port, request);
    size_t cap = 2 * LARGE_LEN, got = 0;
    char *raw = malloc(cap);
    ssize_t k;
    if (fd < 0 || !raw) {
        free(raw);
        return NULL;
    }
    while (got < cap - 1 && (k = recv(fd, raw + got, cap - 1 - got, 0)) > 0)
        got += (size_t)k;
    close(fd);
    raw[got] = '\0';
    *len = got;
    return raw;
}

/* Join a chunked body in place. 0 if it is cut short or malformed. */
static int dechunk(char *body, size_t len, size_t *out) {
    size_t in = 0, n = 0;
    for (;;) {
        char *end = NULL;
        unsigned long size = strtoul(body + in, &end, 16);
        if (end == body + in || strncmp(end, "\r\n", 2) != 0) return 0;
        in = (size_t)(end - body) + 2;
        if (size == 0) break;
        if (size > len - in || len - in - size < 2) return 0;
        memmove(body + n, body + in, size);
        n += size;
        in += size + 2;
    }
    *out = n;
    return 1;
}

static int large_unpacks(const char *data, size_t len) {
    unsigned char *out = malloc(LARGE_LEN + 1);
    z_stream z = {0};
    if (!out || inflateInit2(&z, 15 + 16) != Z_OK) {
        free(out);
        return 0;
    }
    z.next_in = (unsigned char *)data;
    z.avail_in = (uInt)len;
    z.next_out = out;
    z.avail_out = LARGE_LEN + 1;
    int rc = inflate(&z, Z_FINISH);
    int same = rc == Z_STREAM_END && z.total_out == LARGE_LEN &&
               memcmp(out, g_large, LARGE_LEN) == 0;
    inflateEnd(&z);
    free(out);
    return same;
}

#define LARGE_GET                                                              \
    "GET /xrpc/test.large HTTP/1.1\r\nHost: x\r\nConnection: close\r\n"
#define LARGE_POST                                                             \
    "POST /xrpc/test.upload HTTP/1.1\r\nHost: x\r\nConnection: close\r\n"      \
    "Content-Type: application/octet-stream\r\nContent-Length: 1\r\n"
#define TAKES "Accept-Encoding: gzip\r\n"

static void check_large(uint16_t port, const char *request) {
    size_t len = 0, joined = 0;
    char *raw = fetch(port, request, &len);
    char *end = raw ? strstr(raw, "\r\n\r\n") : NULL;
    WF_CHECK(end != NULL);
    if (end) {
        end[2] = '\0'; /* the head, on its own */
        WF_CHECK(strstr(raw, "\r\nContent-Encoding: gzip\r\n") != NULL);
        WF_CHECK(strstr(raw, "\r\nTransfer-Encoding: chunked\r\n") != NULL);
        WF_CHECK(strstr(raw, "\r\nContent-Length:") == NULL);
        char *body = end + 4;
        size_t n = len - (size_t)(body - raw);
        if (dechunk(body, n, &joined)) n = joined;
        WF_CHECK(large_unpacks(body, n));
    }
    free(raw);
}

static void test_large(uint16_t port) {
    /* Noise, so that the compressed body is large too. */
    uint32_t x = 1;
    for (size_t i = 0; i < LARGE_LEN; i++) {
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        g_large[i] = (unsigned char)x;
    }

    check_large(port, LARGE_GET TAKES "\r\n");
    check_large(port, LARGE_POST TAKES "\r\nx");

    /* HTTP/1.0 has no chunks: the body ends when the connection does. */
    size_t len = 0;
    char *raw =
        fetch(port, "GET /xrpc/test.large HTTP/1.0\r\n" TAKES "\r\n", &len);
    char *end = raw ? strstr(raw, "\r\n\r\n") : NULL;
    WF_CHECK(end && large_unpacks(end + 4, len - (size_t)(end + 4 - raw)));
    free(raw);

    /* A client that leaves part way does the server no harm. */
    int fd = dial(port, LARGE_GET TAKES "\r\n");
    char some[1024];
    WF_CHECK(fd >= 0 && recv(fd, some, sizeof(some), 0) > 0);
    if (fd >= 0) close(fd);
    check_large(port, LARGE_GET TAKES "\r\n");

    /* The identity reply still says how long it is. */
    raw = fetch(port, LARGE_GET "\r\n", &len);
    WF_CHECK(raw && strstr(raw, "\r\nContent-Length: 3145728\r\n") != NULL);
    free(raw);
}

int main(void) {
    signal(SIGPIPE, SIG_IGN);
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
    WF_CHECK(wf_xrpc_server_register_query(server, "test.large", large_handler,
                                           NULL) == WF_OK);
    static const wf_xrpc_streaming_procedure_handler sink = {
        sink_begin, sink_write, sink_finish, sink_cleanup};
    static int sink_ctx;
    WF_CHECK(wf_xrpc_server_register_streaming_procedure(
                 server, "test.upload", &sink, &sink_ctx) == WF_OK);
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

    test_large(port);

    WF_CHECK(wf_xrpc_server_set_gzip(server, 0) == WF_OK);
    WF_CHECK(get(port, "test.car", "gzip", &r));
    WF_CHECK(!gzipped(&r));

    wf_xrpc_server_free(server);
    WF_TEST_SUMMARY();
}
