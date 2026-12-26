/*
 * test_blob_download.c -- the streaming getBlob: size and CID checks, resuming
 * with Range, clean failures and memory that does not grow with the blob.
 *
 * Real HTTP and HTTPS servers on loopback make the blob as they send it, so a
 * large one costs the test no memory.
 */
#include "test.h"
#include "repo/blob_replace.h"
#include "wolfram/repo/cid.h"
#include "wolfram/sync.h"
#include "wolfram/update.h"
#include "wolfram/xrpc.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <openssl/pem.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>
#include <pthread.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#if defined(__SANITIZE_ADDRESS__)
#define WF_TEST_SANITISED 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define WF_TEST_SANITISED 1
#endif
#endif

#define TOKEN "SECRET-ACCESS-TOKEN"
#define DID "did:plc:abcdefghijklmnopqrstuvwx"

enum mode {
    SERVE,         /* 200, or 206 for a Range */
    CUT,           /* close after `cut` bytes, once */
    CUT_ALWAYS,    /* close after `cut` bytes, every time */
    IGNORE_RANGE,  /* CUT once, then 200 whatever was asked */
    WRONG_START,   /* CUT once, then a 206 from the wrong place */
    UNSATISFIED,   /* CUT once, then 416 */
    PIECES,        /* CUT once, then 206 replies of at most `cut` bytes */
    STARRED,       /* PIECES, but Content-Range gives no total */
    UNASKED,       /* a 206 nothing asked for */
    FLIP,          /* one byte wrong */
    SHORT,         /* one byte missing, framed to match */
    LONG,          /* one byte too many, length announced */
    LONG_UNFRAMED, /* one byte too many, no Content-Length */
    CUT_UNFRAMED,  /* no length, closed after `cut` bytes, once */
    CHUNKED_SHORT, /* one byte missing, the chunks properly ended */
    OVERSTATED,    /* every byte, then closed short of Content-Length */
    MISSING,       /* 404 */
    BIG_ERROR      /* 503 with a body past the cap */
};

static enum mode g_mode;
static size_t g_size, g_cut;
static int g_hits, g_credentials, g_redirect;
static unsigned long long g_last_range; /* 0 without one */
static int g_tls_port, g_plain_port;

static unsigned char blob_byte(size_t i) {
    return (unsigned char)(((unsigned long)i * 2654435761UL) >> 13);
}

static int send_bytes(int fd, SSL *ssl, const void *data, size_t len) {
    const char *p = data;
    while (len) {
        long n =
            ssl ? (long)SSL_write(ssl, p, (int)len) : (long)write(fd, p, len);
        if (n <= 0) return 0;
        p += n;
        len -= (size_t)n;
    }
    return 1;
}

static void send_blob(int fd, SSL *ssl, size_t from, size_t to) {
    unsigned char chunk[8192];
    while (from < to) {
        size_t n = to - from < sizeof chunk ? to - from : sizeof chunk;
        for (size_t i = 0; i < n; i++) {
            chunk[i] = blob_byte(from + i);
            if (g_mode == FLIP && from + i == g_size / 2) chunk[i] ^= 1;
        }
        if (!send_bytes(fd, ssl, chunk, n)) return;
        from += n;
    }
}

