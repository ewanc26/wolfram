#define _GNU_SOURCE

/*
 * xrpc_server.c — minimal XRPC server on libmicrohttpd.
 *
 * Routes /xrpc/<nsid> GET/POST requests to registered handlers. Supports
 * optional auth middleware, query parameter parsing, and JSON body parsing.
 *
 * Requires libmicrohttpd (built only when WOLFRAM_BUILD_SERVER=ON).
 */

#ifdef HAVE_ZLIB
#include <limits.h>
#include <strings.h>
#include <zlib.h>
#endif
#include "xrpc_server_internal.h"
#include "mhd_port.h"

#include <cJSON.h>
#include <microhttpd.h>

#include <arpa/inet.h>
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

#include "wolfram/log.h"

/* Simple growable buffer used to accumulate POST request bodies. */
typedef struct post_buf {
    uint32_t magic;
    char *data;
    size_t len;
    size_t cap;
    int overflow; /* body passed max_body_bytes; chunks are discarded */
} post_buf;

#define WF_POST_BUF_MAGIC UINT32_C(0x57465042)
#define WF_STREAM_CTX_MAGIC UINT32_C(0x57465343)

/* Per-connection state for a streaming procedure. The route owns the callback
 * table; this object owns only request-lifetime state and the response being
 * assembled. It is also recognisable by the MHD completion callback so an
 * interrupted upload can release its temporary file. */
typedef struct wf_stream_request_ctx {
    uint32_t magic;
    wf_xrpc_server *server;
    wf_route *route;
    char *nsid;
    char *path;
    cJSON *params;
    char *raw_query;
    char *authed_subject;
    wf_xrpc_request_header *atproto_headers;
    size_t atproto_headers_count;
    void *stream_ctx;
    wf_xrpc_response response;
    bool began;
    bool finished;
    bool callback_failed;
} wf_stream_request_ctx;

static int post_buf_append(post_buf *b, const char *data, size_t len) {
    if (!b || (!data && len > 0)) return 0;
    if (len == 0) return 1;
    size_t needed = b->len + len;
    if (needed > b->cap) {
        size_t new_cap = b->cap ? b->cap * 2 : 4096;
        while (new_cap < needed) new_cap *= 2;
        char *tmp = (char *)realloc(b->data, new_cap);
        if (!tmp) return 0;
        b->data = tmp;
        b->cap = new_cap;
    }
    memcpy(b->data + b->len, data, len);
    b->len = needed;
    return 1;
}

/* ------------------------------------------------------------------ */
/* Per-route rate limiter support                                    */
/* ------------------------------------------------------------------ */

/** A single token-bucket entry keyed by an arbitrary string. */
typedef struct wf_rate_bucket {
    char *key;
    double tokens;
    time_t last_refill;
    struct wf_rate_bucket *next;
} wf_rate_bucket;

/** A single route whose rate limiting configuration was attached */
typedef struct wf_rate_limit_entry {
    char *route_key;     /* "GET:/xrpc/io.example.ping" */
    wf_rate_limiter *rl; /* owned reference */
    struct wf_rate_limit_entry *next;
} wf_rate_limit_entry;

/* Find the rate limiter attached to this exact method+url via
 * wf_xrpc_server_set_route_rate_limiter, or NULL if none was set — declared
 * here so the request-dispatch path (well above where entries are managed)
 * can see it. */
static wf_rate_limiter *
wf_server_find_route_rate_limiter(wf_xrpc_server *server, const char *method,
                                  const char *url);

struct wf_rate_limiter {
    unsigned int points;           /* Max tokens (burst capacity) */
    unsigned int duration_seconds; /* Refill window */
    unsigned int bucket_count;     /* Hash table size */
    wf_rate_bucket **buckets;      /* Hash table array, owned */
    pthread_mutex_t mutex;         /* guards buckets + their contents */
};

/** FNV-1a hash for a NUL-terminated string. */
static unsigned int wf_rl_hash(const char *key, unsigned int mod) {
    unsigned int h = 2166136261U;
    while (*key) {
        h ^= (unsigned char)*key++;
        h *= 16777619U;
    }
    return h % mod;
}

wf_rate_limiter *wf_rate_limiter_new(unsigned int points,
                                     unsigned int duration_seconds,
                                     unsigned int bucket_count) {
    wf_rate_limiter *rl;

    if (points == 0 || duration_seconds == 0) {
        return NULL;
    }
    if (bucket_count == 0) {
        bucket_count = 256;
    }
    rl = (wf_rate_limiter *)calloc(1, sizeof(*rl));
    if (!rl) {
        return NULL;
    }
    rl->points = points;
    rl->duration_seconds = duration_seconds;
    rl->bucket_count = bucket_count;
    rl->buckets =
        (wf_rate_bucket **)calloc(bucket_count, sizeof(wf_rate_bucket *));
    if (!rl->buckets) {
        free(rl);
        return NULL;
    }
    if (pthread_mutex_init(&rl->mutex, NULL) != 0) {
        free(rl->buckets);
        free(rl);
        return NULL;
    }
    return rl;
}

void wf_rate_limiter_free(wf_rate_limiter *rl) {
    unsigned int i;
    if (!rl) {
        return;
    }
    pthread_mutex_lock(&rl->mutex);
    for (i = 0; i < rl->bucket_count; i++) {
        wf_rate_bucket *b = rl->buckets[i];
        while (b) {
            wf_rate_bucket *next = b->next;
            free(b->key);
            free(b);
            b = next;
        }
    }
    free(rl->buckets);
    pthread_mutex_unlock(&rl->mutex);
    pthread_mutex_destroy(&rl->mutex);
    free(rl);
}

/* Shared by wf_rate_limiter_consume and wf_rate_limiter_consume_status.
 * `out_status` is filled whenever non-NULL, on both WF_OK and
 * WF_ERR_RATE_LIMIT — a caller setting RateLimit-* headers needs bucket
 * state on a successful consume too, not just a rejected one. */
static wf_status
wf_rate_limiter_consume_core(wf_rate_limiter *rl, const char *key,
                             unsigned int cost, unsigned int *out_retry_after,
                             wf_rate_limit_status *out_status) {
    unsigned int idx;
    wf_rate_bucket *b;
    time_t now;
    double refill_rate;
    double elapsed;

    if (!rl || !key || cost == 0) {
        return WF_ERR_INVALID_ARG;
    }

    pthread_mutex_lock(&rl->mutex);
    now = time(NULL);
    refill_rate = (double)rl->points / (double)rl->duration_seconds;

    idx = wf_rl_hash(key, rl->bucket_count);
    b = rl->buckets[idx];

    /* Look up existing bucket */
    while (b) {
        if (strcmp(b->key, key) == 0) {
            break;
        }
        b = b->next;
    }

    if (b) {
        /* Refill tokens based on elapsed time */
        elapsed = difftime(now, b->last_refill);
        if (elapsed > 0) {
            b->tokens += elapsed * refill_rate;
            if (b->tokens > (double)rl->points) {
                b->tokens = (double)rl->points;
            }
        }
    } else {
        /* Create new bucket */
        b = (wf_rate_bucket *)calloc(1, sizeof(*b));
        if (!b) {
            pthread_mutex_unlock(&rl->mutex);
            return WF_ERR_ALLOC;
        }
        b->key = strdup(key);
        if (!b->key) {
            free(b);
            pthread_mutex_unlock(&rl->mutex);
            return WF_ERR_ALLOC;
        }
        b->tokens = (double)rl->points;
        b->last_refill = now;
        b->next = rl->buckets[idx];
        rl->buckets[idx] = b;
    }

    b->last_refill = now;

    if (out_status) {
        out_status->limit = rl->points;
        out_status->duration_seconds = rl->duration_seconds;
    }

    if (b->tokens < (double)cost) {
        /* Seconds until enough tokens are available for this request. */
        double wait = ((double)cost - b->tokens) / refill_rate;
        if (wait < 1.0) wait = 1.0;
        unsigned int wait_s = (unsigned int)(wait + 0.5);
        if (out_retry_after) *out_retry_after = wait_s;
        if (out_status) {
            out_status->remaining = (unsigned int)b->tokens;
            out_status->reset_at = (unsigned int)now + wait_s;
        }
        pthread_mutex_unlock(&rl->mutex);
        return WF_ERR_RATE_LIMIT;
    }

    b->tokens -= (double)cost;
    if (out_retry_after) {
        *out_retry_after = 0;
    }
    if (out_status) {
        out_status->remaining = (unsigned int)b->tokens;
        /* Full bucket, nothing pending: report the window itself as when
         * a fresh cycle would complete, rather than "now". */
        double wait = (double)rl->points > b->tokens
                          ? ((double)rl->points - b->tokens) / refill_rate
                          : (double)rl->duration_seconds;
        out_status->reset_at = (unsigned int)now + (unsigned int)(wait + 0.5);
    }
    pthread_mutex_unlock(&rl->mutex);
    return WF_OK;
}

wf_status wf_rate_limiter_consume(wf_rate_limiter *rl, const char *key,
                                  unsigned int cost,
                                  unsigned int *out_retry_after) {
    return wf_rate_limiter_consume_core(rl, key, cost, out_retry_after, NULL);
}

wf_status wf_rate_limiter_consume_status(wf_rate_limiter *rl, const char *key,
                                         unsigned int cost,
                                         wf_rate_limit_status *out_status) {
    return wf_rate_limiter_consume_core(rl, key, cost, NULL, out_status);
}

/* ------------------------------------------------------------------ */
/* Route entry                                                         */
/* ------------------------------------------------------------------ */
/* Full definition lives in xrpc_server_internal.h, shared with
 * xrpc_server_ws.c. */

typedef struct wf_static_route {
    char *path;
    char *content_type;
    unsigned char *body;
    size_t body_len;
    struct wf_static_route *next;
} wf_static_route;

typedef struct wf_http_route {
    char *method;
    char *path;
    /* When set, `path` matches any request path that starts with it, rather
     * than only an exact equal. Exact routes are always preferred, so a prefix
     * can never shadow one. */
    bool prefix;
    wf_http_route_handler handler;
    void *ctx;
    struct wf_http_route *next;
} wf_http_route;

struct wf_xrpc_response_header {
    char *name;
    char *value;
    struct wf_xrpc_response_header *next;
};

/* ------------------------------------------------------------------ */
/* Owned context list (for PDS repo/blob resolver bundles)             */
/* ------------------------------------------------------------------ */

/*
 * A heap allocation the server owns and releases in wf_xrpc_server_free via
 * `free_fn`. Used by wf_xrpc_server_register_pds_repo(_resolver) and the blob
 * equivalents so the per-request resolver bundle is freed with the server
 * without leaking it to the caller. The bundle frees only itself; the
 * fallback stores / resolver ctx remain caller-owned.
 */
struct wf_owned_ctx {
    void *ptr;
    void (*free_fn)(void *);
    struct wf_owned_ctx *next;
};

/* ------------------------------------------------------------------ */
/* Server struct                                                       */
/* ------------------------------------------------------------------ */
/* Full definition lives in xrpc_server_internal.h, shared with
 * xrpc_server_ws.c. */

/* Apply the server's CORS policy to an outgoing MHD response (no-op when
 * CORS is disabled). Falls back to "*" when no origin was configured.
 *
 * Allow-Headers on a preflight echoes the browser's requested headers, the
 * same behaviour the reference PDS gets from the `cors` middleware. That lets
 * clients send any atproto header (atproto-proxy, atproto-accept-labelers,
 * X-Bsky-*) without the server maintaining the full set; a fixed list is only
 * the fallback for non-preflight responses. */
static void wf_server_apply_cors(wf_xrpc_server *server,
                                 struct MHD_Connection *conn,
                                 struct MHD_Response *resp) {
    const char *req_headers;
    if (!server) {
        return;
    }
    /* cors_enabled/cors_origin are written under routes_mutex by
     * wf_xrpc_server_set_cors, including a free() of the old cors_origin on
     * every call -- reading them here without the same lock let a request
     * thread mid-MHD_add_response_header (still holding the raw pointer)
     * race a concurrent set_cors call that had already freed it. Snapshot
     * under the lock and use the local copy instead. */
    pthread_mutex_lock(&server->routes_mutex);
    bool enabled = server->cors_enabled;
    char *origin_copy =
        server->cors_origin ? strdup(server->cors_origin) : NULL;
    pthread_mutex_unlock(&server->routes_mutex);
    if (!enabled) {
        free(origin_copy);
        return;
    }
    const char *origin = origin_copy ? origin_copy : "*";
    MHD_add_response_header(resp, "Access-Control-Allow-Origin", origin);
    req_headers = MHD_lookup_connection_value(conn, MHD_HEADER_KIND,
                                              "Access-Control-Request-Headers");
    MHD_add_response_header(resp, "Access-Control-Allow-Headers",
                            req_headers && req_headers[0]
                                ? req_headers
                                : "Authorization, Content-Type, DPoP, Accept, "
                                  "atproto-proxy, atproto-accept-labelers, "
                                  "X-Bsky-Content-Checksum, "
                                  "X-Bsky-Post-Verification");
    MHD_add_response_header(resp, "Access-Control-Allow-Methods",
                            "GET, POST, OPTIONS");
    MHD_add_response_header(resp, "Access-Control-Expose-Headers",
                            "Content-Type, Retry-After, RateLimit-Limit, "
                            "RateLimit-Reset, RateLimit-Remaining, "
                            "RateLimit-Policy");
    free(origin_copy);
}

