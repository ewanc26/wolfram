/**
 * wii_tls.c — TLS wrapper for the Nintendo Wii transport.
 *
 * Implements wii_tls.h on top of lwIP (libogc sockets + DNS) and mbedTLS.
 * The Wii has no application-facing cryptographic RNG, so this file requires
 * an installation-unique seed supplied by wf_wii_set_entropy_seed(). It must
 * come from a cryptographically secure generator on another machine. Timing,
 * addresses, the console MAC, and rand() are deliberately not accepted as
 * entropy.
 *   - clock: mbedtls_platform_time() backed by gettimeofday() so X.509
 *     NotBefore/NotAfter checks are meaningful.
 */

#include "wii_tls.h"
#include "wii_ca_bundle.h"
#include "wolfram/wii.h"

#include <limits.h>
#include <string.h>
#include <stdlib.h>
#include <errno.h>
#include <time.h>
#include <sys/time.h>

#include <network.h>

#include <pthread.h>

#include <mbedtls/platform.h>
#include <mbedtls/platform_time.h>
#include <mbedtls/error.h>
#include <mbedtls/entropy.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/x509_crt.h>
#include <mbedtls/ssl.h>
#include <mbedtls/net_sockets.h>

/* The library is built with tools/wii_mbedtls_config.h. Compiled against any
 * other config, its structures would not be the sizes this file allocates. */
#if defined(WOLFRAM_WII) && !defined(MBEDTLS_THREADING_C)
#error "Rebuild the Wii mbedTLS with tools/build_wii_mbedtls.sh"
#endif

/* ── Global TLS state ───────────────────────────────────────────────── */

/* Guards the global TLS and DRBG state below. mbedTLS's CTR_DRBG is not
 * reentrant, and TLS handshakes and crypto signing can draw from it on
 * different threads, so the RNG passed to mbedtls_ssl_conf_rng() and
 * wii_tls_random() both go through the same locked wrapper. */
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;

static int g_init = 0;
static mbedtls_entropy_context g_entropy;
static mbedtls_ctr_drbg_context g_ctr;
static mbedtls_x509_crt g_ca;     /* trusted root store */
static mbedtls_ssl_config g_conf; /* shared client config */

/* ── Provisioned entropy source ─────────────────────────────────────── */

#define WII_ENTROPY_SEED_SIZE 64
static unsigned char g_seed[WII_ENTROPY_SEED_SIZE];
static int g_seed_ready;
static int g_rotation_pending;

static wf_status wii_tls_global_init_locked(void);

/* mbedTLS f_rng for TLS handshakes. Takes g_lock so a handshake on one thread
 * cannot race a DPoP signature or another handshake drawing from the same
 * non-reentrant CTR_DRBG. */
static int wii_drbg_random_locked(void *p, unsigned char *out, size_t len) {
    (void)p;
    pthread_mutex_lock(&g_lock);
    int ret;
    if (g_rotation_pending) {
        ret = MBEDTLS_ERR_ENTROPY_SOURCE_FAILED;
    } else if (!g_init && wii_tls_global_init_locked() != WF_OK) {
        ret = MBEDTLS_ERR_ENTROPY_SOURCE_FAILED;
    } else {
        ret = mbedtls_ctr_drbg_random(&g_ctr, out, len);
    }
    pthread_mutex_unlock(&g_lock);
    return ret;
}

wf_status wf_wii_set_entropy_seed(const unsigned char *seed, size_t seed_len) {
    pthread_mutex_lock(&g_lock);
    wf_status status;
    if (!seed || seed_len != WII_ENTROPY_SEED_SIZE || g_init) {
        status = WF_ERR_INVALID_ARG;
    } else {
        memcpy(g_seed, seed, sizeof(g_seed));
        g_seed_ready = 1;
        status = WF_OK;
    }
    pthread_mutex_unlock(&g_lock);
    return status;
}

wf_status wf_wii_rotate_entropy_seed(unsigned char *out, size_t out_len) {
    pthread_mutex_lock(&g_lock);
    wf_status status;
    if (!out || out_len != WII_ENTROPY_SEED_SIZE || g_rotation_pending) {
        status = WF_ERR_INVALID_ARG;
    } else {
        status = wii_tls_global_init_locked();
        if (status == WF_OK &&
            mbedtls_ctr_drbg_random(&g_ctr, out, out_len) != 0) {
            status = WF_ERR_CRYPTO;
        }
        if (status == WF_OK) g_rotation_pending = 1;
    }
    pthread_mutex_unlock(&g_lock);
    return status;
}

