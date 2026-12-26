/*
 * A GET whose body is handed to the caller as it arrives, made without the
 * client's credentials.
 */
#ifndef WOLFRAM_TRANSPORT_STREAM_H
#define WOLFRAM_TRANSPORT_STREAM_H

#include "wolfram/xrpc.h"

#include <stdlib.h>

typedef struct wf_stream_sink {
    /* Called once, before any body, for a 2xx response. content_range is NULL
     * without that header; content_length is -1 when unknown. until_close is
     * set when only the connection closing ends the body (HTTP/1.x with
     * neither a length nor chunking), so a cut one looks complete. */
    wf_status (*begin)(void *ctx, long status, const char *content_range,
                       long long content_length, int until_close);
    /* Called for each chunk of a 2xx body. Anything but WF_OK aborts the
     * transfer and becomes the result. */
    wf_status (*write)(void *ctx, const unsigned char *data, size_t len);
    void *ctx;
} wf_stream_sink;

/* Hand a whole response, as a handler returns one, to the sink. */
static inline wf_status wf_stream_from_response(const wf_stream_sink *sink,
                                                wf_response *out) {
    char *content_range = NULL;
    (void)wf_response_header(out, "Content-Range", &content_range);
    wf_status status = sink->begin(sink->ctx, out->status, content_range,
                                   (long long)out->body_len, 0);
    free(content_range);
    if (status == WF_OK && out->body_len)
        status = sink->write(sink->ctx, (const unsigned char *)out->body,
                             out->body_len);
    free(out->body);
    out->body = NULL;
    out->body_len = 0;
    return status;
}

/*
 * GET <base URL><path>, with `range` as the Range header when not NULL. A
 * non-2xx body is kept in `out` (up to 64 KiB) and never reaches the sink; a
 * 2xx one reaches the sink only, so out->body stays NULL. The client's
 * response size cap does not apply to it. Redirects are limited as for
 * lookups (see lookup.h).
 *
 * The Wii transport cannot stream: without a handler it returns
 * WF_ERR_UNSUPPORTED before connecting.
 */
wf_status wf_http_get_stream(wf_xrpc_client *client, const char *path,
                             const char *range, const wf_stream_sink *sink,
                             wf_response *out);

#endif
