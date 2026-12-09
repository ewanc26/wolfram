#include "wolfram/websocket.h"

#include "wolfram/log.h"

#include <curl/curl.h>
#include "tls_floor.h"

/* The handshake RNG hook reaches into libcurl's mbedTLS backend, as the XRPC
 * transport's does, so it is compiled only where that backend is the one in
 * use: the Wii U. */
#if defined(WOLFRAM_WIIU)
#define WOLFRAM_WS_MBEDTLS 1
#include <mbedtls/ssl.h>
#endif
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if !defined(_WIN32)
#include <poll.h>
#endif
#if defined(__APPLE__)
#include <fcntl.h>
#endif

#define WF_WEBSOCKET_MAX_MESSAGE (16u * 1024u * 1024u)

/* JetStream and other WebSocket users can be the first libcurl-backed
 * transport an application invokes. Keep WebSocket self-contained instead of
 * relying on XRPC having initialized libcurl first. */
static pthread_once_t curl_once = PTHREAD_ONCE_INIT;

static void wf_websocket_curl_global_init(void) {
    curl_global_init(CURL_GLOBAL_DEFAULT);
}

static void wf_websocket_curl_ensure_init(void) {
    pthread_once(&curl_once, wf_websocket_curl_global_init);
}

#if defined(__APPLE__)
/* Apple's system libcurl exposes the WebSocket API but does not advertise
 * ws/wss as transfer schemes, and its WS receive can park on an idle blocking
 * socket. Make the active descriptor non-blocking once the upgrade completes
 * so a quiet stream surfaces as CURLE_AGAIN instead of hanging. */
static void wf_websocket_make_nonblocking(CURL *curl) {
    curl_socket_t socket = CURL_SOCKET_BAD;
    if (curl_easy_getinfo(curl, CURLINFO_ACTIVESOCKET, &socket) != CURLE_OK ||
        socket == CURL_SOCKET_BAD)
        return;
    const int flags = fcntl(socket, F_GETFL, 0);
    if (flags >= 0) (void)fcntl(socket, F_SETFL, flags | O_NONBLOCK);
}
#endif

struct wf_websocket {
#if LIBCURL_VERSION_NUM >= 0x075600
    CURL *curl;
    unsigned char *pending;
    size_t pending_len;
    size_t pending_cap;
    wf_websocket_message_type pending_type;
    unsigned char *outgoing;
    size_t outgoing_len;
    size_t outgoing_offset;
#else
    int unused;
#endif
};

wf_status wf_websocket_send_text(wf_websocket *socket, const char *text,
                                 size_t text_len) {
    if (!socket || (!text && text_len) || text_len > WF_WEBSOCKET_MAX_MESSAGE)
        return WF_ERR_INVALID_ARG;
#if LIBCURL_VERSION_NUM >= 0x075600
    if (socket->outgoing) {
        if (socket->outgoing_len != text_len ||
            (text_len && memcmp(socket->outgoing, text, text_len) != 0))
            return WF_ERR_INVALID_ARG;
    } else {
        socket->outgoing = malloc(text_len ? text_len : 1);
        if (!socket->outgoing) return WF_ERR_ALLOC;
        if (text_len) memcpy(socket->outgoing, text, text_len);
        socket->outgoing_len = text_len;
    }
    do {
        size_t sent = 0;
        CURLcode result = curl_ws_send(
            socket->curl, socket->outgoing + socket->outgoing_offset,
            socket->outgoing_len - socket->outgoing_offset, &sent, 0,
            CURLWS_TEXT);
        socket->outgoing_offset += sent;
        if (result == CURLE_AGAIN) return WF_ERR_WOULD_BLOCK;
        if (result != CURLE_OK) {
            free(socket->outgoing);
            socket->outgoing = NULL;
            socket->outgoing_len = socket->outgoing_offset = 0;
            return WF_ERR_NETWORK;
        }
        if (!sent && socket->outgoing_offset < socket->outgoing_len)
            return WF_ERR_WOULD_BLOCK;
    } while (socket->outgoing_offset < socket->outgoing_len);
    free(socket->outgoing);
    socket->outgoing = NULL;
    socket->outgoing_len = socket->outgoing_offset = 0;
    return WF_OK;
#else
    (void)text;
    (void)text_len;
    return WF_ERR_INVALID_ARG;
#endif
}

