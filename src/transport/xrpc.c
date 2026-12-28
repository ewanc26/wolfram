/**
 * xrpc.c — libcurl-backed implementation of the XRPC transport.
 *
 * This is the one module in the initial scaffold that actually does
 * something end to end: it can hit a real PDS and get bytes back.
 * Everything else (identity, crypto, repo) builds on top of this.
 */

#include "lookup.h"
#include "stream.h"
#include "wolfram/xrpc.h"
#include "authorizer.h"
#include "accept_labelers.h"
#include "proxy_id.h"

#include <cJSON.h>
#include <curl/curl.h>
#include <time.h>
#include "tls_floor.h"
#include <ctype.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "wolfram/log.h"
#include "percent.h"

#if !defined(WOLFRAM_CURL_MBEDTLS) && defined(WOLFRAM_WIIU)
#define WOLFRAM_CURL_MBEDTLS 1
#endif

/*
 * The application TLS RNG hook (wf_xrpc_client_set_tls_rng) reaches into
 * libcurl's mbedTLS backend, so it is only compiled where mbedTLS headers are
 * guaranteed to be present and libcurl is actually built against them. The Wii
 * U is the platform that needs it; another target can opt in by defining
 * WOLFRAM_CURL_MBEDTLS.
 */
#if !defined(WOLFRAM_CURL_MBEDTLS) && defined(WOLFRAM_WIIU)
#define WOLFRAM_CURL_MBEDTLS 1
#endif

#if defined(WOLFRAM_CURL_MBEDTLS)
#include <mbedtls/ssl.h>
#endif

struct wf_xrpc_client {
    char *base_url;     /* e.g. "https://eurosky.social", no trailing slash */
    char *auth_header;  /* "Authorization: Bearer <jwt>", or NULL */
    char *proxy_header; /* "atproto-proxy: <did>#<service>", or NULL */
    char *labelers_header; /* "atproto-accept-labelers: ...", or NULL */
    char *ca_bundle; /* path to custom CA bundle, or NULL for system default */
    wf_xrpc_handler_fn handler; /* NULL in production; test seam */
    void *handler_userdata;
    wf_xrpc_refresh_fn refresh_cb; /* NULL unless auto-refresh is enabled */
    void *refresh_userdata;
    wf_xrpc_authorizer_fn authorizer; /* NULL unless signed in with OAuth */
    void *authorizer_userdata;
    int refreshing;        /* re-entrancy guard while a refresh is in flight */
    wf_tls_rng_fn tls_rng; /* NULL unless the application supplied one */
    void *tls_rng_userdata;
    char *last_error; /* XRPC error message from the last non-2xx response */
    long last_http_status;
    size_t max_response_bytes; /* 0 = WF_XRPC_DEFAULT_MAX_RESPONSE_BYTES */
    char *user_agent;          /* NULL = "wolfram/<version>" */
    int https_only;        /* nonzero: refuse non-https URLs and redirects */
    long max_redirects;    /* < 0 = WF_XRPC_DEFAULT_MAX_REDIRECTS */
    long total_timeout_ms; /* 0 = no overall deadline */
    int capture_headers;   /* nonzero: keep response headers */
    wf_rate_limit last_rate_limit;   /* latest RateLimit-* budget seen */
    pthread_mutex_t mutex;           /* guards all mutable fields above */
    struct wf_xrpc_pending *pending; /* linked list of in-flight async ops */
};

/* A point-in-time snapshot of the client's transport config. Workers
 * operate on a snapshot so that wf_xrpc_client_set_auth (or other setters)
 * called from another thread cannot tear down strings mid-request. The
 * snapshot strings are heap-owned copies; free with wf_config_free. */
struct wf_client_config {
    char *base_url;
    char *auth_header;
    char *proxy_header;
    char *labelers_header;
    char *ca_bundle;
    wf_xrpc_handler_fn handler;
    void *handler_userdata;
    wf_tls_rng_fn tls_rng;
    void *tls_rng_userdata;
    size_t max_response_bytes; /* 0 = WF_XRPC_DEFAULT_MAX_RESPONSE_BYTES */
    char *user_agent;
    int https_only;
    long max_redirects;
    long total_timeout_ms;
    int capture_headers;
    wf_xrpc_authorizer_fn authorizer;
    void *authorizer_userdata;
    wf_xrpc_client *owner;      /* borrowed; NULL in a synthetic config */
    const wf_stream_sink *sink; /* NULL unless the body is streamed */
};

/* Redirect cap for wf_http_get_public (CDN image URLs rarely hop at all). */
#define WF_PUBLIC_MAX_REDIRECTS 3L

static void wf_config_free(struct wf_client_config *cfg);
static struct wf_client_config *wf_client_snapshot(wf_xrpc_client *client);

/* ── One-time libcurl initialization ────────────────────────────────── */

static pthread_once_t curl_once = PTHREAD_ONCE_INIT;

static void wf_curl_global_init(void) {
    curl_global_init(CURL_GLOBAL_DEFAULT);
}

static void wf_curl_ensure_init(void) {
    pthread_once(&curl_once, wf_curl_global_init);
}

/* ── Config snapshot ────────────────────────────────────────────────── */

static void wf_config_free(struct wf_client_config *cfg) {
    if (!cfg) return;
    free(cfg->base_url);
    free(cfg->auth_header);
    free(cfg->proxy_header);
    free(cfg->labelers_header);
    free(cfg->ca_bundle);
    free(cfg->user_agent);
    free(cfg);
}

/* Take a point-in-time snapshot of the client's transport config. The
 * caller owns the result and must free it with wf_config_free. Returns NULL
 * on allocation failure. Safe to call from any thread. */
static struct wf_client_config *wf_client_snapshot(wf_xrpc_client *client) {
    if (!client) return NULL;
    struct wf_client_config *cfg =
        (struct wf_client_config *)calloc(1, sizeof(*cfg));
    if (!cfg) return NULL;
    pthread_mutex_lock(&client->mutex);
    cfg->base_url = client->base_url ? strdup(client->base_url) : NULL;
    cfg->auth_header = client->auth_header ? strdup(client->auth_header) : NULL;
    cfg->proxy_header =
        client->proxy_header ? strdup(client->proxy_header) : NULL;
    cfg->labelers_header =
        client->labelers_header ? strdup(client->labelers_header) : NULL;
    cfg->ca_bundle = client->ca_bundle ? strdup(client->ca_bundle) : NULL;
    cfg->handler = client->handler;
    cfg->handler_userdata = client->handler_userdata;
    cfg->tls_rng = client->tls_rng;
    cfg->tls_rng_userdata = client->tls_rng_userdata;
    cfg->capture_headers = client->capture_headers;
    cfg->max_response_bytes = client->max_response_bytes;
    cfg->user_agent = client->user_agent ? strdup(client->user_agent) : NULL;
    cfg->https_only = client->https_only;
    cfg->max_redirects = client->max_redirects;
    cfg->total_timeout_ms = client->total_timeout_ms;
    cfg->owner = client;
    cfg->authorizer = client->authorizer;
    cfg->authorizer_userdata = client->authorizer_userdata;
    int copy_failed = (!cfg->base_url && client->base_url) ||
                      (!cfg->auth_header && client->auth_header) ||
                      (!cfg->proxy_header && client->proxy_header) ||
                      (!cfg->labelers_header && client->labelers_header) ||
                      (!cfg->ca_bundle && client->ca_bundle) ||
                      (!cfg->user_agent && client->user_agent);
    pthread_mutex_unlock(&client->mutex);
    if (copy_failed) {
        wf_config_free(cfg);
        return NULL;
    }
    return cfg;
}

/* Store the budget from one completed attempt, or clear it when the attempt
 * had no response. Called without the client lock held. */
static void wf_xrpc_store_rate_limit(wf_xrpc_client *client,
                                     const wf_rate_limit *budget) {
    if (!client) return;
    pthread_mutex_lock(&client->mutex);
    if (budget)
        client->last_rate_limit = *budget;
    else
        memset(&client->last_rate_limit, 0, sizeof(client->last_rate_limit));
    pthread_mutex_unlock(&client->mutex);
}

/* ── Async pending handle ───────────────────────────────────────────── */

struct wf_xrpc_pending {
    wf_xrpc_client *client; /* borrowed for unlink on free; NULL if gone */
    struct wf_client_config *config; /* snapshot, owned */
    char *nsid;                      /* strdup'd, owned */
    char *query_string;              /* strdup'd for query, owned */
    char *body;                      /* malloc'd copy for procedure, owned */
    size_t body_len;
    char *content_type; /* strdup'd, owned */
    int is_post;
    wf_response result; /* response (valid after completion) */
    char *error_msg;    /* reserved */
    wf_status status;   /* final status */
    pthread_t thread;   /* worker thread (if started) */
    bool started;
    bool done;
    bool cancelled;
    pthread_mutex_t mutex;
    pthread_cond_t cond;
    struct wf_xrpc_pending *next; /* owned by client->pending list */
};

/* ── Application TLS RNG ─────────────────────────────────────────────── */

int wf_xrpc_tls_rng_supported(void) {
#if defined(WOLFRAM_CURL_MBEDTLS)
    const curl_version_info_data *info = curl_version_info(CURLVERSION_NOW);
    if (!info || !info->ssl_version) return 0;
    return strncmp(info->ssl_version, "mbedTLS", 7) == 0;
#else
    return 0;
#endif
}

#if defined(WOLFRAM_CURL_MBEDTLS)
/*
 * curl invokes this from mbed_connect_step1 after its own
 * mbedtls_ssl_conf_rng() call and before mbedtls_ssl_setup(), so installing
 * ours here replaces curl's DRBG for the whole handshake.
 */
static CURLcode wf_tls_ctx_cb_cfg(CURL *curl, void *ssl_ctx, void *userdata) {
    struct wf_client_config *cfg = (struct wf_client_config *)userdata;
    (void)curl;

    if (!cfg || !cfg->tls_rng || !ssl_ctx) return CURLE_OK;

    mbedtls_ssl_conf_rng((mbedtls_ssl_config *)ssl_ctx, cfg->tls_rng,
                         cfg->tls_rng_userdata);
    return CURLE_OK;
}
#endif