static void answer(int fd, SSL *ssl, const char *request) {
    char head[512];
    const char *range = strstr(request, "Range: bytes=");
    size_t from = range ? (size_t)strtoull(range + 13, NULL, 10) : 0;
    g_hits++;
    g_last_range = from;
    if (strstr(request, TOKEN) || strstr(request, "Authorization:") ||
        strstr(request, "atproto-proxy:") ||
        strstr(request, "atproto-accept-labelers:"))
        g_credentials++;

    if (g_redirect && !strstr(request, "GET /cdn/")) {
        snprintf(head, sizeof head,
                 "HTTP/1.1 302 Found\r\nLocation: https://localhost:%d/cdn/x"
                 "\r\nContent-Length: 9\r\nConnection: close\r\n\r\nelsewhere",
                 g_tls_port);
        send_bytes(fd, ssl, head, strlen(head));
        return;
    }
    if (g_mode == MISSING) {
        static const char body[] = "{\"error\":\"BlobNotFound\","
                                   "\"message\":\"no such blob\"}";
        snprintf(head, sizeof head,
                 "HTTP/1.1 404 Not Found\r\nContent-Type: application/json\r\n"
                 "Content-Length: %zu\r\nConnection: close\r\n\r\n%s",
                 sizeof body - 1, body);
        send_bytes(fd, ssl, head, strlen(head));
        return;
    }
    if (g_mode == BIG_ERROR) {
        snprintf(head, sizeof head,
                 "HTTP/1.1 503 Unavailable\r\nContent-Length: %zu\r\n"
                 "Connection: close\r\n\r\n",
                 g_size);
        send_bytes(fd, ssl, head, strlen(head));
        send_blob(fd, ssl, 0, g_size);
        return;
    }

    size_t size = g_size;
    if (g_mode == SHORT) size--;
    if (g_mode == LONG || g_mode == LONG_UNFRAMED) size++;
    size_t to = size;
    int partial = range != NULL;
    if (g_mode == IGNORE_RANGE) partial = 0;
    if (g_mode == UNASKED) partial = 1;
    if ((g_mode == PIECES || g_mode == STARRED) && range && to - from > g_cut)
        to = from + g_cut;
    if (g_mode == UNSATISFIED && range) {
        snprintf(head, sizeof head,
                 "HTTP/1.1 416 Range Not Satisfiable\r\n"
                 "Content-Length: 0\r\nConnection: close\r\n\r\n");
        send_bytes(fd, ssl, head, strlen(head));
        return;
    }
    if (!partial) from = 0;

    if (g_mode == CHUNKED_SHORT) {
        snprintf(head, sizeof head,
                 "HTTP/1.1 200 OK\r\nTransfer-Encoding: Chunked\r\n"
                 "Connection: close\r\n\r\n%zx\r\n",
                 g_size - 1);
        if (!send_bytes(fd, ssl, head, strlen(head))) return;
        send_blob(fd, ssl, 0, g_size - 1);
        send_bytes(fd, ssl, "\r\n0\r\n\r\n", 7);
        return;
    }
    if (g_mode == CUT_UNFRAMED && !range) {
        snprintf(head, sizeof head,
                 "HTTP/1.1 200 OK\r\nConnection: close\r\n\r\n");
        if (send_bytes(fd, ssl, head, strlen(head)))
            send_blob(fd, ssl, 0, g_cut);
        return;
    }
    if (g_mode == LONG_UNFRAMED) {
        snprintf(head, sizeof head,
                 "HTTP/1.1 200 OK\r\nConnection: close\r\n\r\n");
    } else if (partial) {
        size_t claimed = from + (g_mode == WRONG_START && range ? 1 : 0);
        snprintf(head, sizeof head,
                 "HTTP/1.1 206 Partial Content\r\n"
                 "Content-Range: bytes %zu-%zu/%zu\r\n"
                 "Content-Length: %zu\r\nConnection: close\r\n\r\n",
                 claimed, to - 1, size, to - from);
        if (g_mode == STARRED) {
            /* The same head with "*" for the total. */
            snprintf(head, sizeof head,
                     "HTTP/1.1 206 Partial Content\r\n"
                     "Content-Range: bytes %zu-%zu/*\r\n"
                     "Content-Length: %zu\r\nConnection: close\r\n\r\n",
                     claimed, to - 1, to - from);
        }
    } else {
        snprintf(head, sizeof head,
                 "HTTP/1.1 200 OK\r\nContent-Length: %zu\r\n"
                 "Connection: close\r\n\r\n",
                 size + (g_mode == OVERSTATED ? 1 : 0));
    }
    if (!send_bytes(fd, ssl, head, strlen(head))) return;

    int cuts = g_mode == CUT || g_mode == CUT_ALWAYS ||
               g_mode == IGNORE_RANGE || g_mode == WRONG_START ||
               g_mode == UNSATISFIED || g_mode == PIECES || g_mode == STARRED;
    if (cuts && (g_mode == CUT_ALWAYS || !range) && from + g_cut < to)
        to = from + g_cut;
    send_blob(fd, ssl, from, to);
}

typedef struct {
    int fd;
    SSL_CTX *tls; /* NULL for plain HTTP */
} listener;

static void *serve(void *arg) {
    listener *l = arg;
    for (;;) {
        int fd = accept(l->fd, NULL, NULL);
        if (fd < 0) continue;
        char request[4096] = "";
        size_t got = 0;
        SSL *ssl = NULL;
        if (l->tls) {
            ssl = SSL_new(l->tls);
            SSL_set_fd(ssl, fd);
            if (SSL_accept(ssl) != 1) {
                SSL_free(ssl);
                close(fd);
                continue;
            }
        }
        while (got < sizeof(request) - 1 && !strstr(request, "\r\n\r\n")) {
            ssize_t n =
                ssl ? SSL_read(ssl, request + got,
                               (int)(sizeof(request) - 1 - got))
                    : read(fd, request + got, sizeof(request) - 1 - got);
            if (n <= 0) break;
            got += (size_t)n;
            request[got] = '\0';
        }
        answer(fd, ssl, request);
        if (ssl) {
            SSL_shutdown(ssl);
            SSL_free(ssl);
        }
        close(fd);
    }
    return NULL;
}