#if defined(__APPLE__)
/* Apple's libcurl exports curl_ws_send/curl_ws_recv whether or not WebSockets
 * were compiled in. macOS 26's system libcurl 8.7.1 exports them, does not
 * list ws/wss in curl_version_info()->protocols, and answers
 * `Protocol "ws" not supported` (CURLE_UNSUPPORTED_PROTOCOL) to a ws:// URL.
 * Neither the symbols nor the protocol list can be trusted there, so ask
 * libcurl: attempt a connect to a closed loopback port. UNSUPPORTED_PROTOCOL
 * means no WebSocket support; any other outcome (connection refused) means
 * the scheme is handled. A Homebrew libcurl with WebSockets passes. */
static int wf_websocket_apple_result;
static char wf_websocket_apple_detail[160] = "runtime probe: not run";
static pthread_once_t apple_probe_once = PTHREAD_ONCE_INIT;

static void wf_websocket_apple_run_probe(void) {
    wf_websocket_curl_ensure_init();
    CURL *curl = curl_easy_init();
    if (!curl) return;
    curl_easy_setopt(curl, CURLOPT_URL, "ws://127.0.0.1:1/");
    curl_easy_setopt(curl, CURLOPT_CONNECT_ONLY, 2L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS, 2000L);
    CURLcode result = curl_easy_perform(curl);
    wf_websocket_apple_result = result != CURLE_UNSUPPORTED_PROTOCOL;
    snprintf(wf_websocket_apple_detail, sizeof wf_websocket_apple_detail,
             "runtime probe: ws:// connect to a closed loopback port answered "
             "%s (curl %d)",
             curl_easy_strerror(result), (int)result);
    WF_LOG_DEBUG("websocket", "Apple libcurl WebSocket probe: %s (curl %d)",
                 curl_easy_strerror(result), (int)result);
    curl_easy_cleanup(curl);
}
#endif

static int wf_websocket_protocol_supported(const char *wanted) {
#if LIBCURL_VERSION_NUM >= 0x075600
#if defined(__APPLE__)
    (void)wanted;
    pthread_once(&apple_probe_once, wf_websocket_apple_run_probe);
    return wf_websocket_apple_result;
#else
    const curl_version_info_data *info = curl_version_info(CURLVERSION_NOW);
    const char *const *protocol;
    if (!info || !info->protocols) return 0;
    for (protocol = info->protocols; *protocol; ++protocol) {
        if (strcmp(*protocol, wanted) == 0) return 1;
    }
    return 0;
#endif
#else
    (void)wanted;
    return 0;
#endif
}

int wf_websocket_supported(void) {
    return wf_websocket_protocol_supported("ws") ||
           wf_websocket_protocol_supported("wss");
}

const char *wf_websocket_support_detail(void) {
#if LIBCURL_VERSION_NUM >= 0x075600
#if defined(__APPLE__)
    pthread_once(&apple_probe_once, wf_websocket_apple_run_probe);
    return wf_websocket_apple_detail;
#else
    return wf_websocket_supported()
               ? "curl_version_info() lists the ws/wss protocols"
               : "curl_version_info() does not list ws or wss";
#endif
#else
    return "linked libcurl predates the WebSocket API (7.86.0)";
#endif
}

/* The TLS settings a caller can hand a handshake. Lives on the connect call's
 * stack: the callback only runs inside the blocking CONNECT_ONLY perform. */
struct wf_websocket_tls {
    wf_tls_rng_fn rng;
    void *rng_userdata;
};