wf_status wf_xrpc_client_set_tls_rng(wf_xrpc_client *client, wf_tls_rng_fn fn,
                                     void *userdata) {
    if (!client) return WF_ERR_INVALID_ARG;

    pthread_mutex_lock(&client->mutex);
    /* Clearing is always allowed: it restores libcurl's own RNG, which every
     * build can do. */
    if (!fn) {
        client->tls_rng = NULL;
        client->tls_rng_userdata = NULL;
        pthread_mutex_unlock(&client->mutex);
        return WF_OK;
    }

    if (!wf_xrpc_tls_rng_supported()) {
        pthread_mutex_unlock(&client->mutex);
        WF_LOG_WARN("xrpc", "application TLS RNG requested but unsupported in "
                            "this build; leaving libcurl's own RNG in place");
        return WF_ERR_UNSUPPORTED;
    }

    client->tls_rng = fn;
    client->tls_rng_userdata = userdata;
    pthread_mutex_unlock(&client->mutex);
    return WF_OK;
}

/* True when the caller sends its own Authorization header. The client's is
 * then left off: a request must carry one, and a DPoP proof or a space
 * credential signature is made over the caller's. */
static bool wf_has_authorization(const wf_http_header *headers, size_t count) {
    for (size_t i = 0; headers && i < count; i++) {
        if (headers[i].name &&
            strcasecmp(headers[i].name, "Authorization") == 0) {
            return true;
        }
    }
    return false;
}

/* curl write callback: append incoming bytes to a growable buffer. */
struct wf_buffer {
    char *data;
    size_t len;
    size_t cap;
    size_t max; /* response body cap; 0 = WF_XRPC_DEFAULT_MAX_RESPONSE_BYTES */
    int exceeded;
};

struct wf_header_capture {
    char *dpop_nonce;
    char *set_cookie;
    char *location;
    char *content_range;
    char *transfer_encoding;
    wf_rate_limit rate_limit;
    int keep_all;        /* the client asked for every header */
    int in_headers;      /* between a status line and its blank line */
    int dropped;         /* a header could not be kept, so none are */
    wf_response headers; /* only header_block is used */
    unsigned long server_date;
    int cached;
};

/*
 * Copy the header value following `name:` (case-insensitive, whitespace and
 * CRLF trimmed) into `*slot`, replacing whatever was there. Shared by every
 * single-header capture below — Set-Cookie included — rather than
 * duplicating the trim logic per header, which is how DPoP-Nonce's own
 * version of this drifted from a copy the last time one was added.
 */
static void wf_capture_header(const char *ptr, size_t len, const char *name,
                              size_t name_len, char **slot) {
    size_t i, start, end;
    if (len < name_len) return;
    for (i = 0; i < name_len; i++) {
        if (tolower((unsigned char)ptr[i]) != tolower((unsigned char)name[i]))
            return;
    }
    start = name_len;
    while (start < len && (ptr[start] == ' ' || ptr[start] == '\t')) start++;
    end = len;
    while (end > start && (ptr[end - 1] == '\r' || ptr[end - 1] == '\n' ||
                           ptr[end - 1] == ' ' || ptr[end - 1] == '\t'))
        end--;
    char *value = malloc(end - start + 1);
    if (!value) return;
    memcpy(value, ptr + start, end - start);
    value[end - start] = '\0';
    free(*slot);
    *slot = value;
}

/* Parse a RateLimit-* header from curl's raw line. Names are short and values
 * are tiny; anything that does not fit the bound is ignored as malformed
 * rather than truncated. */
static void wf_capture_rate_limit_header(const char *ptr, size_t len,
                                         wf_rate_limit *out) {
    size_t i;
    size_t name_end;
    size_t start;
    size_t end;
    char name[32];
    char value[1024];

    if (ptr == NULL || out == NULL) return;
    for (i = 0; i < len && ptr[i] != ':'; i++) {
    }
    if (i == 0 || i == len || i >= sizeof(name)) return;
    name_end = i;
    for (i = 0; i < name_end; i++) name[i] = ptr[i];
    name[name_end] = '\0';

    start = name_end + 1;
    while (start < len && (ptr[start] == ' ' || ptr[start] == '\t')) start++;
    end = len;
    while (end > start && (ptr[end - 1] == '\r' || ptr[end - 1] == '\n' ||
                           ptr[end - 1] == ' ' || ptr[end - 1] == '\t'))
        end--;
    if (end - start >= sizeof(value)) return;
    memcpy(value, ptr + start, end - start);
    value[end - start] = '\0';
    (void)wf_rate_limit_parse_header(out, name, value);
}

/* Keep one raw header line. If any line cannot be kept the whole set is
 * dropped: a partial set could hide a repeated field. */
static void wf_capture_any_header(const char *ptr, size_t len,
                                  struct wf_header_capture *capture) {
    const char *colon;
    char *line;

    while (len > 0 && (ptr[len - 1] == '\r' || ptr[len - 1] == '\n')) len--;
    if (len == 0) {
        capture->in_headers = 0; /* anything later is a trailer */
        return;
    }
    if (capture->dropped) return;
    line = malloc(len + 1);
    if (line) {
        memcpy(line, ptr, len);
        line[len] = '\0';
    }
    colon = line && !memchr(ptr, '\0', len) ? strchr(line, ':') : NULL;
    if (colon) {
        line[colon - line] = '\0';
        if (wf_response_add_header(&capture->headers, line, colon + 1) ==
            WF_OK) {
            free(line);
            return;
        }
    }
    free(line);
    capture->dropped = 1;
    free(capture->headers.header_block);
    capture->headers.header_block = NULL;
}

/* The server's clock, which the OAuth client uses to correct its own. */
static void wf_capture_date(const char *ptr, size_t len, unsigned long *out) {
    static const char name[] = "date:";
    char value[64];
    size_t start = sizeof(name) - 1, end = len, i;
    time_t parsed;
    if (len < start) return;
    for (i = 0; i < start; i++) {
        if (tolower((unsigned char)ptr[i]) != name[i]) return;
    }
    while (start < end && (ptr[start] == ' ' || ptr[start] == '\t')) start++;
    while (end > start && (ptr[end - 1] == '\r' || ptr[end - 1] == '\n')) end--;
    if (end - start >= sizeof(value)) return;
    memcpy(value, ptr + start, end - start);
    value[end - start] = '\0';
    parsed = curl_getdate(value, NULL);
    if (parsed > 0) *out = (unsigned long)parsed;
}

static size_t wf_curl_header_cb(char *ptr, size_t size, size_t nmemb,
                                void *userdata) {
    struct wf_header_capture *capture = userdata;
    size_t len = size * nmemb;
    /* A redirect adds another response; its headers must not survive into the
     * final response's budget. */
    if (len >= 5 && memcmp(ptr, "HTTP/", 5) == 0) {
        memset(&capture->rate_limit, 0, sizeof(capture->rate_limit));
        free(capture->headers.header_block);
        capture->headers.header_block = NULL;
        capture->dropped = 0;
        capture->in_headers = 1;
        capture->server_date = 0;
        capture->cached = 0;
        free(capture->content_range);
        capture->content_range = NULL;
        free(capture->transfer_encoding);
        capture->transfer_encoding = NULL;
    } else if (capture->keep_all && capture->in_headers) {
        wf_capture_any_header(ptr, len, capture);
    }
    wf_capture_date(ptr, len, &capture->server_date);
    /* A response served from a cache carries an old Date. */
    if (len >= 4 && (ptr[0] | 32) == 'a' && (ptr[1] | 32) == 'g' &&
        (ptr[2] | 32) == 'e' && ptr[3] == ':')
        capture->cached = 1;
    wf_capture_header(ptr, len, "DPoP-Nonce:", sizeof("DPoP-Nonce:") - 1,
                      &capture->dpop_nonce);
    wf_capture_header(ptr, len, "Set-Cookie:", sizeof("Set-Cookie:") - 1,
                      &capture->set_cookie);
    wf_capture_header(ptr, len, "Location:", sizeof("Location:") - 1,
                      &capture->location);
    wf_capture_header(ptr, len, "Content-Range:", sizeof("Content-Range:") - 1,
                      &capture->content_range);
    wf_capture_header(ptr, len,
                      "Transfer-Encoding:", sizeof("Transfer-Encoding:") - 1,
                      &capture->transfer_encoding);
    wf_capture_rate_limit_header(ptr, len, &capture->rate_limit);
    return len;
}

static size_t wf_curl_write_cb(char *ptr, size_t size, size_t nmemb,
                               void *userdata) {
    struct wf_buffer *buf = (struct wf_buffer *)userdata;
    size_t chunk = size * nmemb;
    size_t max = buf->max ? buf->max : WF_XRPC_DEFAULT_MAX_RESPONSE_BYTES;

    /* A remote peer controls how long the body runs; stop buffering once it
     * passes the cap instead of growing until memory is exhausted. Returning
     * a short count makes curl abort the transfer. */
    if (size != 0 && nmemb > SIZE_MAX / size) {
        buf->exceeded = 1;
        return 0;
    }
    if (chunk > max || buf->len > max - chunk) {
        buf->exceeded = 1;
        return 0;
    }

    if (buf->len + chunk + 1 > buf->cap) {
        size_t new_cap = buf->cap == 0 ? 4096 : buf->cap * 2;
        while (new_cap < buf->len + chunk + 1) {
            new_cap *= 2;
        }
        char *grown = realloc(buf->data, new_cap);
        if (!grown) {
            return 0; /* signals error to curl */
        }
        buf->data = grown;
        buf->cap = new_cap;
    }

    memcpy(buf->data + buf->len, ptr, chunk);
    buf->len += chunk;
    buf->data[buf->len] = '\0';
    return chunk;
}

/* Strip a trailing slash, if any, so we can join paths predictably. */
static char *wf_normalise_base(const char *base_url) {
    size_t len = strlen(base_url);
    while (len > 0 && base_url[len - 1] == '/') {
        len--;
    }
    char *out = malloc(len + 1);
    if (!out) return NULL;
    memcpy(out, base_url, len);
    out[len] = '\0';
    return out;
}