static int accept_on(int fd, SSL_CTX *tls) {
    listener *l = malloc(sizeof *l);
    pthread_t thread;
    if (!l) return 0;
    l->fd = fd;
    l->tls = tls;
    if (listen(fd, 8) != 0 || pthread_create(&thread, NULL, serve, l) != 0) {
        free(l);
        return 0;
    }
    pthread_detach(thread);
    return 1;
}

/* Listen on one port of both loopback addresses: "localhost" is tried as ::1
 * first, so whatever else held that port would otherwise answer. Returns the
 * port, or 0. */
static int start_server(SSL_CTX *tls) {
    for (int attempt = 0; attempt < 20; attempt++) {
        struct sockaddr_in v4 = {0};
        struct sockaddr_in6 v6 = {0};
        socklen_t len = sizeof v4;
        v4.sin_family = AF_INET;
        v4.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        int fd = socket(AF_INET, SOCK_STREAM, 0);
        if (fd < 0 || bind(fd, (struct sockaddr *)&v4, sizeof v4) != 0 ||
            getsockname(fd, (struct sockaddr *)&v4, &len) != 0)
            return 0;
        v6.sin6_family = AF_INET6;
        v6.sin6_addr = in6addr_loopback;
        v6.sin6_port = v4.sin_port;
        int fd6 = socket(AF_INET6, SOCK_STREAM, 0);
        if (fd6 >= 0 && bind(fd6, (struct sockaddr *)&v6, sizeof v6) != 0) {
            int taken = errno == EADDRINUSE;
            close(fd6);
            fd6 = -1;
            if (taken) { /* try another port */
                close(fd);
                continue;
            }
        }
        if (!accept_on(fd, tls) || (fd6 >= 0 && !accept_on(fd6, tls))) return 0;
        return ntohs(v4.sin_port);
    }
    return 0;
}

/* A self-signed certificate for localhost, written to `path` to be trusted. */
static SSL_CTX *tls_context(const char *path) {
    EVP_PKEY_CTX *gen = EVP_PKEY_CTX_new_id(EVP_PKEY_EC, NULL);
    EVP_PKEY *key = NULL;
    EVP_PKEY_keygen_init(gen);
    EVP_PKEY_CTX_set_ec_paramgen_curve_nid(gen, NID_X9_62_prime256v1);
    EVP_PKEY_keygen(gen, &key);
    EVP_PKEY_CTX_free(gen);

    X509 *cert = X509_new();
    X509_set_version(cert, 2);
    ASN1_INTEGER_set(X509_get_serialNumber(cert), 1);
    X509_gmtime_adj(X509_getm_notBefore(cert), -3600);
    X509_gmtime_adj(X509_getm_notAfter(cert), 86400);
    X509_set_pubkey(cert, key);
    X509_NAME *name = X509_get_subject_name(cert);
    X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC,
                               (const unsigned char *)"localhost", -1, -1, 0);
    X509_set_issuer_name(cert, name);
    X509_EXTENSION *san =
        X509V3_EXT_conf_nid(NULL, NULL, NID_subject_alt_name, "DNS:localhost");
    X509_add_ext(cert, san, -1);
    X509_EXTENSION_free(san);
    X509_sign(cert, key, EVP_sha256());

    FILE *file = fopen(path, "w");
    if (!file) return NULL;
    PEM_write_X509(file, cert);
    fclose(file);

    SSL_CTX *ctx = SSL_CTX_new(TLS_server_method());
    SSL_CTX_use_certificate(ctx, cert);
    SSL_CTX_use_PrivateKey(ctx, key);
    X509_free(cert);
    EVP_PKEY_free(key);
    return ctx;
}