/* ------------------------------------------------------------------ */
/* Server-Sent Events (SSE) streaming                                  */
/* ------------------------------------------------------------------ */

/** A buffered chunk of bytes queued for the SSE connection. */
typedef struct wf_sse_chunk {
    char *data;
    size_t len;
    size_t off; /* bytes already copied out */
    struct wf_sse_chunk *next;
} wf_sse_chunk;

struct wf_xrpc_sse_stream {
    struct MHD_Connection *conn;     /* owning MHD connection */
    wf_xrpc_server *server;          /* back-pointer for teardown */
    char *nsid;                      /* route NSID (for diagnostics) */
    pthread_mutex_t mutex;           /* guards chunks / closed / started */
    wf_sse_chunk *chunks;            /* pending output, head */
    wf_sse_chunk *chunks_tail;       /* pending output, tail */
    bool closed;                     /* end-of-stream requested */
    bool started;                    /* at least one frame queued */
    struct wf_xrpc_sse_stream *next; /* global list in server */
};

/** Fallback definitions for libmicrohttpd versions lacking these macros. */
#ifndef MHD_CONTENT_READER_END_OF_STREAM
#define MHD_CONTENT_READER_END_OF_STREAM ((ssize_t) - 1)
#endif

/** Append a byte range to the stream's pending queue. Caller holds mutex. */
static wf_status wf_sse_append_locked(wf_xrpc_sse_stream *s, const char *data,
                                      size_t len) {
    wf_sse_chunk *c;
    if (len == 0) {
        return WF_OK;
    }
    c = (wf_sse_chunk *)calloc(1, sizeof(*c));
    if (!c) {
        return WF_ERR_ALLOC;
    }
    c->data = (char *)malloc(len);
    if (!c->data) {
        free(c);
        return WF_ERR_ALLOC;
    }
    memcpy(c->data, data, len);
    c->len = len;
    c->off = 0;
    if (s->chunks_tail) {
        s->chunks_tail->next = c;
    } else {
        s->chunks = c;
    }
    s->chunks_tail = c;
    return WF_OK;
}

/** Copy up to `max` pending bytes into `buf`. Caller holds mutex. */
static size_t wf_sse_drain_locked(wf_xrpc_sse_stream *s, char *buf,
                                  size_t max) {
    size_t wrote = 0;
    while (s->chunks && wrote < max) {
        wf_sse_chunk *c = s->chunks;
        size_t avail = c->len - c->off;
        size_t take = max - wrote;
        if (take > avail) {
            take = avail;
        }
        memcpy(buf + wrote, c->data + c->off, take);
        wrote += take;
        c->off += take;
        if (c->off >= c->len) {
            s->chunks = c->next;
            if (s->chunks_tail == c) {
                s->chunks_tail = NULL;
            }
            free(c->data);
            free(c);
        }
    }
    return wrote;
}

/** Create an SSE stream bound to a connection. Caller registers it. */
static wf_xrpc_sse_stream *wf_sse_stream_new(wf_xrpc_server *server,
                                             struct MHD_Connection *conn,
                                             const char *nsid) {
    wf_xrpc_sse_stream *s;
    s = (wf_xrpc_sse_stream *)calloc(1, sizeof(*s));
    if (!s) {
        return NULL;
    }
    s->server = server;
    s->conn = conn;
    s->nsid = nsid ? strdup(nsid) : NULL;
    if (nsid && !s->nsid) {
        free(s);
        return NULL;
    }
    if (pthread_mutex_init(&s->mutex, NULL) != 0) {
        free(s->nsid);
        free(s);
        return NULL;
    }
    return s;
}

/** MHD content-reader callback: feed buffered bytes, suspend when empty. */
static ssize_t wf_sse_content_reader(void *cls, uint64_t pos, char *buf,
                                     size_t max) {
    wf_xrpc_sse_stream *s = (wf_xrpc_sse_stream *)cls;
    ssize_t wrote;
    bool closed;
    (void)pos;

    pthread_mutex_lock(&s->mutex);
    wrote = (ssize_t)wf_sse_drain_locked(s, buf, max);
    if (wrote > 0) {
        pthread_mutex_unlock(&s->mutex);
        return wrote;
    }
    closed = s->closed;
    if (!closed) {
        /* No data available: park the connection until resumed. Calling
         * MHD_suspend_connection while holding the stream mutex serialises
         * against wf_xrpc_server_sse_send, which prevents a lost wake-up. */
        MHD_suspend_connection(s->conn);
    }
    pthread_mutex_unlock(&s->mutex);

    if (closed) {
        return MHD_CONTENT_READER_END_OF_STREAM;
    }
    return 0; /* suspended; MHD calls again after MHD_resume_connection */
}

/** MHD content-reader free callback: unlink and release the stream. */
static void wf_sse_stream_free(void *cls) {
    wf_xrpc_sse_stream *s = (wf_xrpc_sse_stream *)cls;
    wf_xrpc_server *server = s->server;

    if (server) {
        pthread_mutex_lock(&server->sse_mutex);
        wf_xrpc_sse_stream **pp = &server->sse_streams;
        while (*pp) {
            if (*pp == s) {
                *pp = s->next;
                break;
            }
            pp = &(*pp)->next;
        }
        pthread_mutex_unlock(&server->sse_mutex);
    }

    while (s->chunks) {
        wf_sse_chunk *nx = s->chunks->next;
        free(s->chunks->data);
        free(s->chunks);
        s->chunks = nx;
    }
    free(s->nsid);
    pthread_mutex_destroy(&s->mutex);
    free(s);
}

/** Register a freshly created stream in the server's open-SSE list. */
static void wf_sse_register(wf_xrpc_server *server, wf_xrpc_sse_stream *s) {
    pthread_mutex_lock(&server->sse_mutex);
    s->next = server->sse_streams;
    server->sse_streams = s;
    pthread_mutex_unlock(&server->sse_mutex);
}

wf_status wf_xrpc_server_sse_send(wf_xrpc_sse_stream *stream, const char *event,
                                  const char *data) {
    wf_xrpc_sse_stream *s = stream;
    char *frame = NULL;
    size_t frame_cap = 0, frame_len = 0;
    wf_status rc = WF_OK;

    /* A closed or invalid stream cannot send. */
    if (!s || s->closed) return WF_ERR_INVALID_ARG;
    if (!data) {
        data = "";
    }

    /* Optional "event:" line. */
    if (event && event[0] != '\0') {
        size_t need = strlen("event: ") + strlen(event) + strlen("\n");
        if (frame_len + need + 1 > frame_cap) {
            char *tmp = (char *)realloc(frame, frame_len + need + 1);
            if (!tmp) {
                rc = WF_ERR_ALLOC;
                goto out;
            }
            frame = tmp;
            frame_cap = frame_len + need + 1;
        }
        frame_len += (size_t)snprintf(frame + frame_len, frame_cap - frame_len,
                                      "event: %s\n", event);
    }

    /* "data:" lines — one per newline in the payload. */
    {
        const char *p = data;
        const char *line = data;
        while (1) {
            const char *nl = strchr(p, '\n');
            size_t llen = nl ? (size_t)(nl - line) : strlen(line);
            size_t need = strlen("data: ") + llen + strlen("\n");
            if (frame_len + need + 1 > frame_cap) {
                char *tmp = (char *)realloc(frame, frame_len + need + 16);
                if (!tmp) {
                    rc = WF_ERR_ALLOC;
                    goto out;
                }
                frame = tmp;
                frame_cap = frame_len + need + 16;
            }
            frame_len +=
                (size_t)snprintf(frame + frame_len, frame_cap - frame_len,
                                 "data: %.*s\n", (int)llen, line);
            if (!nl) {
                break;
            }
            p = nl + 1;
            line = p;
        }
    }

    /* Trailing blank line terminates the event. */
    {
        size_t need = strlen("\n");
        if (frame_len + need + 1 > frame_cap) {
            char *tmp = (char *)realloc(frame, frame_len + need + 1);
            if (!tmp) {
                rc = WF_ERR_ALLOC;
                goto out;
            }
            frame = tmp;
            frame_cap = frame_len + need + 1;
        }
        frame_len +=
            (size_t)snprintf(frame + frame_len, frame_cap - frame_len, "\n");
    }

    pthread_mutex_lock(&s->mutex);
    rc = wf_sse_append_locked(s, frame, frame_len);
    if (rc == WF_OK) {
        s->started = true;
    }
    pthread_mutex_unlock(&s->mutex);

    if (rc == WF_OK) {
        MHD_resume_connection(s->conn);
    }

out:
    free(frame);
    return rc;
}

wf_status wf_xrpc_server_sse_send_raw(wf_xrpc_sse_stream *stream,
                                      const char *frame, size_t len) {
    wf_xrpc_sse_stream *s = stream;
    wf_status rc;
    /* A closed/invalid stream or a NULL frame cannot send. */
    if (!s || s->closed || !frame) return WF_ERR_INVALID_ARG;
    pthread_mutex_lock(&s->mutex);
    rc = wf_sse_append_locked(s, frame, len);
    if (rc == WF_OK) {
        s->started = true;
    }
    pthread_mutex_unlock(&s->mutex);
    if (rc == WF_OK) {
        MHD_resume_connection(s->conn);
    }
    return rc;
}

wf_status wf_xrpc_server_sse_close(wf_xrpc_sse_stream *stream) {
    wf_xrpc_sse_stream *s = stream;
    /* Already closed or invalid. */
    if (!s || s->closed) return WF_ERR_INVALID_ARG;
    pthread_mutex_lock(&s->mutex);
    s->closed = true;
    pthread_mutex_unlock(&s->mutex);
    MHD_resume_connection(s->conn);
    return WF_OK;
}

/* ------------------------------------------------------------------ */
/* Response helpers                                                     */
/* ------------------------------------------------------------------ */

void wf_xrpc_response_set_body(wf_xrpc_response *resp, const char *body,
                               size_t body_len) {
    if (!resp) {
        return;
    }
    free(resp->body);
    if (body && body_len > 0) {
        resp->body = (char *)malloc(body_len + 1);
        if (resp->body) {
            memcpy(resp->body, body, body_len);
            resp->body[body_len] = '\0';
            resp->body_len = body_len;
        }
    } else {
        resp->body = NULL;
        resp->body_len = 0;
    }
}

void wf_xrpc_response_set_error(wf_xrpc_response *resp, int http_status,
                                const char *error, const char *message) {
    cJSON *obj;
    char *json;

    if (!resp) {
        return;
    }
    free(resp->body);
    resp->body = NULL;
    resp->body_len = 0;
    resp->http_status = http_status;

    obj = cJSON_CreateObject();
    if (!obj) {
        return;
    }
    if (error && error[0] != '\0') {
        cJSON_AddStringToObject(obj, "error", error);
    }
    if (message && message[0] != '\0') {
        cJSON_AddStringToObject(obj, "message", message);
    }
    json = cJSON_PrintUnformatted(obj);
    cJSON_Delete(obj);
    if (json) {
        resp->body = json;
        resp->body_len = strlen(json);
    }
}

void wf_xrpc_response_set_error_body(wf_xrpc_response *resp, int http_status,
                                     const char *body, size_t body_len) {
    if (!resp) {
        return;
    }
    free(resp->body);
    resp->http_status = http_status;
    wf_xrpc_response_set_body(resp, body, body_len);
}

void wf_xrpc_response_set_content_type(wf_xrpc_response *resp,
                                       const char *content_type) {
    if (!resp) {
        return;
    }
    free(resp->content_type);
    resp->content_type = content_type ? strdup(content_type) : NULL;
}

wf_status wf_xrpc_response_add_header(wf_xrpc_response *resp, const char *name,
                                      const char *value) {
    if (!resp || !name || !name[0] || !value || strchr(name, ':') ||
        strchr(name, '\r') || strchr(name, '\n') || strchr(value, '\r') ||
        strchr(value, '\n'))
        return WF_ERR_INVALID_ARG;
    wf_xrpc_response_header *header = calloc(1, sizeof(*header));
    if (!header) return WF_ERR_ALLOC;
    header->name = strdup(name);
    header->value = strdup(value);
    if (!header->name || !header->value) {
        free(header->name);
        free(header->value);
        free(header);
        return WF_ERR_ALLOC;
    }
    header->next = resp->headers;
    resp->headers = header;
    return WF_OK;
}