wf_xrpc_client *wf_xrpc_client_new(const char *service_base_url) {
    if (!service_base_url || service_base_url[0] == '\0') {
        return NULL;
    }

    wf_xrpc_client *client = calloc(1, sizeof(*client));
    if (!client) return NULL;

    client->base_url = wf_normalise_base(service_base_url);
    if (!client->base_url) {
        free(client);
        return NULL;
    }

    client->auth_header = NULL;
    client->max_redirects = WF_XRPC_DEFAULT_MAX_REDIRECTS;
    if (pthread_mutex_init(&client->mutex, NULL) != 0) {
        free(client->base_url);
        free(client);
        return NULL;
    }
    client->pending = NULL;
    wf_curl_ensure_init();
    return client;
}

void wf_xrpc_client_free(wf_xrpc_client *client) {
    if (!client) return;
    /* Detach all outstanding pending handles so their free() won't dereference
     * a freed client when unlinking from the list. The worker threads use only
     * their config snapshot and never touch the client, so they keep running
     * safely; the caller still must call wf_xrpc_pending_free on each handle.
     */
    pthread_mutex_lock(&client->mutex);
    for (struct wf_xrpc_pending *p = client->pending; p; p = p->next) {
        p->client = NULL;
    }
    pthread_mutex_unlock(&client->mutex);
    pthread_mutex_destroy(&client->mutex);
    free(client->base_url);
    free(client->auth_header);
    free(client->proxy_header);
    free(client->labelers_header);
    free(client->ca_bundle);
    free(client->user_agent);
    free(client->last_error);
    free(client);
}

const char *wf_xrpc_last_error(const wf_xrpc_client *client) {
    if (!client) return NULL;
    pthread_mutex_lock(&((wf_xrpc_client *)client)->mutex);
    const char *err = client->last_error;
    const char *copy = err ? strdup(err) : NULL;
    pthread_mutex_unlock(&((wf_xrpc_client *)client)->mutex);
    /* Return a transient copy: the caller may not hold a client lock, and
     * last_error can be overwritten by the next request. The caller must
     * free the returned string — but to stay compatible with existing callers
     * that treat the return as borrowed, return the live pointer under lock.
     * Callers that need a stable copy should call this before any other
     * request on the same client. */
    free((void *)copy);
    return err;
}

long wf_xrpc_last_http_status(const wf_xrpc_client *client) {
    long status;
    if (!client) return 0;
    pthread_mutex_lock(&((wf_xrpc_client *)client)->mutex);
    status = client->last_http_status;
    pthread_mutex_unlock(&((wf_xrpc_client *)client)->mutex);
    return status;
}

wf_rate_limit wf_xrpc_client_get_rate_limit(const wf_xrpc_client *client) {
    wf_rate_limit copy = {0};
    wf_xrpc_client *mutable_client;

    if (!client) return copy;
    mutable_client = (wf_xrpc_client *)client;
    pthread_mutex_lock(&mutable_client->mutex);
    copy = client->last_rate_limit;
    pthread_mutex_unlock(&mutable_client->mutex);
    return copy;
}

wf_status wf_xrpc_client_set_capture_headers(wf_xrpc_client *client,
                                             int capture) {
    if (!client) return WF_ERR_INVALID_ARG;
    pthread_mutex_lock(&client->mutex);
    client->capture_headers = capture != 0;
    pthread_mutex_unlock(&client->mutex);
    return WF_OK;
}

void wf_xrpc_set_handler(wf_xrpc_client *client, wf_xrpc_handler_fn fn,
                         void *userdata) {
    if (!client) return;
    pthread_mutex_lock(&client->mutex);
    client->handler = fn;
    client->handler_userdata = userdata;
    pthread_mutex_unlock(&client->mutex);
}

void wf_xrpc_client_set_auth(wf_xrpc_client *client, const char *access_jwt) {
    if (!client) return;

    pthread_mutex_lock(&client->mutex);
    free(client->auth_header);
    client->auth_header = NULL;

    if (!access_jwt) {
        pthread_mutex_unlock(&client->mutex);
        return;
    }

    size_t needed = strlen("Authorization: Bearer ") + strlen(access_jwt) + 1;
    client->auth_header = malloc(needed);
    if (client->auth_header) {
        snprintf(client->auth_header, needed, "Authorization: Bearer %s",
                 access_jwt);
    }
    pthread_mutex_unlock(&client->mutex);
}

wf_status wf_xrpc_client_set_proxy(wf_xrpc_client *client,
                                   const char *proxy_did) {
    if (!client) return WF_ERR_INVALID_ARG;

    if (!proxy_did) {
        pthread_mutex_lock(&client->mutex);
        free(client->proxy_header);
        client->proxy_header = NULL;
        pthread_mutex_unlock(&client->mutex);
        return WF_OK;
    }
    if (!wf_proxy_id_valid(proxy_did)) return WF_ERR_INVALID_ARG;

    size_t needed = strlen("atproto-proxy: ") + strlen(proxy_did) + 1;
    char *header = malloc(needed);
    if (!header) return WF_ERR_ALLOC;
    snprintf(header, needed, "atproto-proxy: %s", proxy_did);
    pthread_mutex_lock(&client->mutex);
    free(client->proxy_header);
    client->proxy_header = header;
    pthread_mutex_unlock(&client->mutex);
    return WF_OK;
}

const char *wf_xrpc_client_get_proxy(const wf_xrpc_client *client) {
    static const char prefix[] = "atproto-proxy: ";

    if (!client || !client->proxy_header) return NULL;
    return client->proxy_header + sizeof prefix - 1;
}

wf_status wf_xrpc_client_set_accept_labelers(wf_xrpc_client *client,
                                             const char *labelers) {
    if (!client) return WF_ERR_INVALID_ARG;
    char *header = NULL;
    if (labelers && labelers[0]) {
        if (!wf_accept_labelers_valid(labelers)) return WF_ERR_INVALID_ARG;
        size_t needed =
            strlen("atproto-accept-labelers: ") + strlen(labelers) + 1;
        header = malloc(needed);
        if (!header) return WF_ERR_ALLOC;
        snprintf(header, needed, "atproto-accept-labelers: %s", labelers);
    }
    pthread_mutex_lock(&client->mutex);
    free(client->labelers_header);
    client->labelers_header = header;
    pthread_mutex_unlock(&client->mutex);
    return WF_OK;
}

const char *wf_xrpc_client_get_accept_labelers(const wf_xrpc_client *client) {
    static const char prefix[] = "atproto-accept-labelers: ";

    if (!client || !client->labelers_header) return NULL;
    return client->labelers_header + sizeof prefix - 1;
}

void wf_xrpc_client_set_max_response_bytes(wf_xrpc_client *client,
                                           size_t max_bytes) {
    if (!client) return;
    pthread_mutex_lock(&client->mutex);
    client->max_response_bytes = max_bytes;
    pthread_mutex_unlock(&client->mutex);
}

wf_status wf_xrpc_client_set_user_agent(wf_xrpc_client *client,
                                        const char *user_agent) {
    if (!client) return WF_ERR_INVALID_ARG;
    char *copy = NULL;
    if (user_agent && user_agent[0]) {
        copy = strdup(user_agent);
        if (!copy) return WF_ERR_ALLOC;
    }
    pthread_mutex_lock(&client->mutex);
    free(client->user_agent);
    client->user_agent = copy;
    pthread_mutex_unlock(&client->mutex);
    return WF_OK;
}

void wf_xrpc_client_set_https_only(wf_xrpc_client *client, int https_only) {
    if (!client) return;
    pthread_mutex_lock(&client->mutex);
    client->https_only = https_only ? 1 : 0;
    pthread_mutex_unlock(&client->mutex);
}

void wf_xrpc_client_set_max_redirects(wf_xrpc_client *client,
                                      long max_redirects) {
    if (!client) return;
    pthread_mutex_lock(&client->mutex);
    client->max_redirects =
        max_redirects < 0 ? WF_XRPC_DEFAULT_MAX_REDIRECTS : max_redirects;
    pthread_mutex_unlock(&client->mutex);
}

void wf_xrpc_client_set_total_timeout_ms(wf_xrpc_client *client,
                                         long timeout_ms) {
    if (!client) return;
    pthread_mutex_lock(&client->mutex);
    client->total_timeout_ms = timeout_ms < 0 ? 0 : timeout_ms;
    pthread_mutex_unlock(&client->mutex);
}

void wf_xrpc_client_set_ca_bundle(wf_xrpc_client *client, const char *path) {
    if (!client) return;

    pthread_mutex_lock(&client->mutex);
    free(client->ca_bundle);
    client->ca_bundle = NULL;

    if (!path) {
        pthread_mutex_unlock(&client->mutex);
        return;
    }

    client->ca_bundle = strdup(path);
    pthread_mutex_unlock(&client->mutex);
}

wf_status wf_xrpc_client_set_base_url(wf_xrpc_client *client,
                                      const char *service_base_url) {
    if (!client || !service_base_url || service_base_url[0] == '\0') {
        return WF_ERR_INVALID_ARG;
    }

    char *normalised = wf_normalise_base(service_base_url);
    if (!normalised) return WF_ERR_ALLOC;

    pthread_mutex_lock(&client->mutex);
    free(client->base_url);
    client->base_url = normalised;
    pthread_mutex_unlock(&client->mutex);
    return WF_OK;
}

void wf_xrpc_client_set_refresh_handler(wf_xrpc_client *client,
                                        wf_xrpc_refresh_fn fn, void *userdata) {
    if (!client) return;
    pthread_mutex_lock(&client->mutex);
    client->refresh_cb = fn;
    client->refresh_userdata = userdata;
    pthread_mutex_unlock(&client->mutex);
}

/* Convert a curl header list into an array of wf_http_header (owned copies). */
static wf_http_header *wf_slist_to_headers(struct curl_slist *list,
                                           size_t *count) {
    size_t n = 0;
    for (struct curl_slist *p = list; p; p = p->next) n++;
    *count = n;
    if (n == 0) return NULL;
    wf_http_header *arr = calloc(n, sizeof(*arr));
    if (!arr) {
        *count = 0;
        return NULL;
    }
    size_t i = 0;
    for (struct curl_slist *p = list; p && i < n; p = p->next, i++) {
        const char *data = p->data;
        const char *colon = strchr(data, ':');
        if (!colon) {
            arr[i].name = (const char *)strdup(data);
            arr[i].value = (const char *)strdup("");
            continue;
        }
        size_t nl = (size_t)(colon - data);
        char *name = malloc(nl + 1);
        if (name) {
            memcpy(name, data, nl);
            name[nl] = '\0';
        }
        arr[i].name = (const char *)name;
        const char *v = colon + 1;
        while (*v == ' ' || *v == '\t') v++;
        arr[i].value = (const char *)strdup(v);
    }
    return arr;
}

