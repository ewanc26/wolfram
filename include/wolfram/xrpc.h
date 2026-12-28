/**
 * xrpc.h — low-level XRPC client.
 *
 * Handles the wire-level mechanics of com.atproto's XRPC transport:
 * building `xrpc/{query,procedure}` requests over HTTP, attaching
 * bearer auth, and returning raw response bodies for the caller (or a
 * higher-level layer) to decode.
 *
 * This module does not know about lexicons, JSON schemas, or specific
 * NSIDs beyond the string you hand it. That belongs to a generated
 * layer built on top of this.
 */

#ifndef WOLFRAM_XRPC_H
#define WOLFRAM_XRPC_H

#include <stddef.h>

#include "wolfram/rate_limit.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Result/error codes returned by wolfram functions. This is the single
 *  canonical status enum; `wf_error` (in _result.h) is a typedef alias of it.
 */
typedef enum wf_status {
    WF_OK = 0,
    WF_ERR_INVALID_ARG = 1,
    WF_ERR_ALLOC = 2,
    WF_ERR_NETWORK = 3,
    WF_ERR_HTTP = 4, /* transport succeeded, server returned non-2xx */
    WF_ERR_PARSE = 5,
    WF_ERR_NOT_FOUND = 6,
    WF_ERR_WOULD_BLOCK = 7, /* non-blocking transport has no data ready yet */
    WF_ERR_DID_RESOLVE = 8,
    WF_ERR_DID_DOCUMENT_NOT_FOUND = 9,
    WF_ERR_HANDLE_RESOLVE = 10,
    WF_ERR_HANDLE_DOCUMENT_NOT_FOUND = 11,
    WF_ERR_HANDLE_TTL_EXPIRED = 12,
    WF_ERR_HANDLE_CACHE_KEY = 13,
    WF_ERR_CRYPTO = 14,
    WF_ERR_VALIDATION = 15,
    WF_ERR_STATE = 16,
    WF_ERR_CONFIG = 17,
    WF_ERR_TIMEOUT = 18,
    WF_ERR_UNSUPPORTED = 19,
    WF_ERR_PERMISSION = 20,
    WF_ERR_RATE_LIMIT = 21, /* rate limiter rejected the request */
    WF_ERR_AUTH =
        27, /* server rejected the credentials and no refresh fixed it */
    WF_ERR_DUPLICATE = 22,
    WF_ERR_CONFLICT = 23,
    WF_ERR_NOT_IMPLEMENTED = 24,
    WF_ERR_INTERNAL = 25,
    WF_ERR_UNKNOWN = 26,
    /* The TLS handshake or certificate verification failed (the peer was
     * reached, but the secure channel could not be set up). Reported by the
     * libcurl transport; console and Mac OS 9 transports still report these
     * failures as WF_ERR_NETWORK until they are verified on hardware. */
    WF_ERR_TLS = 28
} wf_status;

/** Opaque XRPC client. Holds the service base URL, auth state, and
 *  the underlying transport handle (libcurl, currently). */
typedef struct wf_xrpc_client wf_xrpc_client;

/** A raw HTTP response. `body` is heap-owned; free with wf_response_free. */
typedef struct wf_response {
    long status;
    char *body;
    size_t body_len;
    char *dpop_nonce; /* optional owned DPoP-Nonce response header */
    char *set_cookie; /* optional owned Set-Cookie response header */
    /* Optional owned Location response header. Populated on a redirect (3xx)
     * response even though that status makes the call return WF_ERR_HTTP —
     * telling a 3xx apart from another 3xx that went somewhere else is
     * exactly the situation a caller reads this field to resolve. */
    char *location;
    /* Parsed RateLimit-* response headers (see rate_limit.h). Zeroed when the
     * response carried none, or when this transport does not parse them. */
    wf_rate_limit rate_limit;
    /* Owned storage behind wf_response_header; do not read it directly. NULL
     * unless the client captures headers (see
     * wf_xrpc_client_set_capture_headers). */
    char *header_block;
    /* The Date response header as Unix seconds, or 0 when there was none or
     * this transport does not parse it. Only the libcurl transport does. */
    unsigned long server_date;
} wf_response;

typedef struct wf_http_header {
    const char *name;
    const char *value;
} wf_http_header;

/** Most bytes of captured headers one response holds. */
#define WF_RESPONSE_MAX_HEADER_BYTES 65536