static void wf_xrpc_response_clear(wf_xrpc_response *response) {
    if (!response) return;
    free(response->body);
    free(response->content_type);
    while (response->headers) {
        wf_xrpc_response_header *next = response->headers->next;
        free(response->headers->name);
        free(response->headers->value);
        free(response->headers);
        response->headers = next;
    }
    *response = (wf_xrpc_response)WF_XRPC_RESPONSE_INIT;
}

static void wf_stream_request_free(wf_stream_request_ctx *stream) {
    if (!stream) return;
    if (stream->stream_ctx && stream->route &&
        stream->route->handler.streaming.cleanup) {
        stream->route->handler.streaming.cleanup(
            stream->route->ctx, stream->stream_ctx, stream->finished);
    }
    wf_xrpc_response_clear(&stream->response);
    cJSON_Delete(stream->params);
    free(stream->raw_query);
    free(stream->authed_subject);
    if (stream->atproto_headers) {
        for (size_t i = 0; i < stream->atproto_headers_count; i++) {
            free(stream->atproto_headers[i].name);
            free(stream->atproto_headers[i].value);
        }
        free(stream->atproto_headers);
    }
    free(stream->nsid);
    free(stream->path);
    stream->magic = 0;
    free(stream);
}

static void
wf_server_mhd_completed(void *cls, struct MHD_Connection *connection,
                        void **con_cls,
                        enum MHD_RequestTerminationCode termination_code) {
    (void)cls;
    (void)connection;
    (void)termination_code;
    if (!con_cls || !*con_cls || *con_cls == (void *)1) return;

    uint32_t magic = *(const uint32_t *)*con_cls;
    if (magic == WF_POST_BUF_MAGIC) {
        post_buf *buffer = *con_cls;
        free(buffer->data);
        free(buffer);
    } else if (magic == WF_STREAM_CTX_MAGIC) {
        wf_stream_request_free(*con_cls);
    }
    *con_cls = NULL;
}

/* ------------------------------------------------------------------ */
/* URL parsing — extract NSID from /xrpc/<nsid>                       */
/* ------------------------------------------------------------------ */
static char *wf_server_extract_nsid(const char *url) {
    const char prefix[] = "/xrpc/";
    size_t prefix_len = sizeof(prefix) - 1;
    const char *start;
    const char *end;
    size_t len;

    if (!url) {
        return NULL;
    }
    if (strncmp(url, prefix, prefix_len) != 0) {
        return NULL;
    }
    start = url + prefix_len;
    end = strchr(start, '?');
    if (!end) {
        end = strchr(start, '#');
    }
    if (!end) {
        end = start + strlen(start);
    }
    len = (size_t)(end - start);
    if (len == 0) {
        return NULL;
    }
    char *nsid = (char *)malloc(len + 1);
    if (!nsid) {
        return NULL;
    }
    memcpy(nsid, start, len);
    nsid[len] = '\0';
    return nsid;
}

/* ------------------------------------------------------------------ */
/* Query string parsing — build cJSON object from MHD GET arguments   */
/* ------------------------------------------------------------------ */
struct qs_ctx {
    cJSON *obj;
};

static enum MHD_Result wf_server_qs_iter(void *cls, enum MHD_ValueKind kind,
                                         const char *key, const char *value) {
    (void)kind;
    struct qs_ctx *ctx = (struct qs_ctx *)cls;
    if (key && value) {
        cJSON_AddStringToObject(ctx->obj, key, value);
    }
    return MHD_YES;
}

static enum MHD_Result wf_server_qs_build_iter(void *cls,
                                               enum MHD_ValueKind kind,
                                               const char *key,
                                               const char *value) {
    (void)kind;
    struct qs_build_ctx {
        char *buf;
        size_t len;
        size_t cap;
    } *c = (struct qs_build_ctx *)cls;
    size_t needed = (key ? strlen(key) : 0) + (value ? strlen(value) : 0) + 2;
    if (c->len > 0) needed++;
    if (c->len + needed + 1 > c->cap) {
        size_t newcap = (c->cap + needed) * 2;
        char *grown = realloc(c->buf, newcap);
        if (!grown) return MHD_NO;
        c->buf = grown;
        c->cap = newcap;
    }
    if (c->len > 0) c->buf[c->len++] = '&';
    if (key) {
        strcpy(c->buf + c->len, key);
        c->len += strlen(key);
    }
    c->buf[c->len++] = '=';
    if (value) {
        strcpy(c->buf + c->len, value);
        c->len += strlen(value);
    }
    return MHD_YES;
}

static char *wf_server_build_raw_query(struct MHD_Connection *conn) {
    struct qs_build_ctx {
        char *buf;
        size_t len;
        size_t cap;
    } ctx = {0};
    MHD_get_connection_values(conn, MHD_GET_ARGUMENT_KIND,
                              &wf_server_qs_build_iter, &ctx);
    return ctx.buf;
}

static cJSON *wf_server_get_query_params(struct MHD_Connection *conn) {
    struct qs_ctx ctx;
    ctx.obj = cJSON_CreateObject();
    if (!ctx.obj) {
        return NULL;
    }
    MHD_get_connection_values(conn, MHD_GET_ARGUMENT_KIND, &wf_server_qs_iter,
                              &ctx);
    if (cJSON_GetArraySize(ctx.obj) == 0) {
        cJSON_Delete(ctx.obj);
        return NULL;
    }
    return ctx.obj;
}

/* ------------------------------------------------------------------ */
/* x-atproto-* request headers (AppView proxy forwarding)              */
/* ------------------------------------------------------------------ */
/* MHD iterator: append every header whose name begins (case-insensitively)
 * with "x-atproto-" to a growable array of wf_xrpc_request_header pairs. The
 * reference PDS's pipethrough forwards these verbatim to the upstream
 * (getAtprotoPassthroughHeaders), so the proxy needs them on the request. */
static enum MHD_Result wf_server_atproto_hdr_iter(void *cls,
                                                  enum MHD_ValueKind kind,
                                                  const char *key,
                                                  const char *value) {
    struct {
        wf_xrpc_request_header *arr;
        size_t count;
        size_t cap;
        int failed;
    } *ctx = cls;
    (void)kind;
    if (!key || !value) return MHD_YES;
    static const char prefix[] = "x-atproto-";
    if (strncasecmp(key, prefix, sizeof(prefix) - 1) != 0) return MHD_YES;
    if (ctx->count == ctx->cap) {
        size_t newcap = ctx->cap ? ctx->cap * 2 : 4;
        wf_xrpc_request_header *grown =
            realloc(ctx->arr, newcap * sizeof(*ctx->arr));
        if (!grown) {
            ctx->failed = 1;
            return MHD_NO;
        }
        ctx->arr = grown;
        ctx->cap = newcap;
    }
    wf_xrpc_request_header *h = &ctx->arr[ctx->count];
    h->name = strdup(key);
    h->value = strdup(value);
    if (!h->name || !h->value) {
        free(h->name);
        free(h->value);
        ctx->failed = 1;
        return MHD_NO;
    }
    ctx->count++;
    return MHD_YES;
}

static void wf_server_request_headers_free(wf_xrpc_request *req) {
    if (!req || !req->atproto_headers) return;
    for (size_t i = 0; i < req->atproto_headers_count; i++) {
        free(req->atproto_headers[i].name);
        free(req->atproto_headers[i].value);
    }
    free(req->atproto_headers);
    req->atproto_headers = NULL;
    req->atproto_headers_count = 0;
}

/* Populate the proxy-forwarding request-header fields (the common ones plus
 * the x-atproto-* snapshot) from the MHD connection. All values are owned by
 * the request (either MHD-lifetime borrowed pointers for the named fields, or
 * the caller-owned atproto_headers array) and are valid only during the
 * handler; the array is freed in request cleanup. */
static void wf_server_populate_request_headers(wf_xrpc_request *req,
                                               struct MHD_Connection *conn) {
    if (!req || !conn) return;
    req->accept_language =
        MHD_lookup_connection_value(conn, MHD_HEADER_KIND, "Accept-Language");
    req->accept_encoding =
        MHD_lookup_connection_value(conn, MHD_HEADER_KIND, "Accept-Encoding");
    req->atproto_accept_labelers = MHD_lookup_connection_value(
        conn, MHD_HEADER_KIND, "atproto-accept-labelers");
    req->x_bsky_topics =
        MHD_lookup_connection_value(conn, MHD_HEADER_KIND, "X-Bsky-Topics");
    struct {
        wf_xrpc_request_header *arr;
        size_t count;
        size_t cap;
        int failed;
    } hdr_ctx = {0};
    MHD_get_connection_values(conn, MHD_HEADER_KIND,
                              &wf_server_atproto_hdr_iter, &hdr_ctx);
    if (!hdr_ctx.failed) {
        req->atproto_headers = hdr_ctx.arr;
        req->atproto_headers_count = hdr_ctx.count;
    }
}

/* ------------------------------------------------------------------ */
/* Route lookup                                                        */
/* ------------------------------------------------------------------ */
/* Internal variants: assume routes_mutex is already held by the
 * caller. Public wrappers (below) lock and delegate. The route
 * registration functions also lock once and call these directly, so
 * they do not deadlock on a recursive lookup. */
static wf_route *wf_server_find_route_locked(const wf_xrpc_server *server,
                                             const char *nsid,
                                             wf_route_kind kind) {
    for (wf_route *r = server->routes; r; r = r->next) {
        if (r->kind == kind && strcmp(r->nsid, nsid) == 0) {
            return r;
        }
    }
    return NULL;
}

static wf_static_route *
wf_server_find_static_route_locked(const wf_xrpc_server *server,
                                   const char *path) {
    for (wf_static_route *route = server->static_routes; route;
         route = route->next)
        if (strcmp(route->path, path) == 0) return route;
    return NULL;
}

static wf_http_route *
wf_server_find_http_route_locked(const wf_xrpc_server *server,
                                 const char *method, const char *path) {
    wf_http_route *best_prefix = NULL;
    size_t best_len = 0;
    for (wf_http_route *route = server->http_routes; route;
         route = route->next) {
        if (strcmp(route->method, method) != 0) continue;
        if (!route->prefix) {
            if (strcmp(route->path, path) == 0) return route;
            continue;
        }
        /* Longest prefix wins, so nested prefixes stay predictable. */
        size_t len = strlen(route->path);
        if (strncmp(route->path, path, len) == 0 && len > best_len) {
            best_prefix = route;
            best_len = len;
        }
    }
    return best_prefix;
}

static bool wf_server_has_http_path_locked(const wf_xrpc_server *server,
                                           const char *path) {
    for (wf_http_route *route = server->http_routes; route; route = route->next)
        if (strcmp(route->path, path) == 0) return true;
    return false;
}

/* Public wrappers: lock routes_mutex around the _locked lookup so
 * concurrent registration from another thread is safe. */
static wf_route *wf_server_find_route(wf_xrpc_server *server, const char *nsid,
                                      wf_route_kind kind) {
    if (!server || !nsid) return NULL;
    pthread_mutex_lock(&server->routes_mutex);
    wf_route *r = wf_server_find_route_locked(server, nsid, kind);
    pthread_mutex_unlock(&server->routes_mutex);
    return r;
}

static wf_static_route *wf_server_find_static_route(wf_xrpc_server *server,
                                                    const char *path) {
    if (!server || !path) return NULL;
    pthread_mutex_lock(&server->routes_mutex);
    wf_static_route *r = wf_server_find_static_route_locked(server, path);
    pthread_mutex_unlock(&server->routes_mutex);
    return r;
}

static wf_http_route *wf_server_find_http_route(wf_xrpc_server *server,
                                                const char *method,
                                                const char *path) {
    if (!server || !method || !path) return NULL;
    pthread_mutex_lock(&server->routes_mutex);
    wf_http_route *r = wf_server_find_http_route_locked(server, method, path);
    pthread_mutex_unlock(&server->routes_mutex);
    return r;
}

static bool wf_server_has_http_path(wf_xrpc_server *server, const char *path) {
    if (!server || !path) return false;
    pthread_mutex_lock(&server->routes_mutex);
    bool found = wf_server_has_http_path_locked(server, path);
    pthread_mutex_unlock(&server->routes_mutex);
    return found;
}

/* ------------------------------------------------------------------ */
/* MHD request handler                                                  */
/* ------------------------------------------------------------------ */

/* Forward declaration — defined later (CORS preflight). */
static enum MHD_Result
wf_server_mhd_options(void *cls, struct MHD_Connection *conn, const char *url,
                      const char *method, const char *version,
                      const char *upload_data, size_t *upload_data_size,
                      void **con_cls);

/* Report a finished request to the observer, if one is installed. Called
 * from every path that decides a status, the rate limiter's 429 included —
 * a refusal the caller never sees counted is the one an operator most needs
 * to see. */
static void wf_server_observe(wf_xrpc_server *server, const char *nsid,
                              const char *path, const char *method,
                              unsigned int status) {
    if (server && server->observer)
        server->observer(server->observer_ctx, nsid, path, method, status);
}

/* Free every header already added to a response, so a failed finalizer
 * leaves none behind. */