static void wf_http_headers_free(wf_http_header *arr, size_t count) {
    if (!arr) return;
    for (size_t i = 0; i < count; i++) {
        free((void *)arr[i].name);
        free((void *)arr[i].value);
    }
    free(arr);
}

/* Record the XRPC error envelope of a non-2xx response into `*slot`,
 * replacing whatever was there. Prefers `message`, falls back to the `error`
 * code, and clears the slot when the body has no envelope. */
static void wf_xrpc_set_error_str(char **slot, const wf_response *out) {
    if (!slot || !out) return;
    char *err = NULL, *msg = NULL;
    if (wf_xrpc_error(out, &err, &msg) != WF_OK) {
        free(*slot);
        *slot = NULL;
        return;
    }
    const char *chosen = (msg && *msg) ? msg : err;
    if (chosen && chosen[0]) {
        char *copy = strdup(chosen);
        if (copy) {
            free(*slot);
            *slot = copy;
        }
    }
    free(err);
    free(msg);
}

/*
 * Single transport primitive shared by every request path. Takes a config
 * snapshot so it can run without holding the client's mutex — the snapshot is
 * valid for the lifetime of the call. Does not touch client state; callers
 * are responsible for updating `last_error` under the client mutex if needed.
 */
static int wf_url_is_https(const char *url) {
    return url && strncasecmp(url, "https://", 8) == 0;
}

/* libcurl results that mean the secure channel could not be set up, as
 * opposed to the peer being unreachable or the transfer failing afterwards. */
static int wf_xrpc_curl_is_tls_error(CURLcode rc) {
    switch (rc) {
        case CURLE_SSL_CONNECT_ERROR:
        case CURLE_SSL_ENGINE_NOTFOUND:
        case CURLE_SSL_ENGINE_SETFAILED:
        case CURLE_SSL_CERTPROBLEM:
        case CURLE_SSL_CIPHER:
        case CURLE_PEER_FAILED_VERIFICATION:
        case CURLE_SSL_CACERT_BADFILE:
        case CURLE_SSL_CRL_BADFILE:
        case CURLE_SSL_ISSUER_ERROR:
            return 1;
        default:
            return 0;
    }
}

/* Most of an error body a streamed request keeps. */
#define WF_STREAM_ERROR_BYTES ((size_t)64 * 1024)

/* One streamed response: 2xx bytes go to the sink, others to `error`. */
struct wf_stream_state {
    const wf_stream_sink *sink;
    CURL *curl;
    const struct wf_header_capture *capture;
    struct wf_buffer *error;
    wf_status status; /* the sink's verdict */
    int started;
};

/* Whether a Transfer-Encoding value names chunked; codings ignore case. */
static int wf_is_chunked(const char *coding) {
    static const char name[] = "chunked";
    for (; coding && *coding; coding++) {
        size_t i = 0;
        while (name[i] && tolower((unsigned char)coding[i]) == name[i]) i++;
        if (!name[i]) return 1;
    }
    return 0;
}

static wf_status wf_stream_begin(struct wf_stream_state *st, long code) {
    long long length = -1;
    int until_close = 0;
#if LIBCURL_VERSION_NUM >= 0x073700 /* 7.55.0 */
    curl_off_t announced = -1;
    if (curl_easy_getinfo(st->curl, CURLINFO_CONTENT_LENGTH_DOWNLOAD_T,
                          &announced) == CURLE_OK)
        length = (long long)announced;
    /* HTTP/2 and later frame every body; chunked is HTTP/1.1's own. */
    long version = 0;
    if (length < 0 &&
        curl_easy_getinfo(st->curl, CURLINFO_HTTP_VERSION, &version) ==
            CURLE_OK &&
        (version == CURL_HTTP_VERSION_1_0 || version == CURL_HTTP_VERSION_1_1))
        until_close = !wf_is_chunked(st->capture->transfer_encoding);
#endif
    st->started = 1;
    return st->sink->begin(st->sink->ctx, code, st->capture->content_range,
                           length, until_close);
}

static size_t wf_curl_stream_cb(char *ptr, size_t size, size_t nmemb,
                                void *userdata) {
    struct wf_stream_state *st = userdata;
    size_t chunk = size * nmemb;
    long code = 0;
    curl_easy_getinfo(st->curl, CURLINFO_RESPONSE_CODE, &code);
    if (code < 200 || code >= 300)
        return wf_curl_write_cb(ptr, size, nmemb, st->error);
    if (!st->started) st->status = wf_stream_begin(st, code);
    if (st->status == WF_OK)
        st->status =
            st->sink->write(st->sink->ctx, (const unsigned char *)ptr, chunk);
    return st->status == WF_OK ? chunk : 0;
}

static wf_status wf_xrpc_perform_cfg(const struct wf_client_config *cfg,
                                     const char *method, const char *url,
                                     const char *content_type, const void *body,
                                     size_t body_len,
                                     struct curl_slist *headers,
                                     wf_response *out) {
    /* Checked ahead of the handler seam so the policy is testable without a
     * network, and ahead of curl so a refusal never costs a connection. Curl's
     * own protocol restriction below is what covers redirects. */
    if (cfg->https_only && !wf_url_is_https(url)) {
        WF_LOG_ERROR("xrpc", "HTTP %s refused: not an https URL", method);
        curl_slist_free_all(headers);
        return WF_ERR_INVALID_ARG;
    }

    if (cfg->handler) {
        wf_http_header *harr = NULL;
        size_t hcount = 0;
        if (headers) {
            harr = wf_slist_to_headers(headers, &hcount);
            if (hcount && !harr) {
                curl_slist_free_all(headers);
                return WF_ERR_ALLOC;
            }
        }
        memset(out, 0, sizeof(*out));
        wf_status status =
            cfg->handler(cfg->handler_userdata, method, url, content_type,
                         (const char *)body, body_len, harr, hcount, out);
        wf_http_headers_free(harr, hcount);
        curl_slist_free_all(headers);
        wf_xrpc_store_rate_limit(
            cfg->owner,
            (status == WF_OK || status == WF_ERR_HTTP || status == WF_ERR_AUTH)
                ? &out->rate_limit
                : NULL);
        if (status == WF_OK && cfg->sink)
            status = wf_stream_from_response(cfg->sink, out);
        return status;
    }

    CURL *curl = curl_easy_init();
    if (!curl) {
        curl_slist_free_all(headers);
        return WF_ERR_ALLOC;
    }
    wf_curl_set_tls_floor(curl);

    struct wf_buffer buf = {0};
    buf.max = cfg->max_response_bytes;
    struct wf_header_capture capture = {0};
    capture.keep_all = cfg->capture_headers;
    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, wf_curl_write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &buf);
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, wf_curl_header_cb);
    curl_easy_setopt(curl, CURLOPT_HEADERDATA, &capture);
    struct wf_stream_state stream = {cfg->sink, curl, &capture, &buf, WF_OK, 0};
    if (cfg->sink) {
        buf.max = WF_STREAM_ERROR_BYTES;
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, wf_curl_stream_cb);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &stream);
    }
    curl_easy_setopt(curl, CURLOPT_USERAGENT,
                     cfg->user_agent ? cfg->user_agent
                                     : "wolfram/" WOLFRAM_VERSION_STRING);
    /* Bound the connection handshake and abort a genuinely stalled transfer
     * (a peer that accepts the connection but never sends a response) --
     * previously every request made through this function could hang
     * indefinitely. A low-speed abort rather than a blanket total timeout so
     * legitimately slow-but-progressing large transfers (e.g. blob uploads)
     * are not cut off. */
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS, 10000L);
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 1L);
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, 30L);
    /* Follow redirects (bounded): the Jetstream archive's getBlock 307s to a
     * CDN URL, and blob/PDS endpoints may redirect to their canonical host.
     * POST bodies are preserved across 307/308 by libcurl. */
    /* With following on, libcurl treats MAXREDIRS 0 as "the first redirect is
     * already too many" and errors; "do not follow" must switch it off. */
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION,
                     cfg->max_redirects == 0 ? 0L : 1L);
    curl_easy_setopt(curl, CURLOPT_MAXREDIRS,
                     cfg->max_redirects < 0
                         ? (long)WF_XRPC_DEFAULT_MAX_REDIRECTS
                         : cfg->max_redirects);
    if (cfg->total_timeout_ms > 0) {
        curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, cfg->total_timeout_ms);
        /* Timeouts raise SIGALRM-based resolver paths in some libcurl builds;
         * that is never safe off the main thread. */
        curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    }
    if (cfg->https_only) {
#if LIBCURL_VERSION_NUM >= 0x075500 /* 7.85.0: CURLOPT_PROTOCOLS_STR */
        curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "https");
        curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS_STR, "https");
#else
        curl_easy_setopt(curl, CURLOPT_PROTOCOLS, (long)CURLPROTO_HTTPS);
        curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS, (long)CURLPROTO_HTTPS);
#endif
    }
    if (cfg->ca_bundle) {
        curl_easy_setopt(curl, CURLOPT_CAINFO, cfg->ca_bundle);
        /* libcurl builds may compile in a default CA directory. The mbedTLS
         * backend loads it whenever verification is on, and a missing
         * directory fails setup with CURLE_SSL_CACERT_BADFILE even though
         * the custom bundle is valid. Clear it so the bundle is the only
         * trust store in use. Verification stays on. */
        curl_easy_setopt(curl, CURLOPT_CAPATH, (char *)NULL);
    }
#if defined(WOLFRAM_CURL_MBEDTLS)
    if (cfg->tls_rng) {
        curl_easy_setopt(curl, CURLOPT_SSL_CTX_FUNCTION, wf_tls_ctx_cb_cfg);
        curl_easy_setopt(curl, CURLOPT_SSL_CTX_DATA, (void *)cfg);
    }