/**
 * The value of response header `name`, matched case-insensitively. A repeated
 * field comes back as one value joined with ", " in the order received
 * (RFC 9110 §5.3), which is the form RFC 9421 signs; that join is wrong for
 * Set-Cookie, so read `set_cookie` for it. Caller frees *out.
 * WF_ERR_NOT_FOUND when the field is absent or no headers were captured.
 */
wf_status wf_response_header(const wf_response *res, const char *name,
                             char **out);

/**
 * Add one header to a response. Transports use it, and so does a test handler
 * (wf_xrpc_set_handler) that wants wf_response_header to see something. The
 * response must be zeroed or already hold headers added this way.
 * WF_ERR_INVALID_ARG for a name that is not a field name or a value holding a
 * line break; WF_ERR_VALIDATION past WF_RESPONSE_MAX_HEADER_BYTES.
 */
wf_status wf_response_add_header(wf_response *res, const char *name,
                                 const char *value);

/** A single UTF-8 XRPC query parameter. Names and values are URL-encoded. */
typedef struct wf_xrpc_param {
    const char *name;
    const char *value;
} wf_xrpc_param;

/**
 * Create a client bound to a PDS/service base URL, e.g.
 * "https://bsky.social" or a self-hosted PDS such as
 * "https://eurosky.social".
 *
 * Returns NULL on allocation failure.
 */
wf_xrpc_client *wf_xrpc_client_new(const char *service_base_url);

/** Free a client created with wf_xrpc_client_new. Safe to call with NULL. */
void wf_xrpc_client_free(wf_xrpc_client *client);

/**
 * Attach a bearer token (access JWT or service auth token) to all
 * subsequent requests on this client. Pass NULL to clear it.
 */
void wf_xrpc_client_set_auth(wf_xrpc_client *client, const char *access_jwt);

/** Service id of the Bluesky chat service in its DID document. */
#define WF_PROXY_SERVICE_CHAT "bsky_chat"
/** Service id of a labeler (moderation service) in its DID document. */
#define WF_PROXY_SERVICE_LABELER "atproto_labeler"

/**
 * Build the value of an atproto-proxy header, "<did>#<service id>", e.g.
 * wf_xrpc_proxy_identifier("did:web:api.bsky.chat", WF_PROXY_SERVICE_CHAT)
 * for DMs, or a labeler's DID with WF_PROXY_SERVICE_LABELER for its views.
 * A leading '#' on `service_id` is accepted. *out is caller-owned (free()).
 *
 * Forms and encoding are described in docs/service-proxying.md.
 *
 * WF_ERR_INVALID_ARG unless the result is a well-formed reference: a "did:"
 * prefix, exactly one '#', both sides non-empty, and no control characters
 * or spaces (which could otherwise inject a header). *out is NULL on error.
 */
wf_status wf_xrpc_proxy_identifier(const char *did, const char *service_id,
                                   char **out);

/** 1 when `value` would be accepted as an atproto-proxy value, else 0. */
int wf_xrpc_proxy_identifier_valid(const char *value);

/** Longest service-auth audience getServiceAuth accepts. */
#define WF_SERVICE_AUDIENCE_MAX 2048

/**
 * 1 when `aud` can name the service a service-auth token is for, else 0.
 *
 * Either a bare DID ("did:web:feed.example") or a DID with one service
 * fragment ("did:web:api.bsky.chat#bsky_chat"), at most
 * WF_SERVICE_AUDIENCE_MAX bytes, with no control characters or spaces. Write
 * the '#' as it is: the library percent-encodes query values, so "%23" is
 * refused rather than sent as "%2523". Other percent escapes are part of the
 * DID (a did:web port is "%3A") and pass. See docs/service-proxying.md.
 */
int wf_xrpc_audience_valid(const char *aud);