static void wf_xrpc_response_drop_headers(wf_xrpc_response *resp) {
    while (resp->headers) {
        wf_xrpc_response_header *next = resp->headers->next;
        free(resp->headers->name);
        free(resp->headers->value);
        free(resp->headers);
        resp->headers = next;
    }
}

/* Write the RateLimit-* headers for a response that passed (or was refused
 * by) a rate limiter. */
static wf_status wf_server_add_rate_headers(wf_xrpc_response *resp) {
    char value[32];
    const wf_rate_limit_status *st = &resp->rate_status;
    snprintf(value, sizeof(value), "%u", st->limit);
    if (wf_xrpc_response_add_header(resp, "RateLimit-Limit", value) != WF_OK)
        return WF_ERR_ALLOC;
    snprintf(value, sizeof(value), "%u", st->remaining);
    if (wf_xrpc_response_add_header(resp, "RateLimit-Remaining", value) !=
        WF_OK)
        return WF_ERR_ALLOC;
    snprintf(value, sizeof(value), "%u", st->reset_at);
    if (wf_xrpc_response_add_header(resp, "RateLimit-Reset", value) != WF_OK)
        return WF_ERR_ALLOC;
    snprintf(value, sizeof(value), "%u;w=%u", st->limit, st->duration_seconds);
    if (wf_xrpc_response_add_header(resp, "RateLimit-Policy", value) != WF_OK)
        return WF_ERR_ALLOC;
    return WF_OK;
}

/* Give the response finalizer its one look at a response about to be sent.
 * The rate-limit headers are written first, so a finalizer sees them. A
 * failure, from either step, replaces the response with a 500 and no
 * headers, so a partial header set is never emitted. */
static void wf_server_finalize(wf_xrpc_server *server, const char *nsid,
                               const char *path, const char *method,
                               wf_xrpc_response *resp) {
    if (!server || !resp) return;
    wf_status st = WF_OK;
    if (resp->has_rate_status) st = wf_server_add_rate_headers(resp);
    if (st == WF_OK && server->finalizer)
        st = server->finalizer(server->finalizer_ctx, nsid, path, method, resp);
    if (st == WF_OK) return;
    wf_xrpc_response_drop_headers(resp);
    wf_xrpc_response_set_error(resp, 500, "InternalServerError",
                               "Response finalizer failed");
}

/* Response gzip (wf_xrpc_server_set_gzip). */
#ifdef HAVE_ZLIB

#define WF_GZIP_MIN_BYTES 1024
/* Above this a body is compressed as it is sent. zlib's state is about this
 * size and lasts as long as the client takes to read, so a smaller body costs
 * less to compress in one go. */
#define WF_GZIP_STREAM_BYTES (256 * 1024)
#define WF_GZIP_BLOCK_BYTES (32 * 1024)

/* A response being compressed as MHD asks for it. */
typedef struct wf_gzip_stream {
    z_stream z;
    char *body; /* owned; z reads from it */
    int done;
} wf_gzip_stream;

static ssize_t wf_gzip_stream_read(void *cls, uint64_t pos, char *buf,
                                   size_t max) {
    wf_gzip_stream *s = cls;
    (void)pos;
    if (s->done) return MHD_CONTENT_READER_END_OF_STREAM;
    if (max > UINT_MAX) max = UINT_MAX;
    s->z.next_out = (unsigned char *)buf;
    s->z.avail_out = (uInt)max;
    int rc = deflate(&s->z, Z_FINISH);
    if (rc == Z_STREAM_END)
        s->done = 1;
    else if (rc != Z_OK)
        return MHD_CONTENT_READER_END_WITH_ERROR;
    size_t n = max - s->z.avail_out;
    /* deflate ends its stream with a trailer, so it never ends on nothing. */
    return n ? (ssize_t)n : MHD_CONTENT_READER_END_WITH_ERROR;
}

static void wf_gzip_stream_free(void *cls) {
    wf_gzip_stream *s = cls;
    deflateEnd(&s->z);
    free(s->body);
    free(s);
}

/* Whether an Accept-Encoding value takes gzip: gzip or x-gzip by name, or "*",
 * in each case with a q above zero. A named entry overrides "*". */
static bool wf_server_accepts_gzip(const char *header) {
    int named = -1, any = -1;
    while (header && *header) {
        header += strspn(header, " \t,");
        size_t len = strcspn(header, ",");
        size_t token = strcspn(header, " \t;,");
        int ok = 1;
        const char *q = memchr(header, ';', len);
        if (q) {
            q += 1 + strspn(q + 1, " \t");
            if ((*q == 'q' || *q == 'Q') && q[1] == '=')
                ok = strtod(q + 2, NULL) > 0.0;
        }
        if ((token == 4 && strncasecmp(header, "gzip", 4) == 0) ||
            (token == 6 && strncasecmp(header, "x-gzip", 6) == 0))
            named = ok;
        else if (token == 1 && *header == '*')
            any = ok;
        header += len;
    }
    return named >= 0 ? named == 1 : any == 1;
}

/* A strong ETag names one exact sequence of bytes, which the gzipped body is
 * not, so mark the handler's tag weak. A weak tag is still true of the identity
 * body, should compressing fail after this. */
static int wf_server_weaken_etag(wf_xrpc_response *response) {
    for (wf_xrpc_response_header *h = response->headers; h; h = h->next) {
        if (strcasecmp(h->name, "ETag") != 0 || strncmp(h->value, "W/", 2) == 0)
            continue;
        size_t len = strlen(h->value);
        char *weak = malloc(len + 3);
        if (!weak) return 0;
        memcpy(weak, "W/", 2);
        memcpy(weak + 2, h->value, len + 1);
        free(h->value);
        h->value = weak;
    }
    return 1;
}

/* 15 window bits, plus 16 for a gzip wrapper. */
static int wf_server_deflate_init(z_stream *z) {
    return deflateInit2(z, Z_DEFAULT_COMPRESSION, Z_DEFLATED, 15 + 16, 8,
                        Z_DEFAULT_STRATEGY) == Z_OK;
}

/* Say the body is gzipped, once nothing else can stop it being. */
static int wf_server_mark_gzip(wf_xrpc_response *response) {
    return wf_server_weaken_etag(response) &&
           wf_xrpc_response_add_header(response, "Content-Encoding", "gzip") ==
               WF_OK;
}

/* Take over a large body, to be compressed as it is sent. NULL, with the body
 * left alone, if it cannot be set up. */
static wf_gzip_stream *wf_server_gzip_stream(wf_xrpc_response *response) {
    wf_gzip_stream *s = calloc(1, sizeof(*s));
    if (!s) return NULL;
    if (!wf_server_deflate_init(&s->z)) {
        free(s);
        return NULL;
    }
    if (!wf_server_mark_gzip(response)) {
        wf_gzip_stream_free(s);
        return NULL;
    }
    s->body = response->body;
    s->z.next_in = (unsigned char *)s->body;
    s->z.avail_in = (uInt)response->body_len;
    response->body = NULL;
    response->body_len = 0;
    return s;
}

/* Gzip the body when it should be: a small one in place, a large one by
 * returning a stream that now owns it. Any failure leaves the identity body,
 * which is always a valid answer. */
static wf_gzip_stream *wf_server_gzip(const wf_xrpc_server *server,
                                      struct MHD_Connection *conn,
                                      wf_xrpc_response *response) {
    if (!server->gzip || response->http_status != 200 || !response->body ||
        response->body_len == 0 || response->body_len > UINT_MAX / 2)
        return NULL;

    const char *type =
        response->content_type ? response->content_type : "application/json";
    bool car = strncasecmp(type, "application/vnd.ipld.car", 24) == 0;
    bool text = strncasecmp(type, "application/json", 16) == 0 ||
                strncasecmp(type, "text/", 5) == 0;
    if (!car && !text) return NULL;

    for (const wf_xrpc_response_header *h = response->headers; h; h = h->next)
        if (strcasecmp(h->name, "Content-Encoding") == 0 ||
            strcasecmp(h->name, "Content-Range") == 0 ||
            strcasecmp(h->name, "Content-Digest") == 0)
            return NULL;

    if (!car && response->body_len < WF_GZIP_MIN_BYTES) return NULL;
    if (wf_xrpc_response_add_header(response, "Vary", "Accept-Encoding") !=
        WF_OK)
        return NULL;
    if (!wf_server_accepts_gzip(MHD_lookup_connection_value(
            conn, MHD_HEADER_KIND, "Accept-Encoding")))
        return NULL;

    if (response->body_len > WF_GZIP_STREAM_BYTES)
        return wf_server_gzip_stream(response);

    z_stream z = {0};
    if (!wf_server_deflate_init(&z)) return NULL;
    uLong bound = deflateBound(&z, (uLong)response->body_len);
    unsigned char *packed = malloc(bound);
    if (packed) {
        z.next_in = (unsigned char *)response->body;
        z.avail_in = (uInt)response->body_len;
        z.next_out = packed;
        z.avail_out = (uInt)bound;
        if (deflate(&z, Z_FINISH) == Z_STREAM_END &&
            wf_server_mark_gzip(response)) {
            free(response->body);
            response->body = (char *)packed;
            response->body_len = z.total_out;
            packed = NULL;
        }
        free(packed);
    }
    deflateEnd(&z);
    return NULL;
}
#endif

/* Turn a finished response into MHD's, gzipped where `gzip` allows it. Takes
 * the body. NULL if MHD cannot make one. */
static struct MHD_Response *wf_server_body(const wf_xrpc_server *server,
                                           struct MHD_Connection *conn,
                                           wf_xrpc_response *response,
                                           bool gzip) {
    struct MHD_Response *out;
#ifdef HAVE_ZLIB
    wf_gzip_stream *stream =
        gzip ? wf_server_gzip(server, conn, response) : NULL;
    if (stream) {
        out = MHD_create_response_from_callback(
            MHD_SIZE_UNKNOWN, WF_GZIP_BLOCK_BYTES, wf_gzip_stream_read, stream,
            wf_gzip_stream_free);
        if (!out) wf_gzip_stream_free(stream);
        return out;
    }
#else
    (void)server;
    (void)conn;
    (void)gzip;
#endif
    if (!response->body) {
        response->body = strdup("");
        response->body_len = 0;
    }
    out = MHD_create_response_from_buffer(response->body_len, response->body,
                                          MHD_RESPMEM_MUST_FREE);
    /* MHD owns it now; on failure it is still ours to clear. */
    if (out) response->body = NULL;
    return out;
}

wf_status wf_xrpc_server_set_gzip(wf_xrpc_server *server, int enabled) {
    if (!server) return WF_ERR_INVALID_ARG;
#ifndef HAVE_ZLIB
    if (enabled) return WF_ERR_UNSUPPORTED;
#endif
    server->gzip = enabled != 0;
    return WF_OK;
}

/* Extract the client's address into `out` ("unknown" if it cannot be
 * determined). Shared by the built-in rate limiter and wf_xrpc_request's
 * client_ip, which previously duplicated this dance independently.
 *
 * When `server->trusted_client_ip_header` is set, that header's value is
 * used in preference to the raw socket peer -- see
 * wf_xrpc_server_set_trusted_client_ip_header for the safety requirement
 * this depends on. Only the text up to the first comma is used (some
 * proxies reuse comma-separated-list headers even for single-hop values),
 * trimmed of surrounding whitespace. Falls back to the socket peer if the
 * header is absent, empty, or blank. */
static void wf_server_client_ip(wf_xrpc_server *server,
                                struct MHD_Connection *conn, char *out,
                                size_t out_len) {
    if (server && server->trusted_client_ip_header) {
        const char *hv = MHD_lookup_connection_value(
            conn, MHD_HEADER_KIND, server->trusted_client_ip_header);
        if (hv && hv[0]) {
            const char *end = strchr(hv, ',');
            size_t len = end ? (size_t)(end - hv) : strlen(hv);
            while (len > 0 && (hv[0] == ' ' || hv[0] == '\t')) {
                hv++;
                len--;
            }
            while (len > 0 && (hv[len - 1] == ' ' || hv[len - 1] == '\t')) {
                len--;
            }
            if (len > 0) {
                size_t n = len < out_len - 1 ? len : out_len - 1;
                memcpy(out, hv, n);
                out[n] = '\0';
                return;
            }
        }
    }

    const union MHD_ConnectionInfo *ci =
        MHD_get_connection_info(conn, MHD_CONNECTION_INFO_CLIENT_ADDRESS);
    if (ci && ci->client_addr) {
        if (ci->client_addr->sa_family == AF_INET) {
            inet_ntop(AF_INET,
                      &((struct sockaddr_in *)ci->client_addr)->sin_addr, out,
                      out_len);
            return;
#if !defined(WOLFRAM_WIIU)
        } else if (ci->client_addr->sa_family == AF_INET6) {
            inet_ntop(AF_INET6,
                      &((struct sockaddr_in6 *)ci->client_addr)->sin6_addr, out,
                      out_len);
            return;
#endif
        }
    }
    (void)snprintf(out, out_len, "unknown");
}

