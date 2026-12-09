/*
 * test_xrpc_server_finalizer.c — the response finalizer.
 *
 * The finalizer is the one place a server-wide header (RateLimit-*, CORS
 * extras) can be written for every HTTP XRPC response. These tests read the
 * raw bytes the server sends, so they see exactly what a client on the wire
 * would: a header must appear once on each response path, and a failing
 * finalizer must leave no header behind.
 */

#include "wolfram/xrpc.h"
#include "wolfram/xrpc_server.h"
#include "test.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static int finalizer_calls;
static int finalizer_fail;

static wf_status finalize(void *ctx, const char *nsid, const char *path,
                          const char *method, wf_xrpc_response *resp) {
    (void)ctx;
    (void)nsid;
    (void)path;
    (void)method;
    finalizer_calls++;
    if (finalizer_fail) return WF_ERR_ALLOC;
    return wf_xrpc_response_add_header(resp, "X-Finalized", "1");
}

static wf_status ok_handler(void *ctx, const wf_xrpc_request *req,
                            wf_xrpc_response *resp) {
    (void)ctx;
    (void)req;
    wf_xrpc_response_set_body(resp, "{\"ok\":true}", 11);
    return WF_OK;
}

static wf_status refuse_auth(wf_xrpc_request *req, void *ctx) {
    (void)req;
    (void)ctx;
    return WF_ERR_PERMISSION;
}

/* Send one raw HTTP/1.1 request and return the whole reply (headers and
 * body), or NULL. The caller frees it. */
static char *raw_request(unsigned short port, const char *request) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return NULL;
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(fd);
        return NULL;
    }
    send(fd, request, strlen(request), 0);

    size_t cap = 4096, len = 0;
    char *buf = malloc(cap);
    if (!buf) {
        close(fd);
        return NULL;
    }
    for (;;) {
        if (len + 1024 + 1 > cap) {
            cap *= 2;
            char *grown = realloc(buf, cap);
            if (!grown) {
                free(buf);
                close(fd);
                return NULL;
            }
            buf = grown;
        }
        ssize_t n = recv(fd, buf + len, 1024, 0);
        if (n <= 0) break;
        len += (size_t)n;
    }
    buf[len] = '\0';
    close(fd);
    return buf;
}

/* How many times `needle` occurs in `hay`. */
static int count_of(const char *hay, const char *needle) {
    int n = 0;
    size_t nlen = strlen(needle);
    for (const char *p = hay; (p = strstr(p, needle)) != NULL; p += nlen) n++;
    return n;
}

static int status_is(const char *reply, const char *code) {
    char line[64];
    snprintf(line, sizeof(line), "HTTP/1.1 %s", code);
    return strncmp(reply, line, strlen(line)) == 0;
}

/* Every response that passed the server's rate limiter carries the
 * RateLimit-* budget, and a refused one carries it with its Retry-After. A
 * server with no limiter attached sends none of them. */
static void test_rate_limit_headers(void) {
    wf_xrpc_server *server = wf_xrpc_server_start("127.0.0.1", 0, 2);
    WF_CHECK(server != NULL);
    if (!server) return;
    unsigned short port = (unsigned short)wf_xrpc_server_port(server);
    WF_CHECK(wf_xrpc_server_register_query(server, "test.ok", ok_handler,
                                           NULL) == WF_OK);
    wf_xrpc_server_set_auth_callback(server, NULL, NULL);

    const char *get_ok =
        "GET /xrpc/test.ok HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n";

    /* No limiter: no RateLimit-* header on the response. */
    char *reply = raw_request(port, get_ok);
    WF_CHECK(reply != NULL);
    if (reply) {
        WF_CHECK(status_is(reply, "200"));
        WF_CHECK(count_of(reply, "\r\nRateLimit-") == 0);
        free(reply);
    }

    /* A limiter of two requests per minute, shared by every client here. */
    wf_rate_limiter *rl = wf_rate_limiter_new(2, 60, 0);
    WF_CHECK(rl != NULL);
    wf_xrpc_server_set_rate_limiter(server, rl);

    reply = raw_request(port, get_ok);
    WF_CHECK(reply != NULL);
    if (reply) {
        WF_CHECK(status_is(reply, "200"));
        WF_CHECK(count_of(reply, "\r\nRateLimit-Limit: 2\r\n") == 1);
        WF_CHECK(count_of(reply, "\r\nRateLimit-Remaining: 1\r\n") == 1);
        WF_CHECK(count_of(reply, "\r\nRateLimit-Reset: ") == 1);
        WF_CHECK(count_of(reply, "\r\nRateLimit-Policy: 2;w=60\r\n") == 1);
        WF_CHECK(count_of(reply, "\r\nRetry-After") == 0);
        free(reply);
    }

    reply = raw_request(port, get_ok);
    WF_CHECK(reply != NULL);
    if (reply) {
        WF_CHECK(status_is(reply, "200"));
        WF_CHECK(count_of(reply, "\r\nRateLimit-Remaining: 0\r\n") == 1);
        free(reply);
    }

    /* The third request is refused, and the refusal reports the same budget
     * exactly once, next to its Retry-After. */
    reply = raw_request(port, get_ok);
    WF_CHECK(reply != NULL);
    if (reply) {
        WF_CHECK(status_is(reply, "429"));
        WF_CHECK(count_of(reply, "\r\nRateLimit-Limit: 2\r\n") == 1);
        WF_CHECK(count_of(reply, "\r\nRateLimit-Remaining: 0\r\n") == 1);
        WF_CHECK(count_of(reply, "\r\nRateLimit-Policy: 2;w=60\r\n") == 1);
        WF_CHECK(count_of(reply, "\r\nRetry-After: ") == 1);
        free(reply);
    }

    wf_xrpc_server_set_rate_limiter(server, NULL);
    wf_xrpc_server_free(server);
    wf_rate_limiter_free(rl);
}