/**
 * Direct every request from this client at a service through the account's
 * PDS by sending the atproto service-proxying header.
 *
 * `proxy_did` is the service identifier of the form "<did>#<service>", e.g.
 * "did:web:api.bsky.chat#bsky_chat" for the chat service. When set, every
 * request carries `atproto-proxy: <proxy_did>`; the PDS named by the
 * client's base URL forwards the (authenticated) request to that service.
 * This is the documented way to reach the centralized chat (chat.bsky.*)
 * and Ozone moderation (tools.ozone.*) APIs. Pass NULL to clear it.
 *
 * The value is copied. The header is sent on XRPC queries and procedures
 * but never on wf_http_get_public, which does not carry client credentials.
 * A value that is not "<did>#<service id>" (see wf_xrpc_proxy_identifier),
 * including one with a control character, is refused with
 * WF_ERR_INVALID_ARG. Returns WF_ERR_ALLOC on allocation failure. The
 * previous value is kept on either error.
 */
wf_status wf_xrpc_client_set_proxy(wf_xrpc_client *client,
                                   const char *proxy_did);

/* The "<did>#<service>" identifier set by wf_xrpc_client_set_proxy, or NULL
 * when none is set. Borrowed: valid until the next set or free. Lets a caller
 * that sends its own requests through this client's base URL apply the same
 * atproto-proxy header. */
const char *wf_xrpc_client_get_proxy(const wf_xrpc_client *client);

/**
 * Name the labelers whose labels the AppView should attach to the views this
 * client fetches, by sending `atproto-accept-labelers`. Without it the
 * AppView applies only its own defaults, so labels from a labeler the
 * account subscribes to never arrive.
 *
 * `labelers` is the header value: a comma-separated list of labeler DIDs,
 * each optionally followed by ";redact" (for one whose takedowns the client
 * honours as removals). NULL or "" clears it. A value with a control
 * character is refused with WF_ERR_INVALID_ARG and the previous value kept,
 * so it cannot inject a header. Copied; sent on XRPC queries and procedures,
 * never on wf_http_get_public. WF_ERR_ALLOC keeps the previous value too.
 */
wf_status wf_xrpc_client_set_accept_labelers(wf_xrpc_client *client,
                                             const char *labelers);

/* The value set by wf_xrpc_client_set_accept_labelers, or NULL. Borrowed:
 * valid until the next set or free. */
const char *wf_xrpc_client_get_accept_labelers(const wf_xrpc_client *client);

/** Default cap on a buffered HTTP response body (256 MiB). */
#define WF_XRPC_DEFAULT_MAX_RESPONSE_BYTES ((size_t)256 * 1024 * 1024)

/**
 * Cap the size of an HTTP response body this client will buffer. A response
 * that runs past the cap aborts the transfer and the call returns
 * WF_ERR_NETWORK, so a hostile or broken server cannot stream an unbounded
 * body into memory. 0 restores the default
 * (WF_XRPC_DEFAULT_MAX_RESPONSE_BYTES). Raise it for callers that fetch
 * repositories or blobs larger than the default.
 */
void wf_xrpc_client_set_max_response_bytes(wf_xrpc_client *client,
                                           size_t max_bytes);

/**
 * Keep the headers of each response on this client, for wf_response_header.
 * Off by default. While on, every populated wf_response owns an allocation
 * that only wf_response_free releases, so free responses with it rather than
 * by hand. Only the final response of a redirect chain is kept, and trailers
 * are not. A response whose headers exceed WF_RESPONSE_MAX_HEADER_BYTES keeps
 * none, so a check that needs one fails.
 *
 * Applies to synchronous and asynchronous requests. WF_ERR_UNSUPPORTED on the
 * socket transports (Wii, Windows and Classic Mac OS 9), which do not capture
 * headers.
 */
wf_status wf_xrpc_client_set_capture_headers(wf_xrpc_client *client,
                                             int capture);

/** Default cap on redirects followed by one request. */
#define WF_XRPC_DEFAULT_MAX_REDIRECTS 5

/**
 * Override the User-Agent sent by this client (default "wolfram/<version>").
 * NULL or "" restores the default. The string is copied.
 */
wf_status wf_xrpc_client_set_user_agent(wf_xrpc_client *client,
                                        const char *user_agent);

/**
 * Refuse anything but https. When enabled, a request whose URL is not
 * https:// fails with WF_ERR_INVALID_ARG before any connection is made, and
 * libcurl is restricted to https for redirects too, so a redirect to plain
 * http fails the transfer (WF_ERR_NETWORK). Meant for clients that fetch
 * URLs handed over by a remote party (avatars, link cards), where a
 * downgrade would leak what is being read. Off by default: PDSes on a LAN
 * legitimately use http.
 */
void wf_xrpc_client_set_https_only(wf_xrpc_client *client, int https_only);