static void wf_server_content_length(struct MHD_Connection *conn,
                                     wf_xrpc_request *request) {
    const char *value =
        MHD_lookup_connection_value(conn, MHD_HEADER_KIND, "Content-Length");
    if (!value || !value[0]) return;
    char *end = NULL;
    errno = 0;
    unsigned long long parsed = strtoull(value, &end, 10);
    if (errno != 0 || !end || *end != '\0') return;
    request->has_content_length = true;
    request->content_length = (uint64_t)parsed;
}

/* Apply the route/global token bucket to one request. A rejection is expressed
 * through the normal response object so streaming and buffered requests emit
 * exactly the same XRPC body and RateLimit headers. */
static bool wf_server_rate_limit_request(wf_xrpc_server *server,
                                         const char *method, const char *url,
                                         const char *client_ip,
                                         wf_xrpc_response *response) {
    wf_rate_limiter *limiter =
        wf_server_find_route_rate_limiter(server, method, url);
    if (!limiter) limiter = server->rate_limiter;
    if (!limiter) return true;

    wf_rate_limit_status status = {0};
    wf_status admitted =
        wf_rate_limiter_consume_status(limiter, client_ip, 1, &status);
    /* Both outcomes carry the bucket status, so the finalizer writes the
     * RateLimit-* headers on the admitted response and on the 429 alike. */
    response->rate_status = status;
    response->has_rate_status = 1;
    if (admitted == WF_OK) return true;

    time_t now = time(NULL);
    unsigned int retry_after = status.reset_at > (unsigned int)now
                                   ? status.reset_at - (unsigned int)now
                                   : 1;
    char message[128];
    snprintf(message, sizeof(message),
             "Rate limit exceeded. Retry after %u seconds.", retry_after);
    wf_xrpc_response_set_error(response, 429, "RateLimitExceeded", message);

    char value[32];
    snprintf(value, sizeof(value), "%u", retry_after);
    (void)wf_xrpc_response_add_header(response, "Retry-After", value);
    return false;
}

static wf_stream_request_ctx *
wf_stream_request_begin(wf_xrpc_server *server, wf_route *route,
                        struct MHD_Connection *conn, const char *url,
                        const char *nsid) {
    wf_stream_request_ctx *stream = calloc(1, sizeof(*stream));
    if (!stream) return NULL;
    stream->magic = WF_STREAM_CTX_MAGIC;
    stream->server = server;
    stream->route = route;
    stream->response = (wf_xrpc_response)WF_XRPC_RESPONSE_INIT;
    stream->nsid = strdup(nsid);
    stream->path = strdup(url);
    stream->params = wf_server_get_query_params(conn);
    stream->raw_query = wf_server_build_raw_query(conn);
    if (!stream->nsid || !stream->path) {
        wf_stream_request_free(stream);
        return NULL;
    }

#if defined(WOLFRAM_WIIU)
    char client_ip[INET_ADDRSTRLEN];
#else
    char client_ip[INET6_ADDRSTRLEN];
#endif
    wf_server_client_ip(server, conn, client_ip, sizeof(client_ip));
    if (!wf_server_rate_limit_request(server, "POST", url, client_ip,
                                      &stream->response))
        return stream;

    wf_xrpc_request request = {0};
    request.nsid = stream->nsid;
    request.path = stream->path;
    request.method = "POST";
    request.auth_header =
        MHD_lookup_connection_value(conn, MHD_HEADER_KIND, "Authorization");
    request.dpop_header =
        MHD_lookup_connection_value(conn, MHD_HEADER_KIND, "DPoP");
    request.cookie_header =
        MHD_lookup_connection_value(conn, MHD_HEADER_KIND, "Cookie");
    request.params = stream->params;
    request.content_type =
        MHD_lookup_connection_value(conn, MHD_HEADER_KIND, "Content-Type");
    request.host_header =
        MHD_lookup_connection_value(conn, MHD_HEADER_KIND, "Host");
    request.raw_query = stream->raw_query;
    request.atproto_proxy =
        MHD_lookup_connection_value(conn, MHD_HEADER_KIND, "atproto-proxy");
    request.origin_header =
        MHD_lookup_connection_value(conn, MHD_HEADER_KIND, "Origin");
    request.sec_fetch_site_header =
        MHD_lookup_connection_value(conn, MHD_HEADER_KIND, "Sec-Fetch-Site");
    wf_server_populate_request_headers(&request, conn);
    request.client_ip = client_ip;
    request.handler_ctx = route->ctx;
    wf_server_content_length(conn, &request);

    if (server->auth_cb) {
        wf_status auth_status = server->auth_cb(&request, server->auth_ctx);
        if (auth_status != WF_OK) {
            free(request.authed_subject);
            if (auth_status == WF_ERR_CONFLICT)
                wf_xrpc_response_set_error(&stream->response, 400,
                                           "RepoDeactivated",
                                           "Repository is deactivated");
            else
                wf_xrpc_response_set_error(&stream->response, 401,
                                           "AuthenticationRequired",
                                           "Authentication required");
            return stream;
        }
        stream->authed_subject = request.authed_subject;
        request.authed_subject = stream->authed_subject;
    }

    wf_status status = route->handler.streaming.begin(
        route->ctx, &request, &stream->stream_ctx, &stream->response);
    stream->began = true;
    if (status != WF_OK && !stream->response.body) {
        wf_xrpc_response_set_error(&stream->response, 500,
                                   "InternalServerError",
                                   "Streaming handler failed to initialise");
        stream->callback_failed = true;
    } else if (!stream->stream_ctx && !stream->response.body) {
        wf_xrpc_response_set_error(&stream->response, 500,
                                   "InternalServerError",
                                   "Streaming handler returned no state");
        stream->callback_failed = true;
    }
    return stream;
}

static enum MHD_Result wf_stream_request_respond(wf_stream_request_ctx *stream,
                                                 struct MHD_Connection *conn) {
    wf_xrpc_response *response = &stream->response;
    wf_server_finalize(stream->server, stream->nsid, stream->path, "POST",
                       response);
    struct MHD_Response *mhd_response =
        wf_server_body(stream->server, conn, response, true);
    if (!mhd_response) return MHD_NO;

    MHD_add_response_header(mhd_response, "Content-Type",
                            response->content_type ? response->content_type
                                                   : "application/json");
    for (wf_xrpc_response_header *header = response->headers; header;
         header = header->next)
        MHD_add_response_header(mhd_response, header->name, header->value);
    wf_server_apply_cors(stream->server, conn, mhd_response);
    wf_server_observe(stream->server, stream->nsid, stream->path, "POST",
                      (unsigned int)response->http_status);
    enum MHD_Result result =
        MHD_queue_response(conn, response->http_status, mhd_response);
    MHD_destroy_response(mhd_response);
    return result;
}