wf_status wf_wii_commit_entropy_rotation(void) {
    pthread_mutex_lock(&g_lock);
    wf_status status;
    if (!g_init || !g_rotation_pending) {
        status = WF_ERR_INVALID_ARG;
    } else {
        g_rotation_pending = 0;
        status = WF_OK;
    }
    pthread_mutex_unlock(&g_lock);
    return status;
}

/* Called only from wii_tls_global_init_locked() with g_lock held. */
static int wii_entropy_poll(void *p, unsigned char *out, size_t len,
                            size_t *olen) {
    (void)p;
    if (!g_seed_ready || len < WII_ENTROPY_SEED_SIZE) {
        *olen = 0;
        return MBEDTLS_ERR_ENTROPY_SOURCE_FAILED;
    }
    memcpy(out, g_seed, WII_ENTROPY_SEED_SIZE);
    memset(g_seed, 0, sizeof(g_seed));
    g_seed_ready = 0;
    *olen = WII_ENTROPY_SEED_SIZE;
    return 0;
}

/* mbedTLS clock source (MBEDTLS_PLATFORM_TIME_ALT): seconds since epoch.
 * The Wii RTC is typically set; gettimeofday() reflects it. */
mbedtls_time_t mbedtls_platform_time(mbedtls_time_t *t) {
    struct timeval tv;
    mbedtls_time_t s = 0;
    if (gettimeofday(&tv, NULL) == 0) s = (mbedtls_time_t)tv.tv_sec;
    if (t) *t = s;
    return s;
}

/* ── lwIP BIO callbacks for mbedTLS ───────────────────────────────────── */

struct wii_tls_conn {
    int fd;
    mbedtls_ssl_context ssl;
};

static int wii_tls_net_send(void *ctx, const unsigned char *buf, size_t len) {
    wii_tls_conn *c = (wii_tls_conn *)ctx;
    int ret = (int)net_send(c->fd, (const void *)buf, (int)len, 0);
    if (ret >= 0) return ret;
    if (errno == EAGAIN || errno == EWOULDBLOCK)
        return MBEDTLS_ERR_SSL_WANT_WRITE;
    return MBEDTLS_ERR_NET_SEND_FAILED;
}

static int wii_tls_net_recv(void *ctx, unsigned char *buf, size_t len) {
    wii_tls_conn *c = (wii_tls_conn *)ctx;
    int ret = (int)net_recv(c->fd, (void *)buf, (int)len, 0);
    if (ret >= 0) return ret;
    if (errno == EAGAIN || errno == EWOULDBLOCK)
        return MBEDTLS_ERR_SSL_WANT_READ;
    return MBEDTLS_ERR_NET_RECV_FAILED;
}

/* ── BIO helpers ─────────────────────────────────────────────────────── */

/* Caller holds g_lock. */
static wf_status wii_tls_global_init_locked(void) {
    if (g_init) return WF_OK;
    if (!g_seed_ready) return WF_ERR_CRYPTO;

    mbedtls_entropy_init(&g_entropy);
    mbedtls_ctr_drbg_init(&g_ctr);
    mbedtls_x509_crt_init(&g_ca);
    mbedtls_ssl_config_init(&g_conf);

    /* Seed the DRBG from our Wii entropy source. */
    int rc = mbedtls_entropy_add_source(&g_entropy, wii_entropy_poll, NULL, 64,
                                        MBEDTLS_ENTROPY_SOURCE_STRONG);
    if (rc != 0) return WF_ERR_CRYPTO;

    static const unsigned char pers[] = "wolfram-wii-xrpc";
    rc = mbedtls_ctr_drbg_seed(&g_ctr, mbedtls_entropy_func, &g_entropy, pers,
                               sizeof(pers) - 1);
    if (rc != 0) return WF_ERR_CRYPTO;
    /* The seed above is consumed once, so the periodic reseed (every 10000
     * calls by default) would fail every later draw. */
    mbedtls_ctr_drbg_set_reseed_interval(&g_ctr, INT_MAX);

    /* Parse the bundled root CAs into the trust store. */
    rc = mbedtls_x509_crt_parse(&g_ca, (const unsigned char *)WII_TLS_CA_BUNDLE,
                                sizeof(WII_TLS_CA_BUNDLE));
    /* A positive return is the number of certificates mbedTLS could not
     * parse; successfully parsed roots remain in the chain and are usable.
     * Only a negative return means the trust store could not be constructed.
     * Passing the terminating NUL is required for PEM parsing. */
    if (rc < 0 || g_ca.raw.p == NULL) return WF_ERR_CRYPTO;

    /* Default verifying TLS 1.2 client profile. */
    rc = mbedtls_ssl_config_defaults(&g_conf, MBEDTLS_SSL_IS_CLIENT,
                                     MBEDTLS_SSL_TRANSPORT_STREAM,
                                     MBEDTLS_SSL_PRESET_DEFAULT);
    if (rc != 0) return WF_ERR_CRYPTO;

    mbedtls_ssl_conf_rng(&g_conf, wii_drbg_random_locked, NULL);
    mbedtls_ssl_conf_ca_chain(&g_conf, &g_ca, NULL);
    mbedtls_ssl_conf_authmode(&g_conf, MBEDTLS_SSL_VERIFY_REQUIRED);

    g_init = 1;
    return WF_OK;
}