/* The CID of the first `size` generated bytes, as a string. */
static char *blob_cid(size_t size, unsigned char codec) {
    wf_sha256 sha;
    unsigned char chunk[4096];
    wf_cid cid = {{0x01, 0, 0x12, 0x20}, 36};
    char *out = NULL;
    wf_sha256_init(&sha);
    for (size_t at = 0; at < size;) {
        size_t n = size - at < sizeof chunk ? size - at : sizeof chunk;
        for (size_t i = 0; i < n; i++) chunk[i] = blob_byte(at + i);
        wf_sha256_update(&sha, chunk, n);
        at += n;
    }
    cid.bytes[1] = codec;
    wf_sha256_final(&sha, cid.bytes + 4);
    out = wf_cid_to_string(&cid);
    return out;
}

/* What the callback saw. */
typedef struct {
    size_t got, largest;
    int wrong;      /* a byte that was not the next one */
    size_t fail_at; /* refuse once this many have arrived; 0 = never */
} sink_state;

static wf_status take(void *userdata, const unsigned char *data, size_t len) {
    sink_state *s = userdata;
    if (s->fail_at && s->got + len >= s->fail_at) return WF_ERR_PERMISSION;
    for (size_t i = 0; i < len; i++)
        if (data[i] != blob_byte(s->got + i)) s->wrong = 1;
    s->got += len;
    if (len > s->largest) s->largest = len;
    return WF_OK;
}

/* A logged-in client with a small response cap, pointed at loopback. */
static wf_xrpc_client *make_client(const char *ca, int tls) {
    char base[64];
    snprintf(base, sizeof base, "%s://%s:%d", tls ? "https" : "http",
             tls ? "localhost" : "127.0.0.1", tls ? g_tls_port : g_plain_port);
    wf_xrpc_client *client = wf_xrpc_client_new(base);
    wf_xrpc_client_set_ca_bundle(client, ca);
    wf_xrpc_client_set_auth(client, TOKEN);
    wf_xrpc_client_set_proxy(client, "did:web:api.example.test#bsky_appview");
    wf_xrpc_client_set_accept_labelers(client, "did:plc:labeler");
    wf_xrpc_client_set_max_response_bytes(client, 4096);
    return client;
}

static void serve_blob(enum mode mode, size_t size, size_t cut) {
    g_mode = mode;
    g_size = size;
    g_cut = cut;
    g_hits = 0;
    g_redirect = 0;
    g_last_range = 0;
}

#define SIZE 200000
#define CUT_AT 70000

/* Run once on a new download; the caller frees it. */
static wf_blob_download *start(wf_xrpc_client *client, const char *cid,
                               uint64_t expected, uint64_t max,
                               sink_state *sink, wf_status want) {
    wf_blob_download *d = NULL;
    memset(sink, 0, sizeof *sink);
    WF_CHECK(wf_blob_download_new(DID, cid, expected, max, &d) == WF_OK);
    wf_status got = wf_blob_download_run(d, client, take, sink);
    if (got != want)
        fprintf(stderr, "mode %d: status %d, wanted %d\n", g_mode, got, want);
    WF_CHECK(got == want);
    WF_CHECK(!sink->wrong || g_mode == FLIP);
    return d;
}