static wf_status echo_origin_handler(void *ctx, const wf_xrpc_request *req,
                                     wf_xrpc_response *resp) {
    (void)ctx;
    char body[256];
    snprintf(body, sizeof(body), "origin=%s fetch=%s",
             req->origin_header ? req->origin_header : "-",
             req->sec_fetch_site_header ? req->sec_fetch_site_header : "-");
    wf_xrpc_response_set_body(resp, body, strlen(body));
    return WF_OK;
}

/* A handler sees the Origin and Sec-Fetch-Site headers exactly as the browser
 * sent them, and sees NULL for each one a client did not send. */
static void test_request_origin_headers(void) {
    wf_xrpc_server *server = wf_xrpc_server_start("127.0.0.1", 0, 2);
    WF_CHECK(server != NULL);
    if (!server) return;
    unsigned short port = (unsigned short)wf_xrpc_server_port(server);
    WF_CHECK(wf_xrpc_server_register_query(server, "test.echo",
                                           echo_origin_handler, NULL) == WF_OK);
    wf_xrpc_server_set_auth_callback(server, NULL, NULL);

    char *reply = raw_request(
        port, "GET /xrpc/test.echo HTTP/1.1\r\nHost: x\r\n"
              "Origin: https://evil.example\r\n"
              "Sec-Fetch-Site: cross-site\r\nConnection: close\r\n\r\n");
    WF_CHECK(reply != NULL);
    if (reply) {
        WF_CHECK(status_is(reply, "200"));
        WF_CHECK(
            strstr(reply, "origin=https://evil.example fetch=cross-site") !=
            NULL);
        free(reply);
    }

    reply = raw_request(port, "GET /xrpc/test.echo HTTP/1.1\r\nHost: x\r\n"
                              "Connection: close\r\n\r\n");
    WF_CHECK(reply != NULL);
    if (reply) {
        WF_CHECK(strstr(reply, "origin=- fetch=-") != NULL);
        free(reply);
    }

    wf_xrpc_server_free(server);
}

int main(void) {
    wf_xrpc_server *server = wf_xrpc_server_start("127.0.0.1", 0, 2);
    WF_CHECK(server != NULL);
    if (!server) {
        WF_TEST_SUMMARY();
    }
    unsigned short port = (unsigned short)wf_xrpc_server_port(server);

    WF_CHECK(wf_xrpc_server_register_query(server, "test.ok", ok_handler,
                                           NULL) == WF_OK);
    WF_CHECK(wf_xrpc_server_register_query(server, "test.private", ok_handler,
                                           NULL) == WF_OK);
    wf_xrpc_server_set_auth_callback(server, NULL, NULL);
    wf_xrpc_server_set_response_finalizer(server, finalize, NULL);

    const char *get_ok =
        "GET /xrpc/test.ok HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n";

    /* A handler's response carries the header exactly once. */
    finalizer_calls = 0;
    char *reply = raw_request(port, get_ok);
    WF_CHECK(reply != NULL);
    if (reply) {
        WF_CHECK(status_is(reply, "200"));
        WF_CHECK(count_of(reply, "X-Finalized: 1") == 1);
        free(reply);
    }
    WF_CHECK(finalizer_calls == 1);

    /* The framework's own 404 for an unregistered method also passes
     * through the finalizer, once. */
    finalizer_calls = 0;
    reply = raw_request(port, "GET /xrpc/test.missing HTTP/1.1\r\nHost: x\r\n"
                              "Connection: close\r\n\r\n");
    WF_CHECK(reply != NULL);
    if (reply) {
        WF_CHECK(count_of(reply, "X-Finalized: 1") == 1);
        free(reply);
    }
    WF_CHECK(finalizer_calls == 1);

    /* A response refused by the auth callback is still finalized. */
    wf_xrpc_server_set_auth_callback(server, refuse_auth, NULL);
    finalizer_calls = 0;
    reply = raw_request(port, "GET /xrpc/test.private HTTP/1.1\r\nHost: x\r\n"
                              "Connection: close\r\n\r\n");
    WF_CHECK(reply != NULL);
    if (reply) {
        WF_CHECK(status_is(reply, "401"));
        WF_CHECK(count_of(reply, "X-Finalized: 1") == 1);
        free(reply);
    }
    WF_CHECK(finalizer_calls == 1);
    wf_xrpc_server_set_auth_callback(server, NULL, NULL);

    /* A finalizer that fails turns the response into a 500 with no header
     * from the finalizer left behind. */
    finalizer_fail = 1;
    finalizer_calls = 0;
    reply = raw_request(port, get_ok);
    WF_CHECK(reply != NULL);
    if (reply) {
        WF_CHECK(status_is(reply, "500"));
        WF_CHECK(count_of(reply, "X-Finalized") == 0);
        free(reply);
    }
    WF_CHECK(finalizer_calls == 1);
    finalizer_fail = 0;

    /* Clearing the finalizer stops the header. */
    wf_xrpc_server_set_response_finalizer(server, NULL, NULL);
    finalizer_calls = 0;
    reply = raw_request(port, get_ok);
    WF_CHECK(reply != NULL);
    if (reply) {
        WF_CHECK(count_of(reply, "X-Finalized") == 0);
        free(reply);
    }
    WF_CHECK(finalizer_calls == 0);

    wf_xrpc_server_free(server);
    test_rate_limit_headers();
    test_request_origin_headers();
    WF_TEST_SUMMARY();
}