wf_status wii_tls_global_init(void) {
    pthread_mutex_lock(&g_lock);
    wf_status status = wii_tls_global_init_locked();
    pthread_mutex_unlock(&g_lock);
    return status;
}

/* A handshake walks g_ca without g_lock (it cannot hold it: the RNG takes it),
 * and mbedtls_x509_crt_parse() links a certificate into its chain before
 * filling it in, then frees it if it cannot. So parse into a chain of our own
 * and only link it on the end once it is complete. That is one aligned pointer
 * store on the Wii's single core, and nothing linked is ever changed or freed,
 * so a handshake sees either the old store or the new one. */
wf_status wii_tls_add_ca_pem(const char *pem) {
    wf_status status = wii_tls_global_init();
    if (status != WF_OK) return status;
    if (!pem) return WF_ERR_INVALID_ARG;

    mbedtls_x509_crt *added = mbedtls_calloc(1, sizeof(*added));
    if (!added) return WF_ERR_ALLOC;
    mbedtls_x509_crt_init(added);
    int rc = mbedtls_x509_crt_parse(added, (const unsigned char *)pem,
                                    strlen(pem) + 1);
    status = (rc != 0) ? WF_ERR_PARSE : WF_OK;
    /* rc > 0 means only some certificates were bad; keep the rest. */
    if (rc < 0 || !added->raw.p) {
        mbedtls_x509_crt_free(added);
        mbedtls_free(added);
        return status;
    }

    pthread_mutex_lock(&g_lock);
    mbedtls_x509_crt *tail = &g_ca;
    while (tail->next) tail = tail->next;
    __atomic_store_n(&tail->next, added, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&g_lock);
    return status;
}