static void test_whole_and_resumed(const char *ca) {
    wf_xrpc_client *client = make_client(ca, 0);
    char *cid = blob_cid(SIZE, 0x55);
    sink_state sink;
    wf_blob_download *d;

    serve_blob(SERVE, SIZE, 0);
    g_credentials = 0;
    d = start(client, cid, SIZE, 0, &sink, WF_OK);
    WF_CHECK(sink.got == SIZE && wf_blob_download_received(d) == SIZE);
    WF_CHECK(g_hits == 1 && g_last_range == 0 && g_credentials == 0);
    WF_CHECK(wf_blob_download_run(d, client, take, &sink) == WF_ERR_STATE);
    WF_CHECK(g_hits == 1);
    wf_blob_download_free(d);

    /* Cut mid-body, then continued from there; with and without a size. */
    for (int known = 0; known < 2; known++) {
        serve_blob(CUT, SIZE, CUT_AT);
        d = start(client, cid, known ? SIZE : 0, 0, &sink, WF_ERR_NETWORK);
        WF_CHECK(sink.got == CUT_AT);
        WF_CHECK(wf_blob_download_run(d, client, take, &sink) == WF_OK);
        WF_CHECK(sink.got == SIZE && !sink.wrong);
        WF_CHECK(g_hits == 2 && g_last_range == CUT_AT);
        wf_blob_download_free(d);
    }

    /* A server that ignores the range: the repeated bytes are not given out. */
    serve_blob(IGNORE_RANGE, SIZE, CUT_AT);
    d = start(client, cid, SIZE, 0, &sink, WF_ERR_NETWORK);
    WF_CHECK(wf_blob_download_run(d, client, take, &sink) == WF_OK);
    WF_CHECK(sink.got == SIZE && !sink.wrong && g_last_range == CUT_AT);
    wf_blob_download_free(d);

    /* A range from the wrong place gives nothing and can be tried again. */
    serve_blob(WRONG_START, SIZE, CUT_AT);
    d = start(client, cid, SIZE, 0, &sink, WF_ERR_NETWORK);
    WF_CHECK(wf_blob_download_run(d, client, take, &sink) == WF_ERR_PARSE);
    WF_CHECK(sink.got == CUT_AT);
    g_mode = SERVE;
    WF_CHECK(wf_blob_download_run(d, client, take, &sink) == WF_OK);
    WF_CHECK(sink.got == SIZE && !sink.wrong);
    wf_blob_download_free(d);

    /* 416 when what we hold is not the blob. */
    serve_blob(UNSATISFIED, SIZE, CUT_AT);
    d = start(client, cid, 0, 0, &sink, WF_ERR_NETWORK);
    WF_CHECK(wf_blob_download_run(d, client, take, &sink) == WF_ERR_VALIDATION);
    WF_CHECK(wf_blob_download_run(d, client, take, &sink) == WF_ERR_STATE);
    wf_blob_download_free(d);

    /* Served a piece at a time. */
    serve_blob(PIECES, SIZE, CUT_AT);
    d = start(client, cid, 0, 0, &sink, WF_ERR_NETWORK);
    WF_CHECK(wf_blob_download_run(d, client, take, &sink) == WF_ERR_NETWORK);
    WF_CHECK(wf_blob_download_run(d, client, take, &sink) == WF_OK);
    WF_CHECK(sink.got == SIZE && !sink.wrong && g_hits == 3);
    wf_blob_download_free(d);

    /* A piece with no total is still a piece when the size was declared. */
    serve_blob(STARRED, SIZE, CUT_AT);
    d = start(client, cid, SIZE, 0, &sink, WF_ERR_NETWORK);
    WF_CHECK(wf_blob_download_run(d, client, take, &sink) == WF_ERR_NETWORK);
    WF_CHECK(wf_blob_download_run(d, client, take, &sink) == WF_OK);
    WF_CHECK(sink.got == SIZE && !sink.wrong && g_hits == 3);
    wf_blob_download_free(d);

    /* With no length and no chunking, a close is how a reply ends, so one
     * short of the declared size was cut off. Over HTTP and HTTPS. */
    for (int tls = 0; tls < 2; tls++) {
        wf_xrpc_client *other = make_client(ca, tls);
        serve_blob(CUT_UNFRAMED, SIZE, CUT_AT);
        d = start(other, cid, SIZE, 0, &sink, WF_ERR_NETWORK);
        WF_CHECK(sink.got == CUT_AT);
        WF_CHECK(wf_blob_download_run(d, other, take, &sink) == WF_OK);
        WF_CHECK(sink.got == SIZE && !sink.wrong && g_last_range == CUT_AT);
        wf_blob_download_free(d);
        wf_xrpc_client_free(other);
    }

    /* Properly ended chunks are a whole reply: a short one is wrong. */
    serve_blob(CHUNKED_SHORT, SIZE, 0);
    d = start(client, cid, SIZE, 0, &sink, WF_ERR_VALIDATION);
    wf_blob_download_free(d);

    serve_blob(UNASKED, SIZE, 0);
    d = start(client, cid, SIZE, 0, &sink, WF_ERR_PARSE);
    WF_CHECK(sink.got == 0);
    wf_blob_download_free(d);

    /* Broken after the last byte: the CID says it is all there. */
    serve_blob(OVERSTATED, SIZE, 0);
    d = start(client, cid, 0, 0, &sink, WF_OK);
    WF_CHECK(sink.got == SIZE && g_hits == 1);
    wf_blob_download_free(d);

    free(cid);
    wf_xrpc_client_free(client);
}