static enum MHD_Result
wf_server_mhd_handler(void *cls, struct MHD_Connection *conn, const char *url,
                      const char *method, const char *version,
                      const char *upload_data, size_t *upload_data_size,
                      void **con_cls) {
    (void)version;
    wf_xrpc_server *server = (wf_xrpc_server *)cls;
    enum MHD_Result ret;
    struct MHD_Response *mhd_resp;
    wf_xrpc_response resp = WF_XRPC_RESPONSE_INIT;
    wf_xrpc_request req = {0};
    wf_route_kind kind = WF_ROUTE_QUERY;
    wf_route *route = NULL;
    wf_http_route *http_route = NULL;
    char *nsid = NULL;
    cJSON *params = NULL;
    const char *auth_header;
    const char *dpop_header;
    const char *cookie_header;
    post_buf *raw_pb = NULL; /* Kept alive past parsing so handlers can read
                                the raw POST body (e.g. blob uploads). */

    /* CORS preflight (OPTIONS) — handled directly, no route lookup. */
    if (strcmp(method, "OPTIONS") == 0) {
        return wf_server_mhd_options(cls, conn, url, method, version,
                                     upload_data, upload_data_size, con_cls);
    }

    /* One-time initialisation per connection */
    if (*con_cls == NULL) {
        /* For POST requests, allocate a buffer to accumulate body data */
        if (strcmp(method, "POST") == 0) {
            char *initial_nsid = wf_server_extract_nsid(url);
            wf_route *initial_route =
                initial_nsid ? wf_server_find_route(server, initial_nsid,
                                                    WF_ROUTE_PROCEDURE)
                             : NULL;
            if (initial_route && initial_route->is_streaming) {
                wf_stream_request_ctx *stream = wf_stream_request_begin(
                    server, initial_route, conn, url, initial_nsid);
                free(initial_nsid);
                if (!stream) return MHD_NO;
                *con_cls = stream;
                return MHD_YES;
            }
            free(initial_nsid);
            post_buf *pb = (post_buf *)calloc(1, sizeof(post_buf));
            if (!pb) {
                return MHD_NO;
            }
            pb->magic = WF_POST_BUF_MAGIC;
            *con_cls = (void *)pb;
        } else {
            *con_cls = (void *)1;
        }
        return MHD_YES;
    }

    /* For POST requests, accumulate body data and delay processing */
    if (strcmp(method, "POST") == 0) {
        uint32_t connection_magic = *(const uint32_t *)*con_cls;
        if (connection_magic == WF_STREAM_CTX_MAGIC) {
            wf_stream_request_ctx *stream = *con_cls;
            if (*upload_data_size > 0) {
                if (!stream->response.body && stream->stream_ctx) {
                    wf_status status = stream->route->handler.streaming.write(
                        stream->route->ctx, stream->stream_ctx,
                        (const unsigned char *)upload_data, *upload_data_size,
                        &stream->response);
                    if (status != WF_OK && !stream->response.body) {
                        wf_xrpc_response_set_error(
                            &stream->response, 500, "InternalServerError",
                            "Streaming handler failed while writing");
                        stream->callback_failed = true;
                    }
                }
                *upload_data_size = 0;
                return MHD_YES;
            }

            if (!stream->response.body && stream->stream_ctx) {
                wf_status status = stream->route->handler.streaming.finish(
                    stream->route->ctx, stream->stream_ctx, &stream->response);
                stream->finished = true;
                if (status != WF_OK && !stream->response.body) {
                    wf_xrpc_response_set_error(
                        &stream->response, 500, "InternalServerError",
                        "Streaming handler failed while finishing");
                    stream->callback_failed = true;
                }
            }
            ret = wf_stream_request_respond(stream, conn);
            *con_cls = NULL;
            wf_stream_request_free(stream);
            return ret;
        }
        post_buf *pb = (post_buf *)*con_cls;
        if (*upload_data_size > 0) {
            /* Keep consuming so the connection stays in sync, but stop
             * buffering once the cap is passed: the body is answered with 413
             * at the end instead of growing without bound. */
            pthread_mutex_lock(&server->routes_mutex);
            size_t max_body = server->max_body_bytes
                                  ? server->max_body_bytes
                                  : WF_XRPC_SERVER_DEFAULT_MAX_BODY_BYTES;
            pthread_mutex_unlock(&server->routes_mutex);
            if (pb->overflow || *upload_data_size > max_body ||
                pb->len > max_body - *upload_data_size) {
                free(pb->data);
                pb->data = NULL;
                pb->len = pb->cap = 0;
                pb->overflow = 1;
                *upload_data_size = 0;
                return MHD_YES;
            }
            if (!post_buf_append(pb, upload_data, *upload_data_size)) {
                free(pb->data);
                free(pb);
                *con_cls = NULL;
                return MHD_NO;
            }
            *upload_data_size = 0;
            return MHD_YES;
        }
        /* upload_data_size == 0 means upload complete — process now */
        if (pb->overflow) {
            wf_xrpc_response_set_error(&resp, 413, "PayloadTooLarge",
                                       "Request body too large");
            free(pb);
            *con_cls = NULL;
            goto send;
        }
        http_route = wf_server_find_http_route(server, method, url);
        if (http_route) {
            if (pb->len > 0) params = cJSON_ParseWithLength(pb->data, pb->len);
            raw_pb = pb;
            *con_cls = NULL;
            goto process;
        }
        if (wf_server_has_http_path(server, url)) {
            resp.http_status = 405;
            free(pb->data);
            free(pb);
            *con_cls = NULL;
            goto send;
        }
        nsid = wf_server_extract_nsid(url);
        if (!nsid) {
            wf_xrpc_response_set_error(&resp, 400, "InvalidRequest",
                                       "URL must be /xrpc/<nsid>");
            free(pb->data);
            free(pb);
            *con_cls = NULL;
            goto send;
        }
        if (pb->len > 0) {
            params = cJSON_ParseWithLength(pb->data, pb->len);
        }
        if (!params) {
            params = cJSON_Parse("{}");
        }
        /* Keep the raw body buffer alive so handlers (e.g. blob uploads) can
         * read req->body / req->body_len. Freed in cleanup. */
        raw_pb = pb;
        *con_cls = NULL;
        kind = WF_ROUTE_PROCEDURE;
        goto process;
    }

    /* Fixed public GET routes live outside the XRPC namespace. */
    wf_static_route *static_route = wf_server_find_static_route(server, url);
    if (static_route) {
        wf_xrpc_response_set_body(&resp, (const char *)static_route->body,
                                  static_route->body_len);
        wf_xrpc_response_set_content_type(&resp, static_route->content_type);
        goto send;
    }

    http_route = wf_server_find_http_route(server, method, url);
    if (http_route) {
        params = wf_server_get_query_params(conn);
        goto process;
    }
    if (wf_server_has_http_path(server, url)) {
        resp.http_status = 405;
        goto send;
    }

    /* GET request — parse NSID and query params */
    nsid = wf_server_extract_nsid(url);
    if (!nsid) {
        wf_xrpc_response_set_error(&resp, 400, "InvalidRequest",
                                   "URL must be /xrpc/<nsid>");
        goto send;
    }
    kind = WF_ROUTE_QUERY;
    params = wf_server_get_query_params(conn);

process:

#if defined(WOLFRAM_WIIU)
    /* wut's headers have no IPv6; a console on a home LAN is v4-only. */
    char client_ip_str[INET_ADDRSTRLEN];
#else
    char client_ip_str[INET6_ADDRSTRLEN];
#endif
    wf_server_client_ip(server, conn, client_ip_str, sizeof(client_ip_str));

    /* Look up route. Distinguish a wrong HTTP method (the NSID is registered
     * but for the opposite kind) from an entirely unregistered NSID, so we emit
     * the canonical XRPC error names and status codes. */
    if (!http_route) route = wf_server_find_route(server, nsid, kind);
    if (!http_route && !route) {
        wf_route_kind other =
            (kind == WF_ROUTE_QUERY) ? WF_ROUTE_PROCEDURE : WF_ROUTE_QUERY;
        if (wf_server_find_route(server, nsid, other)) {
            wf_xrpc_response_set_error(
                &resp, 400, "InvalidRequest",
                "Incorrect HTTP method for this endpoint");
        } else if (server->fallback) {
            /* Unknown NSID with a fallback installed (e.g. an AppView
             * proxy). The request struct is not built yet at this point, so
             * assemble a minimal one here; the fallback runs before the auth
             * callback and must verify any bearer token itself. */
            wf_xrpc_request freq;
            memset(&freq, 0, sizeof(freq));
            freq.nsid = nsid;
            freq.path = url;
            freq.method = method;
            freq.auth_header = MHD_lookup_connection_value(
                conn, MHD_HEADER_KIND, "Authorization");
            freq.dpop_header =
                MHD_lookup_connection_value(conn, MHD_HEADER_KIND, "DPoP");
            freq.params = params;
            freq.client_ip = client_ip_str;
            freq.handler_ctx = server->fallback_ctx;
            freq.raw_query = wf_server_build_raw_query(conn);
            freq.atproto_proxy = MHD_lookup_connection_value(
                conn, MHD_HEADER_KIND, "atproto-proxy");
            freq.content_type = MHD_lookup_connection_value(
                conn, MHD_HEADER_KIND, "Content-Type");
            freq.host_header =
                MHD_lookup_connection_value(conn, MHD_HEADER_KIND, "Host");
            freq.origin_header =
                MHD_lookup_connection_value(conn, MHD_HEADER_KIND, "Origin");
            freq.sec_fetch_site_header = MHD_lookup_connection_value(
                conn, MHD_HEADER_KIND, "Sec-Fetch-Site");
            wf_server_populate_request_headers(&freq, conn);
            if (raw_pb) {
                freq.body = (const unsigned char *)raw_pb->data;
                freq.body_len = raw_pb->len;
            }
            wf_server_content_length(conn, &freq);
            server->fallback(server->fallback_ctx, &freq, &resp);
        } else {
            wf_xrpc_response_set_error(&resp, 501, "MethodNotImplemented",
                                       "No handler registered for this NSID");
        }
        goto send;
    }

    /* Charge the same route/global bucket used by streaming procedures. */
    if (!wf_server_rate_limit_request(server, method, url, client_ip_str,
                                      &resp))
        goto send;

    /* Auth callback */
    auth_header =
        MHD_lookup_connection_value(conn, MHD_HEADER_KIND, "Authorization");
    dpop_header = MHD_lookup_connection_value(conn, MHD_HEADER_KIND, "DPoP");
    cookie_header =
        MHD_lookup_connection_value(conn, MHD_HEADER_KIND, "Cookie");
    char *authed_subject = NULL;
    wf_xrpc_principal_kind authed_kind = WF_XRPC_PRINCIPAL_NONE;
    if (!http_route && server->auth_cb) {
        wf_xrpc_request auth_req;
        memset(&auth_req, 0, sizeof(auth_req));
        auth_req.nsid = nsid;
        auth_req.path = url;
        auth_req.method = method;
        auth_req.auth_header = auth_header;
        auth_req.dpop_header = dpop_header;
        auth_req.cookie_header = cookie_header;
        auth_req.params = params;
        auth_req.handler_ctx = route->ctx;
        auth_req.host_header =
            MHD_lookup_connection_value(conn, MHD_HEADER_KIND, "Host");
        auth_req.origin_header =
            MHD_lookup_connection_value(conn, MHD_HEADER_KIND, "Origin");
        auth_req.sec_fetch_site_header = MHD_lookup_connection_value(
            conn, MHD_HEADER_KIND, "Sec-Fetch-Site");
        auth_req.client_ip = client_ip_str;
        wf_server_content_length(conn, &auth_req);
        wf_server_populate_request_headers(&auth_req, conn);
        wf_status auth_status = server->auth_cb(&auth_req, server->auth_ctx);
        if (auth_status != WF_OK) {
            if (auth_status == WF_ERR_CONFLICT)
                wf_xrpc_response_set_error(&resp, 400, "RepoDeactivated",
                                           "Repository is deactivated");
            else
                wf_xrpc_response_set_error(&resp, 401, "AuthenticationRequired",
                                           "Authentication required");
            goto send;
        }
        /* The auth callback may have authenticated a principal; capture its
         * subject (server takes ownership from here). */
        authed_subject = auth_req.authed_subject;
        auth_req.authed_subject = NULL;
        authed_kind = auth_req.authed_principal_kind;
        wf_server_request_headers_free(&auth_req);
    }

    /* Build request and call handler */
    memset(&req, 0, sizeof(req));
    req.nsid = nsid;
    req.path = url;
    req.method = method;
    req.auth_header = auth_header;
    req.dpop_header = dpop_header;
    req.cookie_header = cookie_header;
    req.params = params;
    req.client_ip = client_ip_str;
    req.handler_ctx = http_route ? http_route->ctx : route->ctx;
    /* Raw POST body (kept alive in raw_pb) + request Content-Type. */
    if (raw_pb) {
        req.body = (const unsigned char *)raw_pb->data;
        req.body_len = raw_pb->len;
    }
    wf_server_content_length(conn, &req);
    req.content_type =
        MHD_lookup_connection_value(conn, MHD_HEADER_KIND, "Content-Type");
    req.host_header =
        MHD_lookup_connection_value(conn, MHD_HEADER_KIND, "Host");
    req.origin_header =
        MHD_lookup_connection_value(conn, MHD_HEADER_KIND, "Origin");
    req.sec_fetch_site_header =
        MHD_lookup_connection_value(conn, MHD_HEADER_KIND, "Sec-Fetch-Site");
    req.raw_query = wf_server_build_raw_query(conn);
    req.atproto_proxy =
        MHD_lookup_connection_value(conn, MHD_HEADER_KIND, "atproto-proxy");
    wf_server_populate_request_headers(&req, conn);
    /* Carry the authenticated principal (if any) established above.
     * `authed_subject` is server-owned and freed in cleanup. */
    req.authed_subject = authed_subject;
    req.authed_principal_kind = authed_kind;

    if (route && route->is_ws) {
        enum MHD_Result wsr = wf_server_ws_handshake(server, route, conn, &req);
        if (wsr == MHD_YES) {
            ret = MHD_YES;
            goto cleanup;
        }
        /* Not a valid WebSocket upgrade request. */
        wf_xrpc_response_set_error(&resp, 400, "InvalidRequest",
                                   "WebSocket upgrade required");
        goto send;
    }

    if (route && route->is_sse) {
        goto sse_stream;
    }

    if (route && !http_route && !static_route) {
        WF_LOG_DEBUG("xrpc", "REQ %s %s nsid=%s auth=%s host=%s", method, url,
                     nsid ? nsid : "-", auth_header ? "yes" : "no",
                     req.host_header ? req.host_header : "-");
    }

    if (http_route) {
        http_route->handler(http_route->ctx, &req, &resp);
    } else if (kind == WF_ROUTE_QUERY) {
        route->handler.query(route->ctx, &req, &resp);
    } else {
        route->handler.procedure(route->ctx, &req, &resp);
    }

send:
    wf_server_finalize(server, nsid, url, method, &resp);
    mhd_resp = wf_server_body(server, conn, &resp, !(route && route->is_sse));
    if (!mhd_resp) {
        ret = MHD_NO;
        goto cleanup;
    }

    if (route && route->is_sse) {
        MHD_add_response_header(mhd_resp, "Content-Type", "text/event-stream");
    } else if (resp.content_type) {
        /* Handler requested a custom Content-Type (e.g. raw blob bytes). */
        MHD_add_response_header(mhd_resp, "Content-Type", resp.content_type);
    } else {
        MHD_add_response_header(mhd_resp, "Content-Type", "application/json");
    }
    for (wf_xrpc_response_header *header = resp.headers; header;
         header = header->next)
        MHD_add_response_header(mhd_resp, header->name, header->value);
    wf_server_apply_cors(server, conn, mhd_resp);

    wf_server_observe(server, nsid, url, method, resp.http_status);
    ret = MHD_queue_response(conn, resp.http_status, mhd_resp);
    MHD_destroy_response(mhd_resp);

    goto cleanup;

sse_stream: {
    wf_xrpc_sse_stream *stream;
    struct MHD_Response *mhd_resp_sse;

    stream = wf_sse_stream_new(server, conn, nsid);
    if (!stream) {
        wf_xrpc_response_set_error(&resp, 500, "InternalServerError",
                                   "Failed to allocate SSE stream");
        goto send;
    }
    wf_sse_register(server, stream);

    /* Hand the stream to the user handler. The handler should return
     * promptly and stream from a worker thread (see header docs). */
    route->handler.sse(route->ctx, &req, stream);

    mhd_resp_sse = MHD_create_response_from_callback(
        MHD_SIZE_UNKNOWN, 4096, wf_sse_content_reader, stream,
        wf_sse_stream_free);
    if (!mhd_resp_sse) {
        /* Detach and release the stream; report an error. */
        pthread_mutex_lock(&server->sse_mutex);
        if (server->sse_streams == stream) {
            server->sse_streams = stream->next;
        } else {
            wf_xrpc_sse_stream *pr = server->sse_streams;
            while (pr && pr->next != stream) {
                pr = pr->next;
            }
            if (pr) {
                pr->next = stream->next;
            }
        }
        pthread_mutex_unlock(&server->sse_mutex);
        wf_sse_stream_free(stream);
        wf_xrpc_response_set_error(&resp, 500, "InternalServerError",
                                   "Failed to create SSE response");
        goto send;
    }

    MHD_add_response_header(mhd_resp_sse, "Content-Type", "text/event-stream");
    MHD_add_response_header(mhd_resp_sse, "Cache-Control", "no-cache");
    MHD_add_response_header(mhd_resp_sse, "Connection", "keep-alive");
    MHD_add_response_header(mhd_resp_sse, "X-Accel-Buffering", "no");
    wf_server_apply_cors(server, conn, mhd_resp_sse);

    ret = MHD_queue_response(conn, MHD_HTTP_OK, mhd_resp_sse);
    MHD_destroy_response(mhd_resp_sse);
    /* The connection is left open: wf_sse_content_reader suspends it
     * whenever the buffer is empty, and SSE sends resume it. */
    goto cleanup;
}

cleanup:
    free(nsid);
    if (params) {
        cJSON_Delete(params);
    }
    free(resp.body); /* safe: NULL if already transferred */
    free(resp.content_type);
    while (resp.headers) {
        wf_xrpc_response_header *next = resp.headers->next;
        free(resp.headers->name);
        free(resp.headers->value);
        free(resp.headers);
        resp.headers = next;
    }
    if (raw_pb) {
        free(raw_pb->data);
        free(raw_pb);
    }
    wf_server_request_headers_free(&req);
    free(req.authed_subject); /* server-owned; NULL when no principal */
    return ret;
}