#if defined(WOLFRAM_WS_MBEDTLS)
static CURLcode wf_websocket_tls_ctx_cb(CURL *curl, void *ssl_ctx,
                                        void *userdata) {
    (void)curl;
    const struct wf_websocket_tls *tls = userdata;
    if (!tls || !tls->rng || !ssl_ctx) return CURLE_OK;
    mbedtls_ssl_conf_rng((mbedtls_ssl_config *)ssl_ctx, tls->rng,
                         tls->rng_userdata);
    return CURLE_OK;
}
#endif

static wf_status wf_websocket_connect_impl(const char *url,
                                           const char *const *headers,
                                           size_t header_count,
                                           const char *ca_bundle,
                                           const struct wf_websocket_tls *tls,
                                           wf_websocket **out) {
    if (!url || !out ||
        (strncmp(url, "ws://", 5) != 0 && strncmp(url, "wss://", 6) != 0) ||
        (header_count && !headers)) {
        return WF_ERR_INVALID_ARG;
    }
    *out = NULL;
#if LIBCURL_VERSION_NUM >= 0x075600
    wf_websocket_curl_ensure_init();
    const char *protocol = strncmp(url, "wss://", 6) == 0 ? "wss" : "ws";
    if (!wf_websocket_protocol_supported(protocol)) return WF_ERR_INVALID_ARG;

    wf_websocket *socket = calloc(1, sizeof(*socket));
    if (!socket) return WF_ERR_ALLOC;
    socket->curl = curl_easy_init();
    if (!socket->curl) {
        free(socket);
        return WF_ERR_ALLOC;
    }
    wf_curl_set_tls_floor(socket->curl);
    /* Give libcurl the native ws/wss URL so it performs the RFC 6455 upgrade
     * itself. Earlier macOS builds rewrote wss to https and hand-built the
     * upgrade request; Apple's libcurl then rejected the peer's valid 101
     * response. Its own handshake accepts the same lowercase headers. */
    curl_easy_setopt(socket->curl, CURLOPT_URL, url);
    curl_easy_setopt(socket->curl, CURLOPT_CONNECT_ONLY, 2L);
    /* A stalled DNS/TLS/upgrade handshake must become a reconnectable
     * transport failure; otherwise a bounded Jetstream batch can hang before
     * it ever reaches curl_ws_recv. */
    curl_easy_setopt(socket->curl, CURLOPT_CONNECTTIMEOUT_MS, 10000L);
    /* Apple's libcurl can remain in TLS setup after the connect phase has
     * completed, so also bound this one blocking perform. Clear it after the
     * upgrade: the WebSocket itself is intentionally long-lived. */
    curl_easy_setopt(socket->curl, CURLOPT_TIMEOUT_MS, 15000L);
    curl_easy_setopt(socket->curl, CURLOPT_USERAGENT,
                     "wolfram/" WOLFRAM_VERSION_STRING);
    /* Same trust store and handshake RNG the XRPC transport uses. Without
     * them a wss:// upgrade on a console with no system store fails
     * verification, and the handshake draws from libcurl's own entropy. */
    if (ca_bundle) curl_easy_setopt(socket->curl, CURLOPT_CAINFO, ca_bundle);
#if defined(WOLFRAM_WS_MBEDTLS)
    if (tls && tls->rng) {
        curl_easy_setopt(socket->curl, CURLOPT_SSL_CTX_FUNCTION,
                         wf_websocket_tls_ctx_cb);
        curl_easy_setopt(socket->curl, CURLOPT_SSL_CTX_DATA, (void *)tls);
    }
#else
    (void)tls;
#endif

    struct curl_slist *header_list = NULL;
    for (size_t i = 0; i < header_count; i++) {
        if (!headers[i]) continue;
        struct curl_slist *next = curl_slist_append(header_list, headers[i]);
        if (!next) {
            curl_slist_free_all(header_list);
            curl_easy_cleanup(socket->curl);
            free(socket);
            return WF_ERR_ALLOC;
        }
        header_list = next;
    }
    if (header_list)
        curl_easy_setopt(socket->curl, CURLOPT_HTTPHEADER, header_list);

    /* CONNECT_ONLY completes the WS upgrade within this single perform call,
     * so the header list is not needed past it (curl does not retain it). */
    /* Diagnostics only: WOLFRAM_CURL_VERBOSE=1 makes libcurl narrate the
     * upgrade on stderr. The WebSocket upgrade carries no credentials of its
     * own, but caller-supplied headers (Jetstream, labelers) can, so never set
     * this in production. */
    if (getenv("WOLFRAM_CURL_VERBOSE"))
        curl_easy_setopt(socket->curl, CURLOPT_VERBOSE, 1L);
    CURLcode result = curl_easy_perform(socket->curl);
    /* The handshake is over; the stack-held TLS settings must not be reachable
     * from the handle after this call returns. */
#if defined(WOLFRAM_WS_MBEDTLS)
    curl_easy_setopt(socket->curl, CURLOPT_SSL_CTX_FUNCTION, NULL);
    curl_easy_setopt(socket->curl, CURLOPT_SSL_CTX_DATA, NULL);
#endif
    if (result != CURLE_OK)
        WF_LOG_DEBUG("websocket", "connect failed: %s (curl %d)",
                     curl_easy_strerror(result), (int)result);
#if defined(__APPLE__)
    if (result == CURLE_OK) wf_websocket_make_nonblocking(socket->curl);
#endif
    if (result == CURLE_OK)
        curl_easy_setopt(socket->curl, CURLOPT_TIMEOUT_MS, 0L);
    curl_slist_free_all(header_list);
    if (result != CURLE_OK) {
        curl_easy_cleanup(socket->curl);
        free(socket);
        return result == CURLE_UNSUPPORTED_PROTOCOL ? WF_ERR_UNSUPPORTED
                                                    : WF_ERR_NETWORK;
    }
    *out = socket;
    return WF_OK;
#else
    (void)url;
    (void)headers;
    (void)header_count;
    return WF_ERR_INVALID_ARG;
#endif
}