#endif
    if (headers) {
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    }
    if (strcmp(method, "POST") == 0) {
        const char *post_body = body ? (const char *)body : "";
        curl_easy_setopt(curl, CURLOPT_POSTFIELDS, post_body);
        curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE_LARGE,
                         (curl_off_t)body_len);
    }

    WF_LOG_DEBUG("xrpc", "HTTP %s %s", method, url);
    wf_status status = WF_OK;
    CURLcode curl_rc = curl_easy_perform(curl);
    if (curl_rc != CURLE_OK) {
        WF_LOG_ERROR("xrpc", "HTTP %s %s failed: %s", method, url,
                     buf.exceeded ? "response body exceeds size limit"
                                  : curl_easy_strerror(curl_rc));
        status = WF_ERR_NETWORK;
        if (wf_xrpc_curl_is_tls_error(curl_rc)) status = WF_ERR_TLS;
    } else {
        long http_status = 0;
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_status);
        out->status = http_status;
        out->body = buf.data;
        out->body_len = buf.len;
        out->dpop_nonce = capture.dpop_nonce;
        capture.dpop_nonce = NULL;
        out->set_cookie = capture.set_cookie;
        capture.set_cookie = NULL;
        out->location = capture.location;
        capture.location = NULL;
        out->rate_limit = capture.rate_limit;
        out->server_date = capture.cached ? 0 : capture.server_date;
        out->header_block = capture.headers.header_block;
        capture.headers.header_block = NULL;

        WF_LOG_DEBUG("xrpc", "HTTP response %ld for %s", http_status, url);

        if (http_status < 200 || http_status >= 300) {
            status = WF_ERR_HTTP;
        } else if (cfg->sink && !stream.started) {
            stream.status = wf_stream_begin(&stream, http_status); /* empty */
        }
    }
    /* The sink's refusal is why curl saw a failed write. */
    if (cfg->sink && stream.status != WF_OK) {
        status = stream.status;
    } else if (cfg->sink && buf.exceeded) {
        /* An error body past the cap: still an HTTP error, without it. */
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &out->status);
        status = WF_ERR_HTTP;
        free(buf.data);
        buf.data = NULL;
    }

    /* On WF_ERR_HTTP the body was already transferred to `out` (the caller
     * owns and must free it per the API contract), so only discard it for
     * the error statuses where `out` was not populated. */
    if (status != WF_OK && status != WF_ERR_HTTP && buf.data) {
        free(buf.data);
    }
    wf_xrpc_store_rate_limit(cfg->owner,
                             (status == WF_OK || status == WF_ERR_HTTP)
                                 ? &capture.rate_limit
                                 : NULL);
    free(capture.dpop_nonce);
    free(capture.set_cookie);
    free(capture.location);
    free(capture.content_range);
    free(capture.transfer_encoding);
    free(capture.headers.header_block);
    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);
    return status;
}

/* Detect an expired/invalid access token in a completed response: either an
 * HTTP 401, or an XRPC error envelope of "ExpiredToken"/"InvalidToken". */
static int wf_xrpc_response_is_expired(const wf_response *out) {
    if (!out) return 0;
    if (out->status == 401) return 1;

    char *err = NULL;
    if (wf_xrpc_error(out, &err, NULL) == WF_OK && err) {
        int match = strcmp(err, "ExpiredToken") == 0 ||
                    strcmp(err, "InvalidToken") == 0;
        free(err);
        return match;
    }
    free(err);
    return 0;
}

/* Build the request headers (auth + optional content-type) for one attempt. */
static wf_status wf_xrpc_build_headers(const struct wf_client_config *cfg,
                                       int is_post, const char *content_type,
                                       struct curl_slist **out_headers) {
    struct curl_slist *headers = NULL;

    if (cfg->auth_header) {
        headers = curl_slist_append(headers, cfg->auth_header);
    }
    if (cfg->proxy_header) {
        headers = curl_slist_append(headers, cfg->proxy_header);
    }
    if (cfg->labelers_header) {
        headers = curl_slist_append(headers, cfg->labelers_header);
    }
    if (is_post) {
        size_t header_len = strlen("Content-Type: ") + strlen(content_type) + 1;
        char *header = malloc(header_len);
        if (!header) {
            curl_slist_free_all(headers);
            return WF_ERR_ALLOC;
        }
        snprintf(header, header_len, "Content-Type: %s", content_type);
        struct curl_slist *grown = curl_slist_append(headers, header);
        free(header);
        if (!grown) {
            curl_slist_free_all(headers);
            return WF_ERR_ALLOC;
        }
        headers = grown;
    }

    *out_headers = headers;
    return WF_OK;
}

/* Shared request path for both query (GET) and POST variants.
 * Thread-safe: creates a config snapshot under the client mutex before
 * issuing the request, so wf_xrpc_client_set_auth called from another
 * thread cannot tear down strings mid-flight. */
static void wf_xrpc_update_last_error(wf_xrpc_client *client,
                                      const wf_response *out, wf_status status);
static wf_status wf_xrpc_request(wf_xrpc_client *client, const char *nsid,
                                 const char *query_string, const void *body,
                                 size_t body_len, const char *content_type,
                                 int is_post, wf_response *out) {
    if (!client || !nsid || !out || (body_len > 0 && !body) ||
        (is_post && !content_type)) {
        return WF_ERR_INVALID_ARG;
    }

    struct wf_client_config *cfg = wf_client_snapshot(client);
    if (!cfg) return WF_ERR_ALLOC;

    /* Whether this call went out authenticated — only such calls are eligible
     * for a refresh+retry on an expired token. */
    int had_auth = cfg->auth_header != NULL;
    wf_status status = WF_OK;
    char *url = NULL;

    for (int attempt = 0;; attempt++) {
        /* Rebuild the URL each attempt: a refresh may re-point the client at a
         * newly discovered PDS base URL; re-snapshot for the retry. */
        free(url);
        size_t url_cap = strlen(cfg->base_url) + strlen("/xrpc/") +
                         strlen(nsid) + 1 +
                         (query_string ? strlen(query_string) + 1 : 0);
        url = malloc(url_cap);
        if (!url) {
            status = WF_ERR_ALLOC;
            break;
        }
        if (query_string && query_string[0] != '\0') {
            snprintf(url, url_cap, "%s/xrpc/%s?%s", cfg->base_url, nsid,
                     query_string);
        } else {
            snprintf(url, url_cap, "%s/xrpc/%s", cfg->base_url, nsid);
        }

        WF_LOG_DEBUG("xrpc", "XRPC %s %s", is_post ? "POST" : "GET", url);

        if (cfg->authorizer) {
            memset(out, 0, sizeof(*out));
            status = cfg->authorizer(cfg->authorizer_userdata, client,
                                     is_post ? WF_XRPC_CALL_PROCEDURE
                                             : WF_XRPC_CALL_QUERY,
                                     url, content_type, body, body_len, out);
            break;
        }

        struct curl_slist *headers = NULL;
        status = wf_xrpc_build_headers(cfg, is_post, content_type, &headers);
        if (status != WF_OK) {
            break;
        }

        status =
            wf_xrpc_perform_cfg(cfg, is_post ? "POST" : "GET", url,
                                content_type, body, body_len, headers, out);

        /* Retry at most once, and only when an authenticated request came back
         * with an expired/invalid token and a refresh path is available. The
         * re-entrancy guard prevents a refresh call (which itself issues XRPC)
         * from recursively triggering another refresh. */
        if (attempt == 0 && had_auth && wf_xrpc_response_is_expired(out)) {
            wf_xrpc_refresh_fn refresh_cb = NULL;
            void *refresh_userdata = NULL;
            int refreshing = 0;
            pthread_mutex_lock(&client->mutex);
            refresh_cb = client->refresh_cb;
            refresh_userdata = client->refresh_userdata;
            refreshing = client->refreshing;
            pthread_mutex_unlock(&client->mutex);

            int refreshed_ok = 0;
            if (refresh_cb && !refreshing) {
                pthread_mutex_lock(&client->mutex);
                client->refreshing = 1;
                pthread_mutex_unlock(&client->mutex);

                wf_status refreshed = refresh_cb(refresh_userdata);

                pthread_mutex_lock(&client->mutex);
                client->refreshing = 0;
                pthread_mutex_unlock(&client->mutex);

                if (refreshed == WF_OK) {
                    wf_response_free(out);
                    wf_config_free(cfg);
                    cfg = wf_client_snapshot(client);
                    if (!cfg) {
                        status = WF_ERR_ALLOC;
                        break;
                    }
                    had_auth = cfg->auth_header != NULL;
                    free(url);
                    url = NULL;
                    refreshed_ok = 1;
                    continue; /* re-issue once with the refreshed credentials */
                }
            }
            /* The credentials were rejected (401 / ExpiredToken /
             * InvalidToken) and no refresh path fixed them. Surface this as
             * WF_ERR_AUTH rather than WF_ERR_HTTP so callers can fail fast
             * instead of retrying or misreading the error body as data. */
            if (!refreshed_ok) {
                status = WF_ERR_AUTH;
            }
        }
        break;
    }

    wf_xrpc_update_last_error(client, out, status);

    free(url);
    wf_config_free(cfg);
    return status;
}

/* Update last_error from a response, under the client mutex. */
static void wf_xrpc_update_last_error(wf_xrpc_client *client,
                                      const wf_response *out,
                                      wf_status status) {
    pthread_mutex_lock(&client->mutex);
    free(client->last_error);
    client->last_error = NULL;
    client->last_http_status =
        out && (status == WF_OK || status == WF_ERR_HTTP ||
                status == WF_ERR_AUTH)
            ? out->status
            : 0;
    if (status == WF_ERR_HTTP || status == WF_ERR_AUTH) {
        wf_xrpc_set_error_str(&client->last_error, out);
    }
    pthread_mutex_unlock(&client->mutex);
}

void wf_xrpc_client_set_authorizer(wf_xrpc_client *client,
                                   wf_xrpc_authorizer_fn fn, void *userdata) {
    if (!client) return;
    pthread_mutex_lock(&client->mutex);
    client->authorizer = fn;
    client->authorizer_userdata = userdata;
    pthread_mutex_unlock(&client->mutex);
}