/* ------------------------------------------------------------------ */
/* OPTIONS handler (CORS preflight)                                     */
/* ------------------------------------------------------------------ */
static enum MHD_Result
wf_server_mhd_options(void *cls, struct MHD_Connection *conn, const char *url,
                      const char *method, const char *version,
                      const char *upload_data, size_t *upload_data_size,
                      void **con_cls) {
    wf_xrpc_server *server = (wf_xrpc_server *)cls;
    (void)url;
    (void)method;
    (void)version;
    (void)upload_data;
    (void)upload_data_size;
    (void)con_cls;
    struct MHD_Response *resp;
    enum MHD_Result ret;

    resp = MHD_create_response_from_buffer(0, "", MHD_RESPMEM_PERSISTENT);
    if (!resp) {
        return MHD_NO;
    }
    wf_server_apply_cors(server, conn, resp);
    MHD_add_response_header(resp, "Access-Control-Max-Age", "86400");
    ret = MHD_queue_response(conn, 204, resp);
    MHD_destroy_response(resp);
    return ret;
}

/* ------------------------------------------------------------------ */
/* Server lifecycle                                                     */
/* ------------------------------------------------------------------ */

wf_xrpc_server *wf_xrpc_server_start(const char *address, uint16_t port,
                                     unsigned int thread_count) {
    wf_xrpc_server *server;

    if (!address) {
        return NULL;
    }
    server = (wf_xrpc_server *)calloc(1, sizeof(*server));
    if (!server) {
        return NULL;
    }
    server->port = port;
    server->sse_streams = NULL;
    server->ws_streams = NULL;
    server->cors_enabled = true;
    server->cors_origin = (char *)strdup("*"); /* NULL falls back to "*" */
    if (pthread_mutex_init(&server->sse_mutex, NULL) != 0) {
        free(server);
        return NULL;
    }
    if (pthread_mutex_init(&server->ws_mutex, NULL) != 0) {
        pthread_mutex_destroy(&server->sse_mutex);
        free(server);
        return NULL;
    }
    if (pthread_mutex_init(&server->routes_mutex, NULL) != 0) {
        pthread_mutex_destroy(&server->sse_mutex);
        pthread_mutex_destroy(&server->ws_mutex);
        free(server);
        return NULL;
    }
    if (pthread_mutex_init(&server->rate_limit_mutex, NULL) != 0) {
        pthread_mutex_destroy(&server->sse_mutex);
        pthread_mutex_destroy(&server->ws_mutex);
        pthread_mutex_destroy(&server->routes_mutex);
        free(server);
        return NULL;
    }

    if (pthread_cond_init(&server->ws_closing_cond, NULL) != 0) {
        pthread_mutex_destroy(&server->sse_mutex);
        pthread_mutex_destroy(&server->ws_mutex);
        pthread_mutex_destroy(&server->routes_mutex);
        pthread_mutex_destroy(&server->rate_limit_mutex);
        free(server);
        return NULL;
    }

    if (thread_count == 0) {
        /* Auto-size to CPU cores × 2 (I/O-bound heuristic) so the server
         * scales to the host's capacity without manual tuning. Capped to
         * avoid runaway thread creation on high-core machines. */
        long cpus = sysconf(_SC_NPROCESSORS_ONLN);
        thread_count = (cpus > 0 && cpus <= 64) ? (unsigned int)(cpus * 2) : 8;
    }

    server->daemon = MHD_start_daemon(
        MHD_USE_INTERNAL_POLLING_THREAD | MHD_ALLOW_SUSPEND_RESUME |
            MHD_ALLOW_UPGRADE,
        port, NULL, NULL,               /* Accept policy */
        &wf_server_mhd_handler, server, /* Main handler */
        MHD_OPTION_NOTIFY_COMPLETED, &wf_server_mhd_completed, server,
        MHD_OPTION_NOTIFY_CONNECTION, &wf_ws_notify_connection, server,
        MHD_OPTION_EXTERNAL_LOGGER, NULL, NULL,
        thread_count > 1 ? MHD_OPTION_THREAD_POOL_SIZE : (int)MHD_OPTION_END,
        thread_count, MHD_OPTION_END);
    if (!server->daemon) {
        pthread_cond_destroy(&server->ws_closing_cond);
        pthread_mutex_destroy(&server->sse_mutex);
        pthread_mutex_destroy(&server->ws_mutex);
        pthread_mutex_destroy(&server->routes_mutex);
        pthread_mutex_destroy(&server->rate_limit_mutex);
        free(server);
        return NULL;
    }

    /* Query the bound port (in case port == 0) */
    uint16_t bound = wf_mhd_bound_port(server->daemon);
    if (bound != 0) {
        server->port = bound;
    }

    return server;
}

void wf_xrpc_server_stop(wf_xrpc_server *server) {
    if (!server || !server->daemon) {
        return;
    }
    /* Resume and mark any still-suspended SSE connections for closure so the
     * daemon can finish draining them and exit cleanly (no hung threads). */
    pthread_mutex_lock(&server->sse_mutex);
    for (wf_xrpc_sse_stream *s = server->sse_streams; s; s = s->next) {
        pthread_mutex_lock(&s->mutex);
        s->closed = true;
        pthread_mutex_unlock(&s->mutex);
        MHD_resume_connection(s->conn);
    }
    pthread_mutex_unlock(&server->sse_mutex);

    /* Mark open WebSocket connections closed and wake their poll loops so the
     * upgrade worker threads exit promptly (they join in wf_xrpc_server_free).
     * Latch ws_stopping first so no further upgrade can join the list behind
     * the drain loop below. */
    pthread_mutex_lock(&server->ws_mutex);
    server->ws_stopping = true;
    for (wf_xrpc_ws_stream *s = server->ws_streams; s; s = s->next) {
        pthread_mutex_lock(&s->mutex);
        s->closed = true;
        pthread_mutex_unlock(&s->mutex);
        shutdown(s->sock, SHUT_RDWR);
    }
    pthread_mutex_unlock(&server->ws_mutex);

    /*
     * Join the WebSocket workers BEFORE tearing down the daemon: each one
     * calls MHD_upgrade_action() to close its upgrade, which is only valid
     * while the daemon is alive.
     *
     * Pop one stream at a time and claim it, rather than snapshotting into a
     * fixed array: a bounded snapshot that still cleared the whole list left
     * every worker past the limit unlinked and unjoined, running on into a
     * freed server. Sixty-five firehose subscribers is not an exotic load.
     * Claiming under ws_mutex also settles ownership — the worker sees
     * `reaped` and leaves the join to us instead of detaching.
     */
    for (;;) {
        wf_xrpc_ws_stream *s;
        pthread_t tid;

        pthread_mutex_lock(&server->ws_mutex);
        s = server->ws_streams;
        if (s) {
            server->ws_streams = s->next;
            s->reaped = true;
            tid = s->thread;
        }
        pthread_mutex_unlock(&server->ws_mutex);

        if (!s) {
            break;
        }
        pthread_join(tid, NULL);
    }

    /* A worker that already left the list is not joinable above, but it still
     * has MHD_upgrade_action to make, and that is only valid while the daemon
     * is alive. Wait for the last of them. */
    pthread_mutex_lock(&server->ws_mutex);
    while (server->ws_closing > 0) {
        pthread_cond_wait(&server->ws_closing_cond, &server->ws_mutex);
    }
    pthread_mutex_unlock(&server->ws_mutex);

    MHD_stop_daemon(server->daemon);
    server->daemon = NULL;
}

static void wf_server_free_rate_limit_entries(wf_rate_limit_entry *head);

void wf_xrpc_server_free(wf_xrpc_server *server) {
    wf_route *r;

    if (!server) {
        return;
    }
    wf_xrpc_server_stop(server);

    /* Anything still queued for upgrade when the daemon went away will never
     * be handed over, and its connection-close notification can no longer
     * arrive. Release those here so shutdown does not strand them. */
    for (;;) {
        wf_ws_upgrade_ctx *pending = wf_ws_pending_take(server, NULL, NULL);
        if (!pending) break;
        wf_ws_discard_upgrade(pending);
    }

    /* stop() has already joined every WebSocket upgrade worker thread (and
     * torn down the daemon), so no streams remain and routes can be freed. */
    r = server->routes;
    while (r) {
        wf_route *next = r->next;
        free(r->nsid);
        free(r);
        r = next;
    }
    wf_static_route *static_route = server->static_routes;
    while (static_route) {
        wf_static_route *next = static_route->next;
        free(static_route->path);
        free(static_route->content_type);
        free(static_route->body);
        free(static_route);
        static_route = next;
    }
    wf_http_route *http_route = server->http_routes;
    while (http_route) {
        wf_http_route *next = http_route->next;
        free(http_route->method);
        free(http_route->path);
        free(http_route);
        http_route = next;
    }
    if (server->rate_limit_entries) {
        wf_server_free_rate_limit_entries(server->rate_limit_entries);
    }
    pthread_cond_destroy(&server->ws_closing_cond);
    pthread_mutex_destroy(&server->sse_mutex);
    pthread_mutex_destroy(&server->ws_mutex);
    pthread_mutex_destroy(&server->routes_mutex);
    pthread_mutex_destroy(&server->rate_limit_mutex);
    free(server->cors_origin);
    free(server->trusted_client_ip_header);
    if (server->rate_limiter_owned) {
        wf_rate_limiter_free(server->rate_limiter_owned);
    }
    if (server->auth_mw_ctx && server->auth_mw_free) {
        server->auth_mw_free(server->auth_mw_ctx);
    }
    /* Release resolver bundles (and any other owned contexts) installed by
     * wf_xrpc_server_own_ctx, each via its own free function. */
    struct wf_owned_ctx *oc = server->owned_ctxs;
    while (oc) {
        struct wf_owned_ctx *next = oc->next;
        if (oc->free_fn) oc->free_fn(oc->ptr);
        free(oc);
        oc = next;
    }
    free(server);
}

uint16_t wf_xrpc_server_port(const wf_xrpc_server *server) {
    return server ? server->port : 0;
}

/*
 * Register a heap allocation the server owns and frees (via `free_fn`) in
 * wf_xrpc_server_free. Used by the PDS repo/blob resolver registrations so the
 * per-request resolver bundle is released with the server. Returns WF_ERR_ALLOC
 * on allocation failure (in which case nothing is recorded); the caller keeps
 * ownership of `ptr` in that case. `ptr` may be NULL (no-op).
 */
wf_status wf_xrpc_server_own_ctx(wf_xrpc_server *server, void *ptr,
                                 void (*free_fn)(void *)) {
    if (!server || !ptr) return WF_ERR_INVALID_ARG;
    struct wf_owned_ctx *node = (struct wf_owned_ctx *)malloc(sizeof(*node));
    if (!node) return WF_ERR_ALLOC;
    node->ptr = ptr;
    node->free_fn = free_fn;
    pthread_mutex_lock(&server->routes_mutex);
    node->next = server->owned_ctxs;
    server->owned_ctxs = node;
    pthread_mutex_unlock(&server->routes_mutex);
    return WF_OK;
}

wf_status wf_xrpc_server_register_static_get(wf_xrpc_server *server,
                                             const char *path,
                                             const char *content_type,
                                             const void *body,
                                             size_t body_len) {
    if (!server || !path || path[0] != '/' || !content_type ||
        (!body && body_len > 0))
        return WF_ERR_INVALID_ARG;
    pthread_mutex_lock(&server->routes_mutex);
    if (wf_server_find_static_route_locked(server, path) ||
        wf_server_has_http_path_locked(server, path)) {
        pthread_mutex_unlock(&server->routes_mutex);
        return WF_ERR_INVALID_ARG;
    }
    wf_static_route *route = calloc(1, sizeof(*route));
    if (!route) {
        pthread_mutex_unlock(&server->routes_mutex);
        return WF_ERR_ALLOC;
    }
    route->path = strdup(path);
    route->content_type = strdup(content_type);
    route->body = malloc(body_len ? body_len : 1);
    if (!route->path || !route->content_type || !route->body) {
        free(route->path);
        free(route->content_type);
        free(route->body);
        free(route);
        pthread_mutex_unlock(&server->routes_mutex);
        return WF_ERR_ALLOC;
    }
    if (body_len) memcpy(route->body, body, body_len);
    route->body_len = body_len;
    route->next = server->static_routes;
    server->static_routes = route;
    pthread_mutex_unlock(&server->routes_mutex);
    return WF_OK;
}

static wf_status wf_server_add_http_route(wf_xrpc_server *server,
                                          const char *method, const char *path,
                                          bool prefix,
                                          wf_http_route_handler handler,
                                          void *ctx) {
    if (!server || !method || !path || path[0] != '/' || !handler ||
        (strcmp(method, "GET") != 0 && strcmp(method, "POST") != 0))
        return WF_ERR_INVALID_ARG;
    pthread_mutex_lock(&server->routes_mutex);
    if (wf_server_find_static_route_locked(server, path) ||
        wf_server_find_http_route_locked(server, method, path)) {
        pthread_mutex_unlock(&server->routes_mutex);
        return WF_ERR_INVALID_ARG;
    }
    wf_http_route *route = calloc(1, sizeof(*route));
    if (!route) {
        pthread_mutex_unlock(&server->routes_mutex);
        return WF_ERR_ALLOC;
    }
    route->method = strdup(method);
    route->path = strdup(path);
    if (!route->method || !route->path) {
        free(route->method);
        free(route->path);
        free(route);
        pthread_mutex_unlock(&server->routes_mutex);
        return WF_ERR_ALLOC;
    }
    route->prefix = prefix;
    route->handler = handler;
    route->ctx = ctx;
    route->next = server->http_routes;
    server->http_routes = route;
    pthread_mutex_unlock(&server->routes_mutex);
    return WF_OK;
}