wf_status wf_websocket_connect_with_headers(const char *url,
                                            const char *const *headers,
                                            size_t header_count,
                                            wf_websocket **out) {
    return wf_websocket_connect_impl(url, headers, header_count, NULL, NULL,
                                     out);
}

wf_status
wf_websocket_connect_with_tls(const char *url, const char *const *headers,
                              size_t header_count, const char *ca_bundle,
                              wf_tls_rng_fn tls_rng, void *tls_rng_userdata,
                              wf_websocket **out) {
    struct wf_websocket_tls tls = {tls_rng, tls_rng_userdata};
    return wf_websocket_connect_impl(url, headers, header_count, ca_bundle,
                                     &tls, out);
}

wf_status wf_websocket_connect(const char *url, wf_websocket **out) {
    return wf_websocket_connect_impl(url, NULL, 0, NULL, NULL, out);
}

#if LIBCURL_VERSION_NUM >= 0x075600
static wf_status wf_websocket_append(wf_websocket *socket,
                                     const unsigned char *data, size_t len) {
    if (len > WF_WEBSOCKET_MAX_MESSAGE - socket->pending_len)
        return WF_ERR_PARSE;
    size_t needed = socket->pending_len + len + 1;
    if (needed > socket->pending_cap) {
        size_t cap = socket->pending_cap ? socket->pending_cap : 4096;
        while (cap < needed) cap *= 2;
        unsigned char *grown = realloc(socket->pending, cap);
        if (!grown) return WF_ERR_ALLOC;
        socket->pending = grown;
        socket->pending_cap = cap;
    }
    memcpy(socket->pending + socket->pending_len, data, len);
    socket->pending_len += len;
    socket->pending[socket->pending_len] = '\0';
    return WF_OK;
}

static void wf_websocket_discard_pending(wf_websocket *socket) {
    free(socket->pending);
    socket->pending = NULL;
    socket->pending_len = 0;
    socket->pending_cap = 0;
    socket->pending_type = 0;
}
#endif