/**
 * Cap the redirects one request follows. 0 disables following; a negative
 * value restores WF_XRPC_DEFAULT_MAX_REDIRECTS. Exceeding the cap fails the
 * request with WF_ERR_NETWORK.
 */
void wf_xrpc_client_set_max_redirects(wf_xrpc_client *client,
                                      long max_redirects);

/**
 * Overall deadline for one request, connect through last byte, in
 * milliseconds. 0 (the default) means no overall deadline: only the connect
 * timeout and the low-speed stall abort apply, which is right for large
 * transfers but not for callers that would rather give up than wait. A
 * request that hits the deadline fails with WF_ERR_NETWORK.
 */
void wf_xrpc_client_set_total_timeout_ms(wf_xrpc_client *client,
                                         long timeout_ms);

/**
 * Set a custom CA bundle path for TLS verification. When non-NULL, libcurl
 * uses this PEM file instead of the system default. Pass NULL to restore
 * default system CA behavior.
 */
void wf_xrpc_client_set_ca_bundle(wf_xrpc_client *client, const char *path);

/**
 * Application-supplied random number generator for the TLS handshake.
 *
 * Writes `len` bytes to `output` and returns 0 on success, non-zero on
 * failure. The signature deliberately matches mbedTLS's `f_rng` convention so
 * it can be installed directly, without a shim.
 */
typedef int (*wf_tls_rng_fn)(void *userdata, unsigned char *output, size_t len);

/**
 * True when this build can actually honour wf_xrpc_client_set_tls_rng: the
 * hook is compiled in AND the linked libcurl really is using mbedTLS.
 */
int wf_xrpc_tls_rng_supported(void);

/**
 * Replace the RNG libcurl's mbedTLS backend uses for the TLS handshake —
 * client randoms, ephemeral key agreement, and anything else drawn during it.
 *
 * This exists for platforms whose mbedTLS has no usable entropy source of its
 * own. The Wii U is the motivating case: devkitPro's portlib builds mbedTLS
 * with MBEDTLS_NO_PLATFORM_ENTROPY and supplies an `mbedtls_hardware_poll`
 * that is `srand(OSGetSystemTick()); rand()` per byte, so every handshake is
 * seeded from the console's uptime. That poll cannot be overridden at link
 * time — it lives in the same translation unit that registers it, so a
 * competing definition collides and --wrap does not touch an intra-unit
 * reference — and libcurl owns the mbedTLS entropy context, so an application
 * has no other way in.
 *
 * Callers on such a platform are expected to pass a properly seeded DRBG. Note
 * what this does NOT do: it does not affect certificate verification (see
 * wf_xrpc_client_set_ca_bundle), and it does not affect any other mbedTLS
 * consumer in the process.
 *
 * `fn` is called from whichever thread issues the request, so it must be
 * thread-safe if the client is used from more than one. Pass NULL to restore
 * libcurl's own RNG.
 *
 * Returns WF_ERR_INVALID_ARG for a NULL client, and WF_ERR_UNSUPPORTED when
 * this build cannot honour it (see wf_xrpc_tls_rng_supported) — rather than a
 * silent no-op that would leave a caller believing its RNG was in use.
 */
wf_status wf_xrpc_client_set_tls_rng(wf_xrpc_client *client, wf_tls_rng_fn fn,
                                     void *userdata);

/**
 * Re-point the client at a new service/PDS base URL (e.g. after discovering
 * the account's PDS from its DID document). A trailing slash is stripped.
 * Existing auth state is preserved. Returns WF_ERR_INVALID_ARG for a NULL/empty
 * URL and WF_ERR_ALLOC on allocation failure (the old URL is kept on failure).
 */
wf_status wf_xrpc_client_set_base_url(wf_xrpc_client *client,
                                      const char *service_base_url);

/**
 * Refresh callback used for transparent auth retry.
 *
 * Invoked by the transport when an authenticated request is rejected with an
 * expired/invalid access token (HTTP 401, or an XRPC error body of
 * "ExpiredToken"/"InvalidToken"). The callback must attempt to obtain a fresh
 * access token and install it on the client (via wf_xrpc_client_set_auth),
 * returning WF_OK on success. On WF_OK the transport re-issues the original
 * request exactly once with the refreshed credentials.
 */