static void test_rejections(const char *ca) {
    wf_xrpc_client *client = make_client(ca, 0);
    char *cid = blob_cid(SIZE, 0x55);
    sink_state sink;
    wf_blob_download *d;
    static const enum mode bad[] = {FLIP, SHORT, LONG, LONG_UNFRAMED};

    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        for (int known = 0; known < 2; known++) {
            serve_blob(bad[i], SIZE, 0);
            d = start(client, cid, known ? SIZE : 0, 0, &sink,
                      WF_ERR_VALIDATION);
            /* Never more than the size allows. */
            if (known) WF_CHECK(sink.got <= SIZE);
            WF_CHECK(wf_blob_download_run(d, client, take, &sink) ==
                     WF_ERR_STATE);
            wf_blob_download_free(d);
        }
    }

    /* A limit below the blob, refused from the announced length or in flight.
     */
    serve_blob(SERVE, SIZE, 0);
    d = start(client, cid, 0, SIZE - 1, &sink, WF_ERR_VALIDATION);
    WF_CHECK(sink.got == 0);
    wf_blob_download_free(d);
    serve_blob(LONG_UNFRAMED, SIZE, 0);
    d = start(client, cid, 0, 1000, &sink, WF_ERR_VALIDATION);
    WF_CHECK(sink.got <= 1000);
    wf_blob_download_free(d);

    /* The callback's refusal comes back as it was. */
    serve_blob(SERVE, SIZE, 0);
    d = NULL;
    memset(&sink, 0, sizeof sink);
    sink.fail_at = CUT_AT;
    WF_CHECK(wf_blob_download_new(DID, cid, SIZE, 0, &d) == WF_OK);
    WF_CHECK(wf_blob_download_run(d, client, take, &sink) == WF_ERR_PERMISSION);
    WF_CHECK(wf_blob_download_run(d, client, take, &sink) == WF_ERR_STATE);
    wf_blob_download_free(d);

    /* Error replies never reach the callback. */
    serve_blob(MISSING, SIZE, 0);
    d = start(client, cid, SIZE, 0, &sink, WF_ERR_HTTP);
    WF_CHECK(sink.got == 0);
    WF_CHECK(wf_xrpc_last_error(client) != NULL &&
             strcmp(wf_xrpc_last_error(client), "no such blob") == 0);
    g_mode = SERVE;
    WF_CHECK(wf_blob_download_run(d, client, take, &sink) == WF_OK);
    wf_blob_download_free(d);
    serve_blob(BIG_ERROR, SIZE, 0);
    d = start(client, cid, SIZE, 0, &sink, WF_ERR_HTTP);
    WF_CHECK(sink.got == 0);
    wf_blob_download_free(d);

    /* An empty blob. */
    char *empty = blob_cid(0, 0x55);
    serve_blob(SERVE, 0, 0);
    d = start(client, empty, 0, 0, &sink, WF_OK);
    WF_CHECK(sink.got == 0);
    wf_blob_download_free(d);
    free(empty);

    /* Arguments refused before any request. */
    char *cbor = blob_cid(SIZE, 0x71);
    serve_blob(SERVE, SIZE, 0);
    d = NULL;
    WF_CHECK(wf_blob_download_new(DID, cbor, 0, 0, &d) == WF_ERR_INVALID_ARG);
    WF_CHECK(wf_blob_download_new(DID, "nonsense", 0, 0, &d) ==
             WF_ERR_INVALID_ARG);
    WF_CHECK(wf_blob_download_new("not a did", cid, 0, 0, &d) ==
             WF_ERR_INVALID_ARG);
    WF_CHECK(wf_blob_download_new(DID, cid, 100, 99, &d) == WF_ERR_INVALID_ARG);
    WF_CHECK(d == NULL && g_hits == 0);
    free(cbor);
    free(cid);
    wf_xrpc_client_free(client);
}

static void test_redirects(const char *ca) {
    char *cid = blob_cid(SIZE, 0x55);
    sink_state sink;

    /* HTTPS follows, and the redirect's own body is not part of the blob. */
    wf_xrpc_client *client = make_client(ca, 1);
    serve_blob(SERVE, SIZE, 0);
    g_redirect = 1;
    g_credentials = 0;
    wf_blob_download *d = start(client, cid, SIZE, 0, &sink, WF_OK);
    WF_CHECK(sink.got == SIZE && g_hits == 2 && g_credentials == 0);
    wf_blob_download_free(d);
    wf_xrpc_client_free(client);

    /* Plain HTTP follows none. */
    client = make_client(ca, 0);
    serve_blob(SERVE, SIZE, 0);
    g_redirect = 1;
    d = start(client, cid, SIZE, 0, &sink, WF_ERR_HTTP);
    WF_CHECK(sink.got == 0 && g_hits == 1);
    wf_blob_download_free(d);
    wf_xrpc_client_free(client);
    free(cid);
}

static int exists(const char *path) {
    struct stat st;
    return stat(path, &st) == 0;
}