wf_status wf_websocket_receive(wf_websocket *socket,
                               wf_websocket_message *out) {
    if (!socket || !out) return WF_ERR_INVALID_ARG;
    memset(out, 0, sizeof(*out));
#if LIBCURL_VERSION_NUM >= 0x075600
    unsigned char chunk[8192];
    for (;;) {
        size_t received = 0;
        const struct curl_ws_frame *meta = NULL;
        CURLcode result =
            curl_ws_recv(socket->curl, chunk, sizeof(chunk), &received, &meta);
        if (result == CURLE_AGAIN) {
#if !defined(_WIN32)
            /* Data may already be readable on the socket even though curl
             * returned CURLE_AGAIN; wait shortly on the descriptor so a busy
             * stream is retried inside this call instead of bouncing a
             * debatable WOULD_BLOCK up to the caller's own sleep cycle. */
            curl_socket_t active = CURL_SOCKET_BAD;
            if (curl_easy_getinfo(socket->curl, CURLINFO_ACTIVESOCKET,
                                  &active) == CURLE_OK &&
                active != CURL_SOCKET_BAD) {
                struct pollfd descriptor = {.fd = active, .events = POLLIN};
                if (poll(&descriptor, 1, 100) > 0 &&
                    (descriptor.revents & POLLIN))
                    continue;
            }
#endif
            return WF_ERR_WOULD_BLOCK;
        }
        if (result != CURLE_OK || !meta || (meta->flags & CURLWS_CLOSE)) {
            wf_websocket_discard_pending(socket);
            return WF_ERR_NETWORK;
        }
        if (meta->flags & (CURLWS_PING | CURLWS_PONG)) continue;
        if (!(meta->flags & (CURLWS_TEXT | CURLWS_BINARY))) {
            wf_websocket_discard_pending(socket);
            return WF_ERR_PARSE;
        }
        wf_websocket_message_type type = (meta->flags & CURLWS_TEXT)
                                             ? WF_WEBSOCKET_TEXT
                                             : WF_WEBSOCKET_BINARY;
        if (socket->pending_type && socket->pending_type != type) {
            wf_websocket_discard_pending(socket);
            return WF_ERR_PARSE;
        }
        socket->pending_type = type;
        wf_status status = wf_websocket_append(socket, chunk, received);
        if (status != WF_OK) {
            wf_websocket_discard_pending(socket);
            return status;
        }
        if (meta->bytesleft != 0 || (meta->flags & CURLWS_CONT)) continue;

        out->data = socket->pending;
        out->len = socket->pending_len;
        out->type = socket->pending_type;
        socket->pending = NULL;
        socket->pending_len = 0;
        socket->pending_cap = 0;
        socket->pending_type = 0;
        return WF_OK;
    }
#else
    return WF_ERR_INVALID_ARG;
#endif
}

wf_status wf_websocket_send_ping(wf_websocket *socket) {
    if (!socket) return WF_ERR_INVALID_ARG;
#if LIBCURL_VERSION_NUM >= 0x075600
    size_t sent = 0;
    CURLcode result = curl_ws_send(socket->curl, "", 0, &sent, 0, CURLWS_PING);
    if (result == CURLE_AGAIN) return WF_ERR_WOULD_BLOCK;
    if (result != CURLE_OK) return WF_ERR_NETWORK;
    return WF_OK;
#else
    return WF_ERR_INVALID_ARG;
#endif
}

void wf_websocket_message_free(wf_websocket_message *message) {
    if (!message) return;
    free(message->data);
    memset(message, 0, sizeof(*message));
}

void wf_websocket_free(wf_websocket *socket) {
    if (!socket) return;
#if LIBCURL_VERSION_NUM >= 0x075600
    size_t sent = 0;
    (void)curl_ws_send(socket->curl, "", 0, &sent, 0, CURLWS_CLOSE);
    curl_easy_cleanup(socket->curl);
    wf_websocket_discard_pending(socket);
    free(socket->outgoing);
#endif
    free(socket);
}