wf_status wf_xrpc_query(wf_xrpc_client *client, const char *nsid,
                        const char *query_string, wf_response *out) {
    return wf_xrpc_request(client, nsid, query_string, NULL, 0, NULL, 0, out);
}

static wf_status wf_xrpc_encode_params(const wf_xrpc_param *params,
                                       size_t param_count, char **out_query) {
    if (!out_query || (param_count > 0 && !params)) return WF_ERR_INVALID_ARG;
    *out_query = NULL;
    if (param_count == 0) return WF_OK;

    /* curl_easy_escape ignores its handle, so pass NULL rather than creating
     * a handle per query. A handle from curl_easy_init made escaping fail
     * with NULL on the Wii U libcurl build. */
    char **names = calloc(param_count, sizeof(*names));
    char **values = calloc(param_count, sizeof(*values));
    if (!names || !values) {
        free(names);
        free(values);
        return WF_ERR_ALLOC;
    }

    size_t query_len = 1;
    wf_status status = WF_OK;
    for (size_t i = 0; i < param_count; i++) {
        if (!params[i].name || !params[i].value) {
            status = WF_ERR_INVALID_ARG;
            break;
        }
        names[i] = wf_percent_encode(params[i].name);
        values[i] = wf_percent_encode(params[i].value);
        if (!names[i] || !values[i]) {
            status = WF_ERR_ALLOC;
            break;
        }
        query_len += strlen(names[i]) + 1 + strlen(values[i]);
        if (i > 0) query_len++;
    }

    char *query = status == WF_OK ? malloc(query_len) : NULL;
    if (status == WF_OK && !query) status = WF_ERR_ALLOC;
    if (status == WF_OK) {
        size_t offset = 0;
        for (size_t i = 0; i < param_count; i++) {
            int written =
                snprintf(query + offset, query_len - offset, "%s%s=%s",
                         i ? "&" : "", names[i], values[i]);
            if (written < 0 || (size_t)written >= query_len - offset) {
                status = WF_ERR_ALLOC;
                break;
            }
            offset += (size_t)written;
        }
    }

    for (size_t i = 0; i < param_count; i++) {
        free(names[i]);
        free(values[i]);
    }
    free(names);
    free(values);
    if (status == WF_OK)
        *out_query = query;
    else
        free(query);
    return status;
}

wf_status wf_xrpc_query_params(wf_xrpc_client *client, const char *nsid,
                               const wf_xrpc_param *params, size_t param_count,
                               wf_response *out) {
    if (!client || !nsid || !out || (param_count > 0 && !params)) {
        return WF_ERR_INVALID_ARG;
    }
    if (param_count == 0) {
        return wf_xrpc_query(client, nsid, NULL, out);
    }

    char *query = NULL;
    wf_status status = wf_xrpc_encode_params(params, param_count, &query);
    if (status == WF_OK) {
        status = wf_xrpc_query(client, nsid, query, out);
    }
    free(query);
    return status;
}

wf_status wf_xrpc_procedure(wf_xrpc_client *client, const char *nsid,
                            const char *json_body, wf_response *out) {
    size_t body_len;

    if (!client || !nsid || !out) {
        return WF_ERR_INVALID_ARG;
    }
    body_len = json_body ? strlen(json_body) : 0;
    return wf_xrpc_request(client, nsid, NULL, json_body, body_len,
                           "application/json", 1, out);
}

wf_status wf_xrpc_upload_blob(wf_xrpc_client *client, const char *nsid,
                              const void *data, size_t data_len,
                              const char *content_type, wf_response *out) {
    if (!client || !nsid || !data || data_len == 0 || !content_type ||
        !*content_type || !out) {
        return WF_ERR_INVALID_ARG;
    }
    return wf_xrpc_upload_blob_with_headers(client, nsid, data, data_len,
                                            content_type, NULL, 0, out);
}

static wf_status wf_xrpc_upload_blob_query_with_headers(
    wf_xrpc_client *client, const char *nsid, const char *query_string,
    const void *data, size_t data_len, const char *content_type,
    const wf_http_header *headers, size_t header_count, wf_response *out);

wf_status wf_xrpc_upload_blob_params(wf_xrpc_client *client, const char *nsid,
                                     const wf_xrpc_param *params,
                                     size_t param_count, const void *data,
                                     size_t data_len, const char *content_type,
                                     wf_response *out) {
    if (!client || !nsid || !out || (param_count > 0 && !params))
        return WF_ERR_INVALID_ARG;
    char *query = NULL;
    wf_status status = wf_xrpc_encode_params(params, param_count, &query);
    if (status == WF_OK) {
        status = wf_xrpc_upload_blob_query_with_headers(
            client, nsid, query, data, data_len, content_type, NULL, 0, out);
    }
    free(query);
    return status;
}

wf_status wf_xrpc_upload_blob_with_headers(
    wf_xrpc_client *client, const char *nsid, const void *data, size_t data_len,
    const char *content_type, const wf_http_header *headers,
    size_t header_count, wf_response *out) {
    return wf_xrpc_upload_blob_query_with_headers(client, nsid, NULL, data,
                                                  data_len, content_type,
                                                  headers, header_count, out);
}

static wf_status wf_xrpc_upload_blob_query_with_headers(
    wf_xrpc_client *client, const char *nsid, const char *query_string,
    const void *data, size_t data_len, const char *content_type,
    const wf_http_header *headers, size_t header_count, wf_response *out) {
    struct curl_slist *list = NULL;
    wf_status status = WF_OK;
    char *url = NULL;

    if (!client || !nsid || !data || data_len == 0 || !content_type ||
        !*content_type || !out || (header_count && !headers)) {
        return WF_ERR_INVALID_ARG;
    }
    memset(out, 0, sizeof(*out));

    struct wf_client_config *cfg = wf_client_snapshot(client);
    if (!cfg) return WF_ERR_ALLOC;

    size_t url_cap =
        strlen(cfg->base_url) + strlen("/xrpc/") + strlen(nsid) + 1 +
        (query_string && query_string[0] ? strlen(query_string) + 1 : 0);
    url = malloc(url_cap);
    if (!url) {
        wf_config_free(cfg);
        return WF_ERR_ALLOC;
    }
    if (query_string && query_string[0])
        snprintf(url, url_cap, "%s/xrpc/%s?%s", cfg->base_url, nsid,
                 query_string);
    else
        snprintf(url, url_cap, "%s/xrpc/%s", cfg->base_url, nsid);

    if (cfg->authorizer && !wf_has_authorization(headers, header_count)) {
        /* Extra headers cannot be carried through, so refuse them rather than
         * send the upload without them. */
        status = header_count
                     ? WF_ERR_STATE
                     : cfg->authorizer(cfg->authorizer_userdata, client,
                                       WF_XRPC_CALL_UPLOAD, url, content_type,
                                       data, data_len, out);
        wf_xrpc_update_last_error(client, out, status);
        free(url);
        wf_config_free(cfg);
        return status;
    }

    if (cfg->auth_header && !wf_has_authorization(headers, header_count)) {
        list = curl_slist_append(list, cfg->auth_header);
        if (!list) status = WF_ERR_ALLOC;
    }

    if (status == WF_OK) {
        size_t n = strlen("Content-Type: ") + strlen(content_type) + 1;
        char *line = malloc(n);
        if (!line) {
            status = WF_ERR_ALLOC;
        } else {
            snprintf(line, n, "Content-Type: %s", content_type);
            list = curl_slist_append(list, line);
            free(line);
            if (!list) status = WF_ERR_ALLOC;
        }
    }
    for (size_t i = 0; status == WF_OK && i < header_count; i++) {
        if (!headers[i].name || !headers[i].value) {
            status = WF_ERR_INVALID_ARG;
            break;
        }
        size_t n = strlen(headers[i].name) + strlen(headers[i].value) + 3;
        char *line = malloc(n);
        if (!line) {
            status = WF_ERR_ALLOC;
            break;
        }
        snprintf(line, n, "%s: %s", headers[i].name, headers[i].value);
        struct curl_slist *grown = curl_slist_append(list, line);
        free(line);
        if (!grown) {
            status = WF_ERR_ALLOC;
            break;
        }
        list = grown;
    }

    if (status == WF_OK) {
        status = wf_xrpc_perform_cfg(cfg, "POST", url, content_type, data,
                                     data_len, list, out);
    } else {
        curl_slist_free_all(list);
    }
    wf_xrpc_update_last_error(client, out, status);
    free(url);
    wf_config_free(cfg);
    return status;
}

void wf_response_free(wf_response *res) {
    if (!res) return;
    free(res->body);
    free(res->dpop_nonce);
    free(res->set_cookie);
    free(res->location);
    free(res->header_block);
    res->header_block = NULL;
    res->body = NULL;
    res->body_len = 0;
    res->dpop_nonce = NULL;
    res->set_cookie = NULL;
    res->location = NULL;
    memset(&res->rate_limit, 0, sizeof(res->rate_limit));
    res->server_date = 0;
    res->status = 0;
}

/* Copy a cJSON string member into a caller-owned buffer, or NULL if absent. */
static char *xrpc_copy_str(const cJSON *obj, const char *key) {
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (!cJSON_IsString(item) || item->valuestring == NULL) return NULL;
    size_t n = strlen(item->valuestring) + 1;
    char *s = malloc(n);
    if (s) memcpy(s, item->valuestring, n);
    return s;
}

wf_status wf_xrpc_error(const wf_response *resp, char **out_error,
                        char **out_message) {
    if (out_error) *out_error = NULL;
    if (out_message) *out_message = NULL;
    if (!resp) return WF_ERR_INVALID_ARG;

    cJSON *root =
        cJSON_ParseWithLength(resp->body ? resp->body : "", resp->body_len);
    if (!root) return WF_ERR_PARSE;
    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return WF_ERR_NOT_FOUND;
    }

    cJSON *err = cJSON_GetObjectItemCaseSensitive(root, "error");
    if (!cJSON_IsString(err) || err->valuestring == NULL) {
        cJSON_Delete(root);
        return WF_ERR_NOT_FOUND;
    }

    char *e = xrpc_copy_str(root, "error");
    char *m = xrpc_copy_str(root, "message");
    if (!e) {
        free(m);
        cJSON_Delete(root);
        return WF_ERR_PARSE;
    }

    if (out_error)
        *out_error = e;
    else
        free(e);
    if (out_message)
        *out_message = m;
    else
        free(m);
    cJSON_Delete(root);
    return WF_OK;
}