typedef wf_status (*wf_xrpc_refresh_fn)(void *userdata);

/**
 * Install a refresh handler that enables one automatic refresh+retry on an
 * expired/invalid token. Pass NULL for `fn` to disable. The transport guards
 * against re-entrancy, so the callback may itself issue requests (typically on
 * a different client) without triggering a nested refresh.
 */
void wf_xrpc_client_set_refresh_handler(wf_xrpc_client *client,
                                        wf_xrpc_refresh_fn fn, void *userdata);

/**
 * Issue an `xrpc/{nsid}` GET (query).
 *
 * `query_string` is the already-encoded query component (without the
 * leading '?'), or NULL for no parameters. Caller owns encoding for
 * now — a params builder can come later.
 *
 * On WF_OK, `out` is populated and must be released with
 * wf_response_free.
 */
wf_status wf_xrpc_query(wf_xrpc_client *client, const char *nsid,
                        const char *query_string, wf_response *out);

/**
 * Issue an XRPC query from unencoded name/value parameters.
 *
 * Encoding remains in the transport layer so higher-level protocol APIs do
 * not need to construct URLs. NULL parameter values are rejected.
 */
wf_status wf_xrpc_query_params(wf_xrpc_client *client, const char *nsid,
                               const wf_xrpc_param *params, size_t param_count,
                               wf_response *out);

/**
 * Issue an `xrpc/{nsid}` POST (procedure).
 *
 * `json_body` is a raw, already-serialised JSON payload, or NULL for
 * an empty body. Sets Content-Type: application/json.
 */
wf_status wf_xrpc_procedure(wf_xrpc_client *client, const char *nsid,
                            const char *json_body, wf_response *out);

/**
 * Issue an XRPC query through a named service, then restore the client's
 * proxy. `proxy_did` is "<did>#<service>" (for example
 * "did:web:api.colibri.social#colibri_appview"). NULL leaves the client's
 * own proxy in place for this call.
 *
 * A non-NULL `proxy_did` replaces the client's own proxy for this call only.
 * The saved proxy is put back afterwards on every path, success or failure,
 * so a later call cannot inherit the route. Same parameter rules as
 * wf_xrpc_query_params. Returns WF_ERR_ALLOC if the saved proxy cannot be
 * copied; the call is not made in that case.
 */
wf_status wf_xrpc_query_params_via(wf_xrpc_client *client,
                                   const char *proxy_did, const char *nsid,
                                   const wf_xrpc_param *params,
                                   size_t param_count, wf_response *out);

/**
 * As wf_xrpc_query_params_via, for an `xrpc/{nsid}` POST with a JSON body
 * (see wf_xrpc_procedure).
 */
wf_status wf_xrpc_procedure_via(wf_xrpc_client *client, const char *proxy_did,
                                const char *nsid, const char *json_body,
                                wf_response *out);

/**
 * Issue an `xrpc/{nsid}` POST with a binary body.
 *
 * `data` must point to `data_len` bytes and `content_type` is used as the
 * request Content-Type (for example, "image/jpeg"). The response body is
 * JSON and returned in `out->body`.
 */
wf_status wf_xrpc_upload_blob(wf_xrpc_client *client, const char *nsid,
                              const void *data, size_t data_len,
                              const char *content_type, wf_response *out);

/**
 * Issue an `xrpc/{nsid}` POST with a binary body and encoded query parameters.
 *
 * Parameter names and values are percent-encoded exactly as for
 * `wf_xrpc_query_params`. Repeated names are preserved in input order.
 */
wf_status wf_xrpc_upload_blob_params(wf_xrpc_client *client, const char *nsid,
                                     const wf_xrpc_param *params,
                                     size_t param_count, const void *data,
                                     size_t data_len, const char *content_type,
                                     wf_response *out);

/** Release a response's owned buffer. Safe to call on a zeroed struct. */
void wf_response_free(wf_response *res);

/**
 * Decode the atproto XRPC error envelope `{ "error": <str>, "message": <str> }`
 * from a non-OK `wf_response` (i.e. one whose `status >= 400`, typically
 * produced with `WF_ERR_HTTP`).
 *
 * On success returns WF_OK and, for each non-NULL `out_error`/`out_message`,
 * sets it to a caller-owned string (free() it) copied from the envelope.
 * Either field may be absent on the wire; a missing field yields a NULL out
 * pointer without failing the call.
 *
 * Returns WF_ERR_NOT_FOUND if the body is not a JSON object or carries no
 * `error` member (i.e. no envelope), and WF_ERR_PARSE if the envelope is
 * present but malformed. Both `out_error` and `out_message` are left NULL on
 * any non-WF_OK return. Safe to call regardless of `resp->status`.
 */