wf_status wf_xrpc_server_register_http_route(wf_xrpc_server *server,
                                             const char *method,
                                             const char *path,
                                             wf_http_route_handler handler,
                                             void *ctx) {
    return wf_server_add_http_route(server, method, path, false, handler, ctx);
}

wf_status wf_xrpc_server_register_http_prefix(wf_xrpc_server *server,
                                              const char *method,
                                              const char *prefix,
                                              wf_http_route_handler handler,
                                              void *ctx) {
    return wf_server_add_http_route(server, method, prefix, true, handler, ctx);
}

/* ------------------------------------------------------------------ */
/* Route registration                                                   */
/* ------------------------------------------------------------------ */

wf_status wf_xrpc_server_register_query(wf_xrpc_server *server,
                                        const char *nsid,
                                        wf_xrpc_query_handler handler,
                                        void *ctx) {
    wf_route *r;

    if (!server || !nsid || !handler) {
        return WF_ERR_INVALID_ARG;
    }
    r = (wf_route *)calloc(1, sizeof(*r));
    if (!r) {
        return WF_ERR_ALLOC;
    }
    r->nsid = strdup(nsid);
    if (!r->nsid) {
        free(r);
        return WF_ERR_ALLOC;
    }
    r->kind = WF_ROUTE_QUERY;
    r->handler.query = handler;
    r->ctx = ctx;
    pthread_mutex_lock(&server->routes_mutex);
    r->next = server->routes;
    server->routes = r;
    pthread_mutex_unlock(&server->routes_mutex);
    return WF_OK;
}

wf_status wf_xrpc_server_register_procedure(wf_xrpc_server *server,
                                            const char *nsid,
                                            wf_xrpc_procedure_handler handler,
                                            void *ctx) {
    wf_route *r;

    if (!server || !nsid || !handler) {
        return WF_ERR_INVALID_ARG;
    }
    r = (wf_route *)calloc(1, sizeof(*r));
    if (!r) {
        return WF_ERR_ALLOC;
    }
    r->nsid = strdup(nsid);
    if (!r->nsid) {
        free(r);
        return WF_ERR_ALLOC;
    }
    r->kind = WF_ROUTE_PROCEDURE;
    r->handler.procedure = handler;
    r->ctx = ctx;
    pthread_mutex_lock(&server->routes_mutex);
    r->next = server->routes;
    server->routes = r;
    pthread_mutex_unlock(&server->routes_mutex);
    return WF_OK;
}

wf_status wf_xrpc_server_register_streaming_procedure(
    wf_xrpc_server *server, const char *nsid,
    const wf_xrpc_streaming_procedure_handler *handler, void *ctx) {
    if (!server || !nsid || !handler || !handler->begin || !handler->write ||
        !handler->finish || !handler->cleanup)
        return WF_ERR_INVALID_ARG;

    wf_route *route = calloc(1, sizeof(*route));
    if (!route) return WF_ERR_ALLOC;
    route->nsid = strdup(nsid);
    if (!route->nsid) {
        free(route);
        return WF_ERR_ALLOC;
    }
    route->kind = WF_ROUTE_PROCEDURE;
    route->is_streaming = true;
    route->handler.streaming = *handler;
    route->ctx = ctx;
    pthread_mutex_lock(&server->routes_mutex);
    route->next = server->routes;
    server->routes = route;
    pthread_mutex_unlock(&server->routes_mutex);
    return WF_OK;
}

/* Register a Server-Sent Events (SSE) endpoint. The connection is kept open
   and frames are pushed with wf_xrpc_server_sse_send until closed with
   wf_xrpc_server_sse_close. A handler that sends a single frame and closes
   produces a single-shot SSE response. */
wf_status wf_xrpc_server_register_sse(wf_xrpc_server *server, const char *nsid,
                                      wf_xrpc_sse_handler handler, void *ctx) {
    wf_route *r;
    if (!server || !nsid || !handler) {
        return WF_ERR_INVALID_ARG;
    }
    r = (wf_route *)calloc(1, sizeof(*r));
    if (!r) {
        return WF_ERR_ALLOC;
    }
    r->nsid = strdup(nsid);
    if (!r->nsid) {
        free(r);
        return WF_ERR_ALLOC;
    }
    r->kind = WF_ROUTE_QUERY;
    r->handler.sse = handler;
    r->ctx = ctx;
    r->is_sse = true;
    pthread_mutex_lock(&server->routes_mutex);
    r->next = server->routes;
    server->routes = r;
    pthread_mutex_unlock(&server->routes_mutex);
    return WF_OK;
}

void wf_xrpc_server_set_cors(wf_xrpc_server *server, bool enabled,
                             const char *origin) {
    if (!server) {
        return;
    }
    pthread_mutex_lock(&server->routes_mutex);
    server->cors_enabled = enabled;
    free(server->cors_origin);
    server->cors_origin = (origin && origin[0]) ? strdup(origin) : NULL;
    pthread_mutex_unlock(&server->routes_mutex);
}

void wf_xrpc_server_set_request_observer(wf_xrpc_server *server,
                                         wf_xrpc_request_observer cb,
                                         void *ctx) {
    if (!server) return;
    pthread_mutex_lock(&server->routes_mutex);
    server->observer = cb;
    server->observer_ctx = ctx;
    pthread_mutex_unlock(&server->routes_mutex);
}

void wf_xrpc_server_set_response_finalizer(wf_xrpc_server *server,
                                           wf_xrpc_response_finalizer cb,
                                           void *ctx) {
    if (!server) return;
    pthread_mutex_lock(&server->routes_mutex);
    server->finalizer = cb;
    server->finalizer_ctx = ctx;
    pthread_mutex_unlock(&server->routes_mutex);
}

void wf_xrpc_server_set_auth_callback(wf_xrpc_server *server,
                                      wf_xrpc_auth_cb cb, void *ctx) {
    if (!server) {
        return;
    }
    /* Installing an external auth callback supersedes any middleware that was
     * previously attached; release its owned context. */
    pthread_mutex_lock(&server->routes_mutex);
    if (server->auth_mw_ctx && server->auth_mw_free) {
        server->auth_mw_free(server->auth_mw_ctx);
    }
    server->auth_mw_ctx = NULL;
    server->auth_mw_free = NULL;
    server->auth_cb = cb;
    server->auth_ctx = ctx;
    pthread_mutex_unlock(&server->routes_mutex);
}

void wf_xrpc_server_set_fallback(wf_xrpc_server *server,
                                 wf_xrpc_fallback_handler handler, void *ctx) {
    if (!server) {
        return;
    }
    pthread_mutex_lock(&server->routes_mutex);
    server->fallback = handler;
    server->fallback_ctx = ctx;
    pthread_mutex_unlock(&server->routes_mutex);
}

wf_status wf_xrpc_server_set_max_body_bytes(wf_xrpc_server *server,
                                            size_t max_bytes) {
    if (!server) return WF_ERR_INVALID_ARG;
    pthread_mutex_lock(&server->routes_mutex);
    server->max_body_bytes = max_bytes;
    pthread_mutex_unlock(&server->routes_mutex);
    return WF_OK;
}

wf_status wf_xrpc_server_set_trusted_client_ip_header(wf_xrpc_server *server,
                                                      const char *header_name) {
    if (!server) return WF_ERR_INVALID_ARG;
    char *dup = NULL;
    if (header_name && header_name[0]) {
        dup = strdup(header_name);
        if (!dup) return WF_ERR_ALLOC;
    }
    pthread_mutex_lock(&server->routes_mutex);
    free(server->trusted_client_ip_header);
    server->trusted_client_ip_header = dup;
    pthread_mutex_unlock(&server->routes_mutex);
    return WF_OK;
}

void wf_xrpc_server_set_auth_callback_owned(wf_xrpc_server *server,
                                            wf_xrpc_auth_cb cb, void *ctx,
                                            void *mw_ctx,
                                            void (*mw_free)(void *)) {
    if (!server) {
        return;
    }
    /* Release any previously attached middleware context first. */
    pthread_mutex_lock(&server->routes_mutex);
    if (server->auth_mw_ctx && server->auth_mw_free) {
        server->auth_mw_free(server->auth_mw_ctx);
    }
    server->auth_cb = cb;
    server->auth_ctx = ctx;
    server->auth_mw_ctx = mw_ctx;
    server->auth_mw_free = mw_free;
    pthread_mutex_unlock(&server->routes_mutex);
}

static void wf_server_free_rate_limit_entries(wf_rate_limit_entry *head) {
    wf_rate_limit_entry *cur = head;
    while (cur) {
        wf_rate_limit_entry *next = cur->next;
        free(cur->route_key);
        if (cur->rl) wf_rate_limiter_free(cur->rl);
        free(cur);
        cur = next;
    }
}

static wf_rate_limiter *
wf_server_find_route_rate_limiter(wf_xrpc_server *server, const char *method,
                                  const char *url) {
    if (!server || !method || !url) return NULL;
    char key[512];
    int n = snprintf(key, sizeof(key), "%s:%s", method, url);
    if (n < 0 || (size_t)n >= sizeof(key)) return NULL;
    pthread_mutex_lock(&server->rate_limit_mutex);
    for (wf_rate_limit_entry *e = server->rate_limit_entries; e; e = e->next) {
        if (e->route_key && strcmp(e->route_key, key) == 0) {
            pthread_mutex_unlock(&server->rate_limit_mutex);
            return e->rl;
        }
    }
    pthread_mutex_unlock(&server->rate_limit_mutex);
    return NULL;
}

/* Add a per-route rate limiter (method+url)
   Transfers ownership of 'rl' to the server */
wf_status wf_server_set_route_rate_limiter(wf_xrpc_server *server,
                                           const char *method, const char *url,
                                           wf_rate_limiter *rl) {
    wf_rate_limit_entry *entry;

    if (!server || !method || !url) {
        return WF_ERR_INVALID_ARG;
    }
    if (!rl) {
        return WF_OK;
    }
    entry = (wf_rate_limit_entry *)calloc(1, sizeof(*entry));
    if (!entry) {
        wf_rate_limiter_free(rl);
        return WF_ERR_ALLOC;
    }
    /* "GET:/xrpc/io.example.ping", matching the struct's documented format —
     * method included so a POST and a GET to the same path don't collide. */
    {
        size_t n = strlen(method) + 1 + strlen(url) + 1;
        entry->route_key = malloc(n);
        if (entry->route_key)
            snprintf(entry->route_key, n, "%s:%s", method, url);
    }
    if (!entry->route_key) {
        free(entry);
        wf_rate_limiter_free(rl);
        return WF_ERR_ALLOC;
    }
    entry->rl = rl;
    pthread_mutex_lock(&server->rate_limit_mutex);
    entry->next = server->rate_limit_entries;
    server->rate_limit_entries = entry;
    pthread_mutex_unlock(&server->rate_limit_mutex);
    return WF_OK;
}

void wf_xrpc_server_set_route_rate_limiter(wf_xrpc_server *server,
                                           const char *method, const char *url,
                                           wf_rate_limiter *rl) {
    if (!server) return;
    if (wf_server_set_route_rate_limiter(server, method, url, rl) != WF_OK) {
        if (rl) wf_rate_limiter_free(rl);
    }
}

/* Set the global IP-based rate limiter. The limiter is borrowed by the
   server: the caller retains ownership and is responsible for freeing it
   (typically after the server is destroyed). Passing NULL detaches it. */
void wf_xrpc_server_set_rate_limiter(wf_xrpc_server *server,
                                     wf_rate_limiter *rl) {
    if (!server) {
        return;
    }
    pthread_mutex_lock(&server->routes_mutex);
    server->rate_limiter = rl;
    pthread_mutex_unlock(&server->routes_mutex);
}

/**
 * Attach an owned global rate limiter. Unlike wf_xrpc_server_set_rate_limiter
 * (which borrows), the server takes ownership and frees it in
 * wf_xrpc_server_free. Passing NULL is a no-op.
 */
void wf_xrpc_server_set_rate_limiter_owned(wf_xrpc_server *server,
                                           wf_rate_limiter *rl) {
    if (!server || !rl) {
        return;
    }
    pthread_mutex_lock(&server->routes_mutex);
    if (server->rate_limiter_owned && server->rate_limiter_owned != rl) {
        wf_rate_limiter_free(server->rate_limiter_owned);
    }
    server->rate_limiter_owned = rl;
    server->rate_limiter = rl;
    pthread_mutex_unlock(&server->routes_mutex);
}
