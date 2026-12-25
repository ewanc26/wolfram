/*
 * test_identity_lookup.c -- handle and DID lookups go to hosts the caller has
 * no account with, so they carry none of the client's credentials, stay on
 * HTTPS through redirects and follow few of them.
 *
 * The redirect and credential cases run against real HTTPS and HTTP servers on
 * loopback, with a certificate made here; the rest use the handler seam.
 */
#include "test.h"
#include "wolfram/identity.h"
#include "wolfram/plc.h"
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
#include <sys/socket.h>
#include <unistd.h>

#define TOKEN "SECRET-ACCESS-TOKEN"

static int g_tls_hits, g_plain_hits, g_credentials;
static int g_tls_port, g_plain_port;

static void saw_request(const char *request) {
    if (strstr(request, TOKEN) || strstr(request, "Authorization:") ||
        strstr(request, "atproto-proxy:") ||
        strstr(request, "atproto-accept-labelers:"))
        g_credentials++;
}

/* /hop/N redirects N more times over HTTPS; /down goes to plain HTTP. */
static void reply_to(const char *request, char *reply, size_t cap) {
    char path[256] = "";
    char location[256] = "";
    sscanf(request, "GET %255s", path);
    const char *hop = strstr(path, "hop");
    if (hop && atoi(hop + 3) > 0)
        snprintf(location, sizeof location, "https://localhost:%d/hop%d",
                 g_tls_port, atoi(hop + 3) - 1);
    else if (strstr(path, "down"))
        snprintf(location, sizeof location, "http://127.0.0.1:%d/landed",
                 g_plain_port);
    if (location[0])
        snprintf(reply, cap,
                 "HTTP/1.1 302 Found\r\nLocation: %s\r\n"
                 "Content-Length: 0\r\nConnection: close\r\n\r\n",
                 location);
    else
        snprintf(reply, cap,
                 "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n"
                 "Content-Length: 2\r\nConnection: close\r\n\r\n{}");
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
        char reply[512];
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
        if (l->tls)
            g_tls_hits++;
        else
            g_plain_hits++;
        saw_request(request);
        reply_to(request, reply, sizeof reply);
        if (ssl) {
            SSL_write(ssl, reply, (int)strlen(reply));
            SSL_shutdown(ssl);
            SSL_free(ssl);
        } else {
            (void)!write(fd, reply, strlen(reply));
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

/* A logged-in client with everything a lookup must leave behind. */
static wf_xrpc_client *logged_in_client(const char *ca) {
    wf_xrpc_client *client = wf_xrpc_client_new("https://pds.example.test");
    wf_xrpc_client_set_ca_bundle(client, ca);
    wf_xrpc_client_set_auth(client, TOKEN);
    wf_xrpc_client_set_proxy(client, "did:web:api.example.test#bsky_appview");
    wf_xrpc_client_set_accept_labelers(client, "did:plc:labeler");
    return client;
}

static void fetch_from_directory(wf_xrpc_client *client, const char *did) {
    char *json = NULL;
    long http = 0;
    g_tls_hits = g_plain_hits = g_credentials = 0;
    wf_did_resolve_raw_status(client, did, &json, &http);
    free(json);
}

static void test_servers(const char *ca) {
    wf_xrpc_client *client = logged_in_client(ca);
    char base[64];
    snprintf(base, sizeof base, "https://localhost:%d", g_tls_port);
    WF_CHECK(wf_did_set_plc_directory(base) == WF_OK);

    fetch_from_directory(client, "did:plc:plain");
    WF_CHECK(g_tls_hits == 1);
    WF_CHECK(g_credentials == 0);

    /* HTTPS never steps down to HTTP. */
    fetch_from_directory(client, "did:plc:down");
    WF_CHECK(g_tls_hits == 1);
    WF_CHECK(g_plain_hits == 0);

    /* Three redirects are followed, a fourth is not. */
    fetch_from_directory(client, "did:plc:hop3");
    WF_CHECK(g_tls_hits == 4);
    WF_CHECK(g_credentials == 0);
    fetch_from_directory(client, "did:plc:hop4");
    WF_CHECK(g_tls_hits == 4);

    /* A client that follows none still follows none. */
    wf_xrpc_client_set_max_redirects(client, 0);
    fetch_from_directory(client, "did:plc:hop1");
    WF_CHECK(g_tls_hits == 1);
    wf_xrpc_client_set_max_redirects(client, -1);

    /* The PLC log reads are lookups too. */
    char *cid = NULL, *json = NULL;
    g_tls_hits = g_credentials = 0;
    wf_plc_get_last_op(client, base, "did:plc:plain", &cid, &json);
    free(cid);
    free(json);
    json = NULL;
    wf_plc_get_audit_log(client, base, "did:plc:plain", &json);
    free(json);
    WF_CHECK(g_tls_hits == 2);
    WF_CHECK(g_credentials == 0);
    wf_did_set_plc_directory(NULL);

    /* A plain-HTTP origin (local development) follows no redirect at all. */
    char did[64];
    snprintf(did, sizeof did, "did:web:localhost%%3A%d", g_plain_port);
    fetch_from_directory(client, did);
    WF_CHECK(g_plain_hits == 1);
    WF_CHECK(g_credentials == 0);
    snprintf(base, sizeof base, "http://127.0.0.1:%d", g_plain_port);
    WF_CHECK(wf_did_set_plc_directory(base) == WF_OK);
    fetch_from_directory(client, "did:plc:hop1");
    WF_CHECK(g_plain_hits == 1);
    WF_CHECK(g_tls_hits == 0);
    wf_did_set_plc_directory(NULL);
    wf_xrpc_client_free(client);
}

static wf_status no_dns(void *userdata, const char *qname, char **out_did) {
    (void)userdata;
    (void)qname;
    (void)out_did;
    return WF_ERR_NOT_FOUND;
}

static int g_lookups, g_lookups_with_credentials, g_calls_with_token;

static wf_status recording_handler(void *userdata, const char *method,
                                   const char *url, const char *content_type,
                                   const char *body, size_t body_len,
                                   const wf_http_header *headers,
                                   size_t header_count, wf_response *out) {
    (void)userdata;
    (void)method;
    (void)content_type;
    (void)body;
    (void)body_len;
    int credentials = 0;
    for (size_t i = 0; i < header_count; i++)
        if (strstr(headers[i].value, TOKEN) ||
            strcmp(headers[i].name, "atproto-proxy") == 0 ||
            strcmp(headers[i].name, "atproto-accept-labelers") == 0)
            credentials++;
    if (strstr(url, "/.well-known/")) {
        g_lookups++;
        if (credentials) g_lookups_with_credentials++;
    } else if (credentials) {
        g_calls_with_token++;
    }
    out->status = 404;
    return WF_ERR_HTTP;
}

static void test_callers(const char *ca) {
    wf_handle_set_dns_txt_resolver(no_dns, NULL);

    wf_xrpc_client *client = logged_in_client(ca);
    wf_xrpc_set_handler(client, recording_handler, NULL);
    char *did = NULL;
    wf_handle_resolve(client, "someone.example.com", &did);
    free(did);
    wf_did_document doc = {0};
    wf_did_resolve(client, "did:web:other.example.com", &doc);
    wf_did_document_free(&doc);
    WF_CHECK(g_lookups == 2);
    WF_CHECK(g_lookups_with_credentials == 0);
    wf_xrpc_client_free(client);

    /* The client's own calls are still authorised. */
    client = logged_in_client(ca);
    wf_xrpc_set_handler(client, recording_handler, NULL);
    g_calls_with_token = 0;
    wf_response res = {0};
    wf_xrpc_query(client, "com.atproto.server.getSession", NULL, &res);
    wf_response_free(&res);
    WF_CHECK(g_calls_with_token == 1);
    wf_xrpc_client_free(client);
    wf_handle_set_dns_txt_resolver(NULL, NULL);
}

static int g_refreshes, g_expired_hits;

static wf_status counting_refresh(void *userdata) {
    (void)userdata;
    g_refreshes++;
    return WF_OK;
}

/* A lookup answered with ExpiredToken. */
static wf_status expired_handler(void *userdata, const char *method,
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
    g_expired_hits++;
    out->status = 401;
    out->body = strdup("{\"error\":\"ExpiredToken\"}");
    out->body_len = out->body ? strlen(out->body) : 0;
    return WF_ERR_HTTP;
}

/* Such a reply must not make the client refresh its session and ask again. */
static void test_lookup_never_refreshes(void) {
    wf_xrpc_client *client = wf_xrpc_client_new("https://pds.example.test");
    WF_CHECK(client != NULL);
    wf_xrpc_client_set_auth(client, TOKEN);
    wf_xrpc_client_set_refresh_handler(client, counting_refresh, NULL);
    wf_xrpc_set_handler(client, expired_handler, NULL);
    wf_handle_set_dns_txt_resolver(no_dns, NULL);
    char *did = NULL;
    WF_CHECK(wf_handle_resolve(client, "other.example.com", &did) != WF_OK);
    free(did);
    WF_CHECK(g_expired_hits == 1);
    WF_CHECK(g_refreshes == 0);
    wf_xrpc_client_free(client);
    wf_handle_set_dns_txt_resolver(NULL, NULL);
}

int main(void) {
    signal(SIGPIPE, SIG_IGN);
    setenv("NO_PROXY", "*", 1);
    setenv("no_proxy", "*", 1);
    wf_did_cache_configure(0, 0);

    char ca[] = "/tmp/wf-lookup-ca-XXXXXX";
    int fd = mkstemp(ca);
    WF_CHECK(fd >= 0);
    close(fd);
    SSL_CTX *ctx = tls_context(ca);
    WF_CHECK(ctx != NULL);
    g_tls_port = start_server(ctx);
    g_plain_port = start_server(NULL);
    WF_CHECK(g_tls_port > 0 && g_plain_port > 0);

    test_servers(ca);
    test_callers(ca);
    test_lookup_never_refreshes();
    unlink(ca);
    WF_TEST_SUMMARY();
}