wf_status wf_xrpc_error(const wf_response *resp, char **out_error,
                        char **out_message);

/**
 * Returns the XRPC error message from the client's most recent request, or
 * NULL if that request succeeded or carried no error envelope. The returned
 * pointer is owned by the client and stays valid until the next request on
 * the same client or until the client is freed — copy it if you need to keep
 * it longer.
 */
const char *wf_xrpc_last_error(const wf_xrpc_client *client);

/**
 * HTTP status of the client's most recent request, or 0 if it got no response
 * (or `client` is NULL). It covers the same requests as wf_xrpc_last_error:
 * not wf_http_get_public or asynchronous ones. Read it after a call returned
 * WF_ERR_HTTP and pass it to wf_failure_classify, so that a method the server
 * does not implement (501) is told apart from a failing server:
 *
 *     wf_failure_classify(st, wf_xrpc_last_http_status(client), NULL)
 *
 * Calls that make several requests leave the status of the last one.
 */
long wf_xrpc_last_http_status(const wf_xrpc_client *client);

/**
 * Latest RateLimit-* budget this client saw, copied under its lock. A zeroed
 * value means the last request carried no usable RateLimit headers, failed
 * before a response arrived, or this transport does not parse them (the
 * libcurl transport does; the Wii and Mac OS 9 transports report unknown).
 * Check `present` before reading any field. The response itself also carries
 * the budget it parsed, so a caller can keep a per-response value instead.
 * Async requests do not update this readback: their worker can outlive the
 * client, so read the budget from the pending response instead.
 */
wf_rate_limit wf_xrpc_client_get_rate_limit(const wf_xrpc_client *client);

/**
 * Perform a generic HTTP GET with extra headers.
 *
 * Uses the client's transport and auth settings. `url` must be a complete
 * absolute URL.
 *
 * On WF_OK, `out` is populated and must be released with `wf_response_free`.
 */
wf_status wf_http_get_with_headers(wf_xrpc_client *client, const char *url,
                                   const wf_http_header *extra,
                                   size_t extra_count, wf_response *out);

/**
 * Returns a copy of the client's base URL.
 * The caller owns the returned string and must free it.
 */
char *wf_xrpc_get_base_url(wf_xrpc_client *client);

/** Perform a generic HTTP GET to an arbitrary URL (not an XRPC endpoint).
 *
 * Uses the client's transport and auth settings. `url` must be a complete
 * absolute URL. On WF_OK, `out` is populated and must be released with
 * wf_response_free.
 */
wf_status wf_http_get(wf_xrpc_client *client, const char *url,
                      wf_response *out);

/**
 * Like wf_http_get, but caps this one response body at `max_bytes` instead of
 * the client's wf_xrpc_client_set_max_response_bytes limit (0 keeps the
 * client's limit). Use it for documents that are small by nature -- DID
 * documents, handle well-known files, PLC log entries -- so a hostile server
 * cannot make the caller buffer or process far more than it should. A body
 * past the cap aborts the transfer and returns WF_ERR_NETWORK.
 */
wf_status wf_http_get_limited(wf_xrpc_client *client, const char *url,
                              size_t max_bytes, wf_response *out);

/**
 * Unauthenticated GET of an absolute https:// URL, for public CDN content
 * (avatars, thumbnails). Uses the client's CA bundle, TLS RNG hook and
 * response-size settings but NEVER sends the client's Authorization header,
 * and does not touch the client's state, so it is safe alongside other
 * requests on the same client. `max_bytes` caps the body (0 keeps the client's
 * limit; overrun returns WF_ERR_NETWORK). Both the URL and every redirect hop
 * must be https, with at most 3 redirects. Non-https URLs return
 * WF_ERR_INVALID_ARG. On WF_OK or WF_ERR_HTTP, `out` is populated and must be
 * freed with wf_response_free.
 */
wf_status wf_http_get_public(wf_xrpc_client *client, const char *url,
                             size_t max_bytes, wf_response *out);