wf_status wf_http_post_bytes(wf_xrpc_client *client, const char *url,
                             const char *content_type, const void *body,
                             size_t body_len, const wf_http_header *extra,
                             size_t extra_count, wf_response *out) {
    struct curl_slist *headers = NULL;
    wf_status status = WF_OK;
    size_t i;
    if (!client || !url || !content_type || (!body && body_len) || !out ||
        (extra_count && !extra))
        return WF_ERR_INVALID_ARG;
    memset(out, 0, sizeof(*out));

    struct wf_client_config *cfg = wf_client_snapshot(client);
    if (!cfg) return WF_ERR_ALLOC;

    {
        size_t n = strlen("Content-Type: ") + strlen(content_type) + 1;
        char *line = malloc(n);
        if (!line) {
            wf_config_free(cfg);
            return WF_ERR_ALLOC;
        }
        snprintf(line, n, "Content-Type: %s", content_type);
        headers = curl_slist_append(headers, line);
        free(line);
        if (!headers) {
            wf_config_free(cfg);
            return WF_ERR_ALLOC;
        }
    }
    /* If the caller supplied an Authorization header explicitly (e.g. admin
     * Basic auth overriding a cached Bearer token), skip the client's own
     * auth_header to avoid sending two Authorization headers, which would
     * cause the server to use whichever MHD returns first. */
    if (cfg->auth_header && !wf_has_authorization(extra, extra_count)) {
        headers = curl_slist_append(headers, cfg->auth_header);
        if (!headers) {
            curl_slist_free_all(headers);
            wf_config_free(cfg);
            return WF_ERR_ALLOC;
        }
    }
    for (i = 0; status == WF_OK && i < extra_count; i++) {
        size_t n;
        char *line;
        struct curl_slist *grown;
        if (!extra[i].name || !extra[i].value) {
            status = WF_ERR_INVALID_ARG;
            break;
        }
        n = strlen(extra[i].name) + strlen(extra[i].value) + 3;
        line = malloc(n);
        if (!line) {
            status = WF_ERR_ALLOC;
            break;
        }
        snprintf(line, n, "%s: %s", extra[i].name, extra[i].value);
        grown = curl_slist_append(headers, line);
        free(line);
        if (!grown) {
            status = WF_ERR_ALLOC;
            break;
        }
        headers = grown;
    }
    if (status == WF_OK) {
        status = wf_xrpc_perform_cfg(cfg, "POST", url, content_type, body,
                                     body_len, headers, out);
    } else {
        curl_slist_free_all(headers);
    }
    wf_xrpc_update_last_error(client, out, status);
    wf_config_free(cfg);
    return status;
}

wf_status wf_http_post(wf_xrpc_client *client, const char *url,
                       const char *content_type, const char *body,
                       const wf_http_header *extra, size_t extra_count,
                       wf_response *out) {
    if (!body) return WF_ERR_INVALID_ARG;
    return wf_http_post_bytes(client, url, content_type, body, strlen(body),
                              extra, extra_count, out);
}

/**
 * Returns a copy of the client's base URL.
 * The caller owns the returned string and must free it.
 */
char *wf_xrpc_get_base_url(wf_xrpc_client *client) {
    if (!client) return NULL;
    pthread_mutex_lock(&client->mutex);
    char *url = client->base_url ? strdup(client->base_url) : NULL;
    pthread_mutex_unlock(&client->mutex);
    return url;
}

/**
 * Perform a generic HTTP GET with extra headers.
 *
 * Uses the client's transport and auth settings. `url` must be a complete
 * absolute URL.
 *
 * On WF_OK, `out` is populated and must be released with `wf_response_free`.
 */
/* max_bytes == 0 keeps the client's own response cap. */
static wf_status wf_http_get_impl(wf_xrpc_client *client, const char *url,
                                  const wf_http_header *extra,
                                  size_t extra_count, size_t max_bytes,
                                  wf_response *out) {
    struct curl_slist *headers = NULL;
    wf_status status = WF_OK;
    size_t i;

    if (!client || !url || !out || (extra_count && !extra)) {
        return WF_ERR_INVALID_ARG;
    }
    memset(out, 0, sizeof(*out));

    struct wf_client_config *cfg = wf_client_snapshot(client);
    if (!cfg) return WF_ERR_ALLOC;
    if (max_bytes) cfg->max_response_bytes = max_bytes;

    if (cfg->auth_header && !wf_has_authorization(extra, extra_count)) {
        headers = curl_slist_append(headers, cfg->auth_header);
    }

    for (i = 0; status == WF_OK && i < extra_count; i++) {
        size_t n;
        char *line;
        struct curl_slist *grown;
        if (!extra[i].name || !extra[i].value) {
            status = WF_ERR_INVALID_ARG;
            break;
        }
        n = strlen(extra[i].name) + strlen(extra[i].value) + 3;
        line = malloc(n);
        if (!line) {
            status = WF_ERR_ALLOC;
            break;
        }
        snprintf(line, n, "%s: %s", extra[i].name, extra[i].value);
        grown = curl_slist_append(headers, line);
        free(line);
        if (!grown) {
            status = WF_ERR_ALLOC;
            break;
        }
        headers = grown;
    }

    if (status == WF_OK) {
        status =
            wf_xrpc_perform_cfg(cfg, "GET", url, NULL, NULL, 0, headers, out);
    } else {
        curl_slist_free_all(headers);
    }
    wf_xrpc_update_last_error(client, out, status);
    wf_config_free(cfg);
    return status;
}

wf_status wf_http_get_with_headers(wf_xrpc_client *client, const char *url,
                                   const wf_http_header *extra,
                                   size_t extra_count, wf_response *out) {
    return wf_http_get_impl(client, url, extra, extra_count, 0, out);
}

/**
 * Perform a generic HTTP GET to an arbitrary URL (not an XRPC endpoint).
 *
 * Uses the client's transport and auth settings. `url` must be a complete
 * absolute URL. On WF_OK, `out` is populated and must be released with
 * wf_response_free.
 */
wf_status wf_http_get(wf_xrpc_client *client, const char *url,
                      wf_response *out) {
    return wf_http_get_impl(client, url, NULL, 0, 0, out);
}

wf_status wf_http_get_limited(wf_xrpc_client *client, const char *url,
                              size_t max_bytes, wf_response *out) {
    return wf_http_get_impl(client, url, NULL, 0, max_bytes, out);
}

wf_status wf_http_get_public(wf_xrpc_client *client, const char *url,
                             size_t max_bytes, wf_response *out) {
    if (!client || !url || !out) {
        return WF_ERR_INVALID_ARG;
    }
    memset(out, 0, sizeof(*out));
    if (strncmp(url, "https://", 8) != 0 || url[8] == '\0') {
        return WF_ERR_INVALID_ARG;
    }
    struct wf_client_config *cfg = wf_client_snapshot(client);
    if (!cfg) return WF_ERR_ALLOC;
    if (max_bytes) cfg->max_response_bytes = max_bytes;
    /* The snapshot is private to this call, so dropping the credential here
     * never touches the client's own (shared) auth state. */
    free(cfg->auth_header);
    cfg->auth_header = NULL;
    free(cfg->proxy_header);
    cfg->proxy_header = NULL;
    free(cfg->labelers_header);
    cfg->labelers_header = NULL;
    cfg->https_only = 1;
    /* An untrusted URL must not be able to walk a redirect chain for ever, so
     * cap it tighter than the client's default. */
    cfg->max_redirects = WF_PUBLIC_MAX_REDIRECTS;
    wf_status status =
        wf_xrpc_perform_cfg(cfg, "GET", url, NULL, NULL, 0, NULL, out);
    wf_config_free(cfg);
    return status;
}

/* A snapshot without the client's credentials, its redirects limited for a
 * request to `url`. */
static void wf_config_make_public(struct wf_client_config *cfg,
                                  const char *url) {
    free(cfg->auth_header);
    cfg->auth_header = NULL;
    free(cfg->proxy_header);
    cfg->proxy_header = NULL;
    free(cfg->labelers_header);
    cfg->labelers_header = NULL;
    cfg->authorizer = NULL;
    cfg->authorizer_userdata = NULL;
    if (!wf_url_is_https(url))
        cfg->max_redirects = 0;
    else {
        cfg->https_only = 1;
        if (cfg->max_redirects < 0 ||
            cfg->max_redirects > WF_PUBLIC_MAX_REDIRECTS)
            cfg->max_redirects = WF_PUBLIC_MAX_REDIRECTS;
    }
}

wf_status wf_http_get_stream(wf_xrpc_client *client, const char *path,
                             const char *range, const wf_stream_sink *sink,
                             wf_response *out) {
    if (!client || !path || !sink || !sink->begin || !sink->write || !out)
        return WF_ERR_INVALID_ARG;
    memset(out, 0, sizeof(*out));
    struct wf_client_config *cfg = wf_client_snapshot(client);
    if (!cfg) return WF_ERR_ALLOC;
    if (!cfg->base_url) {
        wf_config_free(cfg);
        return WF_ERR_STATE;
    }
    size_t url_cap = strlen(cfg->base_url) + strlen(path) + 1;
    char *url = malloc(url_cap);
    struct curl_slist *headers = NULL;
    char header[64];
    wf_status status = url ? WF_OK : WF_ERR_ALLOC;
    if (status == WF_OK && range) {
        int n = snprintf(header, sizeof(header), "Range: %s", range);
        if (n < 0 || (size_t)n >= sizeof(header))
            status = WF_ERR_INVALID_ARG;
        else if (!(headers = curl_slist_append(NULL, header)))
            status = WF_ERR_ALLOC;
    }
    if (status == WF_OK) {
        snprintf(url, url_cap, "%s%s", cfg->base_url, path);
        wf_config_make_public(cfg, url);
        cfg->sink = sink;
        status =
            wf_xrpc_perform_cfg(cfg, "GET", url, NULL, NULL, 0, headers, out);
        wf_xrpc_update_last_error(client, out, status);
    }
    free(url);
    wf_config_free(cfg);
    return status;
}