static int holds_blob(const char *path, size_t size) {
    FILE *file = fopen(path, "rb");
    size_t i = 0;
    int c, ok = 1;
    if (!file) return 0;
    while ((c = fgetc(file)) != EOF)
        if ((unsigned char)c != blob_byte(i++)) ok = 0;
    fclose(file);
    return ok && i == size;
}

static void test_file(const char *ca) {
    wf_xrpc_client *client = make_client(ca, 0);
    char *cid = blob_cid(SIZE, 0x55);
    char dir[] = "/tmp/wf-blob-XXXXXX";
    char path[64], part[80];
    WF_CHECK(mkdtemp(dir) != NULL);
    snprintf(path, sizeof path, "%s/blob", dir);
    snprintf(part, sizeof part, "%s.part", path);

    static const enum mode failing[] = {CUT, FLIP, SHORT, MISSING};
    static const wf_status wanted[] = {WF_ERR_NETWORK, WF_ERR_VALIDATION,
                                       WF_ERR_VALIDATION, WF_ERR_HTTP};
    for (size_t i = 0; i < 4; i++) {
        serve_blob(failing[i], SIZE, CUT_AT);
        WF_CHECK(wf_sync_get_blob_to_file(client, DID, cid, SIZE, 0, path) ==
                 wanted[i]);
        WF_CHECK(!exists(path) && !exists(part));
    }

    /* A failure leaves an earlier file alone; a success replaces it. */
    FILE *file = fopen(path, "wb");
    fputs("old", file);
    fclose(file);
    serve_blob(CUT, SIZE, CUT_AT);
    WF_CHECK(wf_sync_get_blob_to_file(client, DID, cid, SIZE, 0, path) ==
             WF_ERR_NETWORK);
    struct stat st;
    WF_CHECK(stat(path, &st) == 0 && st.st_size == 3);
    serve_blob(SERVE, SIZE, 0);
    WF_CHECK(wf_sync_get_blob_to_file(client, DID, cid, SIZE, 0, path) ==
             WF_OK);
    WF_CHECK(holds_blob(path, SIZE) && !exists(part));
    unlink(path);

    /* A directory in the way stays. */
    WF_CHECK(mkdir(path, 0700) == 0);
    WF_CHECK(wf_sync_get_blob_to_file(client, DID, cid, SIZE, 0, path) ==
             WF_ERR_STATE);
    WF_CHECK(exists(path) && !exists(part));
    rmdir(path);
    rmdir(dir);
    free(cid);
    wf_xrpc_client_free(client);
}

/* rename() as Windows and the consoles have it: never onto something. */
static int g_moves, g_fail_move; /* which call fails for its own reason */

static int strict_move(const char *from, const char *to) {
    if (++g_moves == g_fail_move || exists(to)) return -1;
    return rename(from, to);
}

static void put(const char *path, const char *text) {
    FILE *file = fopen(path, "wb");
    if (!file) return;
    fputs(text, file);
    fclose(file);
}

static int reads(const char *path, const char *text) {
    char got[16] = "";
    FILE *file = fopen(path, "rb");
    if (!file) return 0;
    size_t n = fread(got, 1, sizeof got - 1, file);
    fclose(file);
    return n == strlen(text) && memcmp(got, text, n) == 0;
}

static wf_status replace(const char *part, const char *path, int fail,
                         int *keep) {
    g_moves = 0;
    g_fail_move = fail;
    *keep = 0;
    return wf_blob_replace(part, path, strict_move, keep);
}

/* The fallback behind wf_sync_get_blob_to_file on those platforms. */
static void test_replace(void) {
    char dir[] = "/tmp/wf-replace-XXXXXX";
    char path[64], part[80];
    int keep;
    WF_CHECK(mkdtemp(dir) != NULL);
    snprintf(path, sizeof path, "%s/blob", dir);
    snprintf(part, sizeof part, "%s.part", path);

    /* Nothing in the way: one rename. */
    put(part, "new");
    WF_CHECK(replace(part, path, 0, &keep) == WF_OK);
    WF_CHECK(reads(path, "new") && !exists(part) && g_moves == 1 && !keep);

    /* An old file is removed and the new one takes its place. */
    put(path, "old");
    put(part, "new");
    WF_CHECK(replace(part, path, 0, &keep) == WF_OK);
    WF_CHECK(reads(path, "new") && !exists(part) && g_moves == 2 && !keep);

    /* The second rename fails: the download is the only copy, so keep it. */
    put(path, "old");
    put(part, "new");
    WF_CHECK(replace(part, path, 2, &keep) == WF_ERR_STATE);
    WF_CHECK(!exists(path) && reads(part, "new") && keep);
    unlink(part);

    /* A directory in the way stays, and so does nothing else. */
    WF_CHECK(mkdir(path, 0700) == 0);
    put(part, "new");
    WF_CHECK(replace(part, path, 0, &keep) == WF_ERR_STATE);
    WF_CHECK(exists(path) && g_moves == 1 && !keep);
    rmdir(path);

    /* No old file and the rename fails: nothing to remove or keep. */
    WF_CHECK(replace(part, path, 1, &keep) == WF_ERR_STATE);
    WF_CHECK(!exists(path) && !keep);
    unlink(part);
    rmdir(dir);
}