/**
 * Perform a generic HTTP POST. This is the transport primitive used by
 * non-XRPC protocols such as OAuth. On WF_OK or WF_ERR_HTTP, `out` is
 * populated (including an optional DPoP-Nonce) and must be freed.
 */
wf_status wf_http_post(wf_xrpc_client *client, const char *url,
                       const char *content_type, const char *body,
                       const wf_http_header *headers, size_t header_count,
                       wf_response *out);

/**
 * Upload a binary blob to `xrpc/{nsid}` with explicit request headers.
 *
 * Identical to `wf_xrpc_upload_blob` but lets the caller supply extra
 * headers (for example an `Authorization` and `DPoP` proof), since the
 * transport does not otherwise know about session auth. On WF_OK or
 * WF_ERR_HTTP, `out` is populated and must be freed.
 */
wf_status wf_xrpc_upload_blob_with_headers(
    wf_xrpc_client *client, const char *nsid, const void *data, size_t data_len,
    const char *content_type, const wf_http_header *headers,
    size_t header_count, wf_response *out);

/**
 * Test/diagnostic seam: install a handler that replaces real network I/O for
 * every request issued on this client. Intended for offline unit tests;
 * production code must never install a handler. Pass NULL for `fn` to restore
 * the real transport.
 *
 * When a handler is installed it receives the full request (method, URL,
 * content type, body, and headers) and is responsible for populating `out`
 * (owned `body`/`dpop_nonce`) and returning WF_OK for a 2xx response or
 * WF_ERR_HTTP for a non-2xx response. The handler still runs inside the
 * transport module, so network I/O remains isolated to xrpc.c.
 */
typedef wf_status (*wf_xrpc_handler_fn)(void *userdata, const char *method,
                                        const char *url,
                                        const char *content_type,
                                        const char *body, size_t body_len,
                                        const wf_http_header *headers,
                                        size_t header_count, wf_response *out);
void wf_xrpc_set_handler(wf_xrpc_client *client, wf_xrpc_handler_fn fn,
                         void *userdata);

/**
 * An in-flight asynchronous XRPC request. Created by wf_xrpc_query_async or
 * wf_xrpc_procedure_async; the caller owns the handle and must release it with
 * wf_xrpc_pending_free. The underlying request runs on a worker thread.
 */
typedef struct wf_xrpc_pending wf_xrpc_pending;

/**
 * Issue an XRPC query asynchronously. Returns WF_OK and sets `*out` to a
 * pending handle on success. The handle is owned by the caller; free with
 * wf_xrpc_pending_free. Safe to call from any thread; the client takes a
 * config snapshot so concurrent setter calls do not affect an in-flight
 * request.
 */
wf_status wf_xrpc_query_async(wf_xrpc_client *client, const char *nsid,
                              const char *query_string, wf_xrpc_pending **out);

/**
 * Issue an XRPC procedure asynchronously. `json_body` is sent verbatim as
 * the request body with Content-Type `application/json`. See
 * wf_xrpc_query_async for ownership and threading semantics.
 */
wf_status wf_xrpc_procedure_async(wf_xrpc_client *client, const char *nsid,
                                  const char *json_body, wf_xrpc_pending **out);

/**
 * Block until the pending request completes (or is cancelled). Returns the
 * request's final wf_status. Safe to call from any thread.
 */
wf_status wf_xrpc_pending_wait(wf_xrpc_pending *p);

/**
 * Retrieve the completed response from a pending handle. Moves ownership of
 * `out` to the caller (must be freed with wf_response_free). Returns
 * WF_ERR_WOULD_BLOCK if the request has not completed yet.
 */
wf_status wf_xrpc_pending_result(wf_xrpc_pending *p, wf_response *out);

/**
 * Request cancellation of a pending handle. The worker checks the flag
 * before performing network I/O; if it has not started yet the handle is
 * marked done immediately. Safe to call from any thread.
 */
void wf_xrpc_pending_cancel(wf_xrpc_pending *p);

/**
 * Free a pending handle. If the worker is still running, blocks until it
 * finishes. Unlinks the handle from the client's pending list. Safe to call
 * with NULL.
 */
void wf_xrpc_pending_free(wf_xrpc_pending *p);

#ifdef __cplusplus
}
#endif

#endif /* WOLFRAM_XRPC_H */