wii_tls_conn *wii_tls_connect(const char *host, uint16_t port) {
    if (!host) return NULL;

    pthread_mutex_lock(&g_lock);
    if (g_rotation_pending || wii_tls_global_init_locked() != WF_OK) {
        pthread_mutex_unlock(&g_lock);
        return NULL;
    }
    wii_tls_conn *c = (wii_tls_conn *)calloc(1, sizeof(*c));
    if (!c) {
        pthread_mutex_unlock(&g_lock);
        return NULL;
    }
    c->fd = -1;
    pthread_mutex_unlock(&g_lock);

    /* DNS resolution via lwIP. */
    struct hostent *he = net_gethostbyname(host);
    if (!he || he->h_addrtype != AF_INET || he->h_addr_list[0] == NULL) {
        free(c);
        return NULL;
    }

    c->fd = net_socket(AF_INET, SOCK_STREAM, 0);
    if (c->fd < 0) {
        free(c);
        return NULL;
    }

    /* IOS networking can otherwise block forever on a weak or lost WiFi
     * connection. These timeouts bound each socket operation; the TLS loops
     * below also cap consecutive WANT_READ/WANT_WRITE retries. */
    struct timeval timeout = {10, 0};
    (void)net_setsockopt(c->fd, SOL_SOCKET, SO_RCVTIMEO, &timeout,
                         sizeof(timeout));
    (void)net_setsockopt(c->fd, SOL_SOCKET, SO_SNDTIMEO, &timeout,
                         sizeof(timeout));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    memcpy(&addr.sin_addr, he->h_addr_list[0], (size_t)he->h_length);

    if (net_connect(c->fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        net_close(c->fd);
        free(c);
        return NULL;
    }

    mbedtls_ssl_init(&c->ssl);
    /* g_conf does not change after global init, and the handshake's draws take
     * the lock themselves, so the setup needs none. */
    if (mbedtls_ssl_setup(&c->ssl, &g_conf) != 0) {
        net_close(c->fd);
        mbedtls_ssl_free(&c->ssl);
        free(c);
        return NULL;
    }

    /* SNI + hostname for certificate verification. */
    if (mbedtls_ssl_set_hostname(&c->ssl, host) != 0) {
        net_close(c->fd);
        mbedtls_ssl_free(&c->ssl);
        free(c);
        return NULL;
    }

    mbedtls_ssl_set_bio(&c->ssl, c, wii_tls_net_send, wii_tls_net_recv, NULL);

    int retries = 0;
    int rc = mbedtls_ssl_handshake(&c->ssl);
    while (
        (rc == MBEDTLS_ERR_SSL_WANT_READ || rc == MBEDTLS_ERR_SSL_WANT_WRITE) &&
        retries++ < 2) {
        rc = mbedtls_ssl_handshake(&c->ssl);
    }
    if (rc != 0) {
        net_close(c->fd);
        mbedtls_ssl_free(&c->ssl);
        free(c);
        return NULL;
    }

    /* Enforce certificate chain trust. */
    if (mbedtls_ssl_get_verify_result(&c->ssl) != 0) {
        net_close(c->fd);
        mbedtls_ssl_free(&c->ssl);
        free(c);
        return NULL;
    }

    return c;
}

long wii_tls_send(wii_tls_conn *c, const void *buf, size_t len) {
    if (!c || c->fd < 0) return -WF_ERR_INVALID_ARG;
    size_t sent = 0;
    int retries = 0;
    const unsigned char *p = (const unsigned char *)buf;
    while (sent < len) {
        int n = mbedtls_ssl_write(&c->ssl, p + sent, len - sent);
        if ((n == MBEDTLS_ERR_SSL_WANT_READ ||
             n == MBEDTLS_ERR_SSL_WANT_WRITE) &&
            retries++ < 2)
            continue;
        if (n < 0) return -WF_ERR_NETWORK;
        retries = 0;
        sent += (size_t)n;
    }
    return (long)sent;
}

long wii_tls_recv(wii_tls_conn *c, void *buf, size_t cap) {
    if (!c || c->fd < 0) return -WF_ERR_INVALID_ARG;
    int retries = 0;
    int n;
    do {
        n = mbedtls_ssl_read(&c->ssl, (unsigned char *)buf, cap);
    } while (
        (n == MBEDTLS_ERR_SSL_WANT_READ || n == MBEDTLS_ERR_SSL_WANT_WRITE) &&
        retries++ < 2);
    if (n > 0) return n;
    if (n == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY) return 0; /* clean EOF */
    return -WF_ERR_NETWORK;
}

void wii_tls_close(wii_tls_conn *c) {
    if (!c) return;
    if (c->fd >= 0) {
        mbedtls_ssl_close_notify(&c->ssl);
        net_close(c->fd);
    }
    mbedtls_ssl_free(&c->ssl);
    free(c);
}

/* mbedTLS f_rng callback backed by the global DRBG (used by crypto signing).
 * The TLS handshake config uses the same locked wrapper. */
int wii_tls_random(void *p, unsigned char *out, size_t len) {
    return wii_drbg_random_locked(p, out, len);
}

int wii_tls_pending(wii_tls_conn *c) {
    if (!c || c->fd < 0) return -1;
    /* mbedTLS may already hold decoded application bytes from a previous TLS
     * record that the caller only partially consumed; those never touch the
     * socket again, so a select() below would wrongly report "not ready". */
    if (mbedtls_ssl_get_bytes_avail(&c->ssl) > 0) return 1;

    fd_set rfds;
    struct timeval tv = {0, 0}; /* zero-timeout poll, never blocks */
    FD_ZERO(&rfds);
    FD_SET(c->fd, &rfds);
    int rc = net_select(c->fd + 1, &rfds, NULL, NULL, &tv);
    if (rc < 0) return -1;
    return (rc > 0 && FD_ISSET(c->fd, &rfds)) ? 1 : 0;
}