static size_t peak_memory(void) {
    struct rusage usage;
    getrusage(RUSAGE_SELF, &usage);
#ifdef __APPLE__
    return (size_t)usage.ru_maxrss;
#else
    return (size_t)usage.ru_maxrss * 1024;
#endif
}

/* Run first, before anything else has raised the peak. */
static void test_memory(const char *ca) {
    const size_t size = (size_t)64 << 20;
    wf_xrpc_client *client = make_client(ca, 0);
    char *cid = blob_cid(size, 0x55);
    sink_state sink;

    serve_blob(SERVE, size, 0);
    size_t before = peak_memory();
    wf_blob_download *d = start(client, cid, size, 0, &sink, WF_OK);
    size_t streamed = peak_memory() - before;
    WF_CHECK(sink.got == size);
    WF_CHECK(sink.largest <= (size_t)1 << 20);
    wf_blob_download_free(d);

    /* The control: the buffered call holds all of it, so the measure works. */
    unsigned char *data = NULL;
    size_t len = 0;
    wf_xrpc_client_set_max_response_bytes(client, size + 1);
    before = peak_memory();
    WF_CHECK(wf_sync_get_blob(client, DID, cid, &data, &len) == WF_OK);
    size_t buffered = peak_memory() - before;
    WF_CHECK(len == size);
    free(data);
    fprintf(stderr,
            "64 MiB blob: peak grew %zu KiB streamed, %zu KiB buffered; "
            "largest chunk %zu\n",
            streamed >> 10, buffered >> 10, sink.largest);
#ifndef WF_TEST_SANITISED
    WF_CHECK(streamed < (size_t)16 << 20);
    WF_CHECK(buffered > (size_t)48 << 20);
#endif
    free(cid);
    wf_xrpc_client_free(client);
}

/* The handler seam, which is also all that Wii and Windows have. */
static wf_status whole_handler(void *userdata, const char *method,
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
    WF_CHECK(header_count == 0);
    WF_CHECK(strstr(url, "/xrpc/com.atproto.sync.getBlob?did=did%3Aplc%3A") !=
             NULL);
    out->status = 200;
    out->body = malloc(100);
    if (!out->body) return WF_ERR_ALLOC;
    for (size_t i = 0; i < 100; i++) out->body[i] = (char)blob_byte(i);
    out->body_len = 100;
    return WF_OK;
}

static void test_handler(const char *ca) {
    wf_xrpc_client *client = make_client(ca, 0);
    char *cid = blob_cid(100, 0x55);
    sink_state sink;
    serve_blob(SERVE, 100, 0);
    wf_xrpc_set_handler(client, whole_handler, NULL);
    wf_blob_download *d = start(client, cid, 100, 0, &sink, WF_OK);
    WF_CHECK(sink.got == 100 && g_hits == 0);
    wf_blob_download_free(d);
    free(cid);
    wf_xrpc_client_free(client);
}

int main(void) {
    signal(SIGPIPE, SIG_IGN);
    setenv("NO_PROXY", "*", 1);
    setenv("no_proxy", "*", 1);

    char ca[] = "/tmp/wf-blob-ca-XXXXXX";
    int fd = mkstemp(ca);
    WF_CHECK(fd >= 0);
    close(fd);
    SSL_CTX *ctx = tls_context(ca);
    WF_CHECK(ctx != NULL);
    g_tls_port = start_server(ctx);
    g_plain_port = start_server(NULL);
    WF_CHECK(g_tls_port > 0 && g_plain_port > 0);

    test_memory(ca);
    test_whole_and_resumed(ca);
    test_rejections(ca);
    test_redirects(ca);
    test_file(ca);
    test_replace();
    test_handler(ca);
    unlink(ca);
    WF_TEST_SUMMARY();
}