wf_status wf_http_get_lookup(wf_xrpc_client *client, const char *url,
                             size_t max_bytes, wf_response *out) {
    if (!client || !url || !out) return WF_ERR_INVALID_ARG;
    memset(out, 0, sizeof(*out));
    struct wf_client_config *cfg = wf_client_snapshot(client);
    if (!cfg) return WF_ERR_ALLOC;
    if (max_bytes) cfg->max_response_bytes = max_bytes;
    wf_config_make_public(cfg, url);
    wf_status status =
        wf_xrpc_perform_cfg(cfg, "GET", url, NULL, NULL, 0, NULL, out);
    wf_xrpc_update_last_error(client, out, status);
    wf_config_free(cfg);
    return status;
}

/* ── Async API ──────────────────────────────────────────────────────── */

/*
 * Worker thread: takes a config snapshot and request parameters from the
 * pending handle (all owned copies), performs the request, and stores the
 * result. Never touches the client after the snapshot is taken.
 *
 * Auto-refresh is not supported on the async path — callers that need it
 * should handle it explicitly via wf_xrpc_client_set_auth before re-submitting.
 */
static void *wf_async_worker(void *arg) {
    struct wf_xrpc_pending *p = (struct wf_xrpc_pending *)arg;

    pthread_mutex_lock(&p->mutex);
    if (p->cancelled) {
        p->done = true;
        p->status = WF_ERR_STATE;
        pthread_cond_broadcast(&p->cond);
        pthread_mutex_unlock(&p->mutex);
        return NULL;
    }
    pthread_mutex_unlock(&p->mutex);

    struct wf_client_config *cfg = p->config;
    if (!cfg || !cfg->base_url) {
        pthread_mutex_lock(&p->mutex);
        p->done = true;
        p->status = WF_ERR_STATE;
        pthread_cond_broadcast(&p->cond);
        pthread_mutex_unlock(&p->mutex);
        return NULL;
    }

    /* Build the full XRPC URL. */
    size_t url_cap = strlen(cfg->base_url) + strlen("/xrpc/") +
                     strlen(p->nsid) + 1 +
                     (p->query_string ? strlen(p->query_string) + 1 : 0);
    char *url = malloc(url_cap);
    if (!url) {
        pthread_mutex_lock(&p->mutex);
        p->done = true;
        p->status = WF_ERR_ALLOC;
        pthread_cond_broadcast(&p->cond);
        pthread_mutex_unlock(&p->mutex);
        return NULL;
    }
    if (p->query_string && p->query_string[0] != '\0') {
        snprintf(url, url_cap, "%s/xrpc/%s?%s", cfg->base_url, p->nsid,
                 p->query_string);
    } else {
        snprintf(url, url_cap, "%s/xrpc/%s", cfg->base_url, p->nsid);
    }

    WF_LOG_DEBUG("xrpc", "async XRPC %s %s", p->is_post ? "POST" : "GET", url);

    struct curl_slist *headers = NULL;
    wf_status status =
        wf_xrpc_build_headers(cfg, p->is_post, p->content_type, &headers);

    if (status == WF_OK) {
        memset(&p->result, 0, sizeof(p->result));
        status = wf_xrpc_perform_cfg(cfg, p->is_post ? "POST" : "GET", url,
                                     p->content_type, p->body, p->body_len,
                                     headers, &p->result);
    } else if (headers) {
        curl_slist_free_all(headers);
    }

    free(url);

    pthread_mutex_lock(&p->mutex);
    p->status = status;
    p->done = true;
    pthread_cond_broadcast(&p->cond);
    pthread_mutex_unlock(&p->mutex);

    return NULL;
}

/*
 * Shared helper: create a pending handle from a config snapshot + request
 * parameters, link it into the client, and spawn the worker thread.
 */
static wf_status wf_xrpc_async_submit(wf_xrpc_client *client, const char *nsid,
                                      const char *query_string,
                                      const void *body, size_t body_len,
                                      const char *content_type, int is_post,
                                      wf_xrpc_pending **out) {
    if (!client || !nsid || !out) {
        return WF_ERR_INVALID_ARG;
    }

    struct wf_client_config *cfg = wf_client_snapshot(client);
    if (!cfg) return WF_ERR_ALLOC;

    /* This worker can outlive a client that is freed while the pending handle
     * still exists, so it must not write the parsed budget back through a
     * borrowed client pointer. The response still carries it; only the
     * client-level readback is limited to synchronous requests. */
    cfg->owner = NULL;

    /* An OAuth session is single-threaded: no background requests on it. */
    if (cfg->authorizer) {
        wf_config_free(cfg);
        return WF_ERR_STATE;
    }

    char *nsid_copy = strdup(nsid);
    char *query_copy = query_string ? strdup(query_string) : NULL;
    char *body_copy = NULL;
    char *content_type_copy = NULL;

    if (body_len > 0) {
        body_copy = malloc(body_len);
        if (!body_copy) {
            free(nsid_copy);
            free(query_copy);
            wf_config_free(cfg);
            return WF_ERR_ALLOC;
        }
        memcpy(body_copy, body, body_len);
    }
    if (content_type) {
        content_type_copy = strdup(content_type);
        if (!content_type_copy) {
            free(nsid_copy);
            free(query_copy);
            free(body_copy);
            wf_config_free(cfg);
            return WF_ERR_ALLOC;
        }
    }

    struct wf_xrpc_pending *p = (struct wf_xrpc_pending *)calloc(1, sizeof(*p));
    if (!p) {
        free(nsid_copy);
        free(query_copy);
        free(body_copy);
        free(content_type_copy);
        wf_config_free(cfg);
        return WF_ERR_ALLOC;
    }

    p->config = cfg;
    p->client = client;
    p->nsid = nsid_copy;
    p->query_string = query_copy;
    p->body = body_copy;
    p->body_len = body_len;
    p->content_type = content_type_copy;
    p->is_post = is_post;
    p->status = WF_OK;
    p->started = false;
    p->done = false;
    p->cancelled = false;
    if (pthread_mutex_init(&p->mutex, NULL) != 0 ||
        pthread_cond_init(&p->cond, NULL) != 0) {
        pthread_mutex_destroy(&p->mutex);
        pthread_cond_destroy(&p->cond);
        free(nsid_copy);
        free(query_copy);
        free(body_copy);
        free(content_type_copy);
        wf_config_free(cfg);
        free(p);
        return WF_ERR_ALLOC;
    }

    if (pthread_create(&p->thread, NULL, wf_async_worker, p) != 0) {
        pthread_mutex_destroy(&p->mutex);
        pthread_cond_destroy(&p->cond);
        free(nsid_copy);
        free(query_copy);
        free(body_copy);
        free(content_type_copy);
        wf_config_free(cfg);
        free(p);
        return WF_ERR_ALLOC;
    }
    p->started = true;
    pthread_mutex_lock(&client->mutex);
    p->next = client->pending;
    client->pending = p;
    pthread_mutex_unlock(&client->mutex);
    *out = p;
    return WF_OK;
}

wf_status wf_xrpc_query_async(wf_xrpc_client *client, const char *nsid,
                              const char *query_string, wf_xrpc_pending **out) {
    return wf_xrpc_async_submit(client, nsid, query_string, NULL, 0, NULL, 0,
                                out);
}

wf_status wf_xrpc_procedure_async(wf_xrpc_client *client, const char *nsid,
                                  const char *json_body,
                                  wf_xrpc_pending **out) {
    size_t body_len = json_body ? strlen(json_body) : 0;
    return wf_xrpc_async_submit(client, nsid, NULL, json_body, body_len,
                                "application/json", 1, out);
}

wf_status wf_xrpc_pending_wait(wf_xrpc_pending *p) {
    if (!p) return WF_ERR_INVALID_ARG;
    pthread_mutex_lock(&p->mutex);
    while (!p->done) {
        pthread_cond_wait(&p->cond, &p->mutex);
    }
    wf_status s = p->status;
    pthread_mutex_unlock(&p->mutex);
    return s;
}

wf_status wf_xrpc_pending_result(wf_xrpc_pending *p, wf_response *out) {
    if (!p || !out) return WF_ERR_INVALID_ARG;
    pthread_mutex_lock(&p->mutex);
    if (!p->done) {
        pthread_mutex_unlock(&p->mutex);
        return WF_ERR_WOULD_BLOCK;
    }
    *out = p->result;
    /* Clear the stored result so wf_xrpc_pending_free doesn't double-free. */
    memset(&p->result, 0, sizeof(p->result));
    pthread_mutex_unlock(&p->mutex);
    return p->status;
}

void wf_xrpc_pending_cancel(wf_xrpc_pending *p) {
    if (!p) return;
    pthread_mutex_lock(&p->mutex);
    p->cancelled = true;
    pthread_mutex_unlock(&p->mutex);
}

void wf_xrpc_pending_free(wf_xrpc_pending *p) {
    if (!p) return;
    /* If the worker hasn't been started or is still running, wait for it
     * to complete. The worker only touches p's own fields (under p's mutex),
     * so this is race-free. */
    pthread_mutex_lock(&p->mutex);
    while (p->started && !p->done) {
        pthread_cond_wait(&p->cond, &p->mutex);
    }
    pthread_mutex_unlock(&p->mutex);

    if (p->started) {
        pthread_join(p->thread, NULL);
    }

    /* Unlink from the client's pending list (if the client still exists).
     * The client may have already been freed; in that case client is NULL. */
    if (p->client) {
        pthread_mutex_lock(&p->client->mutex);
        for (struct wf_xrpc_pending **pp = &p->client->pending; *pp;
             pp = &(*pp)->next) {
            if (*pp == p) {
                *pp = p->next;
                break;
            }
        }
        pthread_mutex_unlock(&p->client->mutex);
    }

    pthread_mutex_destroy(&p->mutex);
    pthread_cond_destroy(&p->cond);
    free(p->nsid);
    free(p->query_string);
    free(p->content_type);
    free(p->body);
    wf_response_free(&p->result);
    free(p->error_msg);
    wf_config_free(p->config);
    free(p);
}
