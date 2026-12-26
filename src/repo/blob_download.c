/*
 * Streaming, resumable com.atproto.sync.getBlob. The size is checked as the
 * bytes arrive and the SHA-256 against the CID at the end; see sync.h.
 */
#include "wolfram/sync.h"

#include "wolfram/repo/cid.h"
#include "wolfram/syntax.h"
#include "wolfram/update.h"

#include "../transport/percent.h"
#include "../transport/stream.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define WF_CID_RAW_CODEC 0x55
#define WF_CID_DIGEST_OFFSET 4 /* version, codec, hash, length */

struct wf_blob_download {
    char *path; /* "/xrpc/com.atproto.sync.getBlob?did=..&cid=.." */
    unsigned char expected[WF_SHA256_DIGEST_LEN];
    uint64_t expected_size; /* 0 = unknown */
    uint64_t max_size;
    uint64_t received;
    wf_sha256 sha; /* over the `received` bytes */
    int finished;  /* verified, or failed for good */

    /* One call to run(). */
    wf_blob_write_fn write;
    void *userdata;
    uint64_t skip;   /* bytes of this response already delivered */
    uint64_t total;  /* size a 206 announced, 0 = unknown */
    int until_close; /* a cut reply would have looked complete */
    wf_status fatal;
};

/* Decimal digits at *p, which is left after them. */
static int blob_number(const char **p, uint64_t *out) {
    const char *s = *p;
    uint64_t value = 0;
    if (*s < '0' || *s > '9') return 0;
    for (; *s >= '0' && *s <= '9'; s++) {
        unsigned int digit = (unsigned int)(*s - '0');
        if (value > (UINT64_MAX - digit) / 10) return 0;
        value = value * 10 + digit;
    }
    *p = s;
    *out = value;
    return 1;
}

/* "bytes <start>-<end>/<total or *>" */
static int blob_content_range(const char *value, uint64_t *start,
                              uint64_t *total) {
    uint64_t end = 0;
    if (!value || strncmp(value, "bytes ", 6) != 0) return 0;
    value += 6;
    if (!blob_number(&value, start) || *value++ != '-') return 0;
    if (!blob_number(&value, &end) || *value++ != '/' || end < *start) return 0;
    *total = 0;
    if (strcmp(value, "*") == 0) return 1;
    return blob_number(&value, total) && *value == '\0' && end < *total;
}

/* A length the server announced for the whole blob. */
static wf_status blob_check_total(wf_blob_download *d, uint64_t total) {
    if (total > d->max_size ||
        (d->expected_size && total != d->expected_size)) {
        d->fatal = WF_ERR_VALIDATION;
        return WF_ERR_VALIDATION;
    }
    return WF_OK;
}

static wf_status blob_begin(void *ctx, long status, const char *content_range,
                            long long content_length, int until_close) {
    wf_blob_download *d = ctx;
    d->until_close = until_close;
    d->skip = 0;
    d->total = 0;
    if (status == 200) {
        /* The whole blob, whether or not a range was asked for. */
        d->skip = d->received;
        if (content_length < 0) return WF_OK;
        return blob_check_total(d, (uint64_t)content_length);
    }
    uint64_t start = 0, total = 0;
    if (status != 206 || !d->received ||
        !blob_content_range(content_range, &start, &total) ||
        start != d->received)
        return WF_ERR_PARSE;
    d->total = total ? total : d->expected_size; /* "*": the declared one */
    return total ? blob_check_total(d, total) : WF_OK;
}

static wf_status blob_write(void *ctx, const unsigned char *data, size_t len) {
    wf_blob_download *d = ctx;
    if (d->skip) {
        size_t n = d->skip < len ? (size_t)d->skip : len;
        d->skip -= n;
        data += n;
        len -= n;
    }
    if (!len) return WF_OK;
    uint64_t limit = d->expected_size ? d->expected_size : d->max_size;
    if (len > limit - d->received) {
        d->fatal = WF_ERR_VALIDATION;
        return WF_ERR_VALIDATION;
    }
    wf_status status = d->write(d->userdata, data, len);
    if (status != WF_OK) {
        d->fatal = status;
        return status;
    }
    wf_sha256_update(&d->sha, data, len);
    d->received += len;
    return WF_OK;
}

/* Whether the bytes delivered so far are the blob. */
static int blob_complete(const wf_blob_download *d) {
    wf_sha256 sha = d->sha;
    unsigned char digest[WF_SHA256_DIGEST_LEN];
    if (d->expected_size && d->received != d->expected_size) return 0;
    wf_sha256_final(&sha, digest);
    return memcmp(digest, d->expected, sizeof(digest)) == 0;
}

wf_status wf_blob_download_new(const char *did, const char *cid,
                               uint64_t expected_size, uint64_t max_size,
                               wf_blob_download **out) {
    static const char format[] = "/xrpc/com.atproto.sync.getBlob?did=%s&cid=%s";
    wf_cid parsed;
    if (!out) return WF_ERR_INVALID_ARG;
    *out = NULL;
    if (!did || !cid || !wf_syntax_did_is_valid(did) ||
        wf_cid_from_string(cid, &parsed) != WF_OK ||
        parsed.bytes[1] != WF_CID_RAW_CODEC)
        return WF_ERR_INVALID_ARG;
    if (!max_size)
        max_size =
            expected_size ? expected_size : WF_BLOB_DOWNLOAD_DEFAULT_MAX_BYTES;
    if (expected_size > max_size) return WF_ERR_INVALID_ARG;

    wf_blob_download *d = calloc(1, sizeof(*d));
    char *did_param = wf_percent_encode(did);
    char *cid_param = wf_percent_encode(cid);
    if (d && did_param && cid_param) {
        size_t cap = sizeof(format) + strlen(did_param) + strlen(cid_param);
        d->path = malloc(cap);
        if (d->path) snprintf(d->path, cap, format, did_param, cid_param);
    }
    free(did_param);
    free(cid_param);
    if (!d || !d->path) {
        free(d);
        return WF_ERR_ALLOC;
    }
    memcpy(d->expected, parsed.bytes + WF_CID_DIGEST_OFFSET,
           sizeof(d->expected));
    d->expected_size = expected_size;
    d->max_size = max_size;
    wf_sha256_init(&d->sha);
    *out = d;
    return WF_OK;
}

wf_status wf_blob_download_run(wf_blob_download *d, wf_xrpc_client *client,
                               wf_blob_write_fn write, void *userdata) {
    if (!d || !client || !write) return WF_ERR_INVALID_ARG;
    if (d->finished) return WF_ERR_STATE;
    d->write = write;
    d->userdata = userdata;
    d->fatal = WF_OK;
    d->skip = 0;
    d->total = 0;
    d->until_close = 0;

    char range[48];
    if (d->received)
        snprintf(range, sizeof(range), "bytes=%llu-",
                 (unsigned long long)d->received);
    wf_stream_sink sink = {blob_begin, blob_write, d};
    wf_response response = {0};
    wf_status status = wf_http_get_stream(
        client, d->path, d->received ? range : NULL, &sink, &response);
    long http_status = response.status;
    wf_response_free(&response);

    if (d->fatal != WF_OK) {
        d->finished = 1;
        return d->fatal;
    }
    /* The CID settles it, even if the connection broke after the last byte or
     * a resume then asked for more than there is (416). */
    if ((status == WF_OK || d->received) && blob_complete(d)) {
        d->finished = 1;
        return WF_OK;
    }
    if (status == WF_ERR_HTTP && http_status == 416 && d->received) {
        /* Nothing follows what was sent, and it is not the blob. */
        d->finished = 1;
        return WF_ERR_VALIDATION;
    }
    if (status != WF_OK) return status;
    /* A range that stopped short of the size it announced has more to come. */
    if (d->total && d->received < d->total) return WF_ERR_NETWORK;
    /* So has a reply that only a close ended, if the declared size says so.
     * Without a declared size it cannot be told from wrong content. */
    if (d->until_close && d->received < d->expected_size) return WF_ERR_NETWORK;
    d->finished = 1;
    return WF_ERR_VALIDATION;
}

uint64_t wf_blob_download_received(const wf_blob_download *d) {
    return d ? d->received : 0;
}

void wf_blob_download_free(wf_blob_download *d) {
    if (!d) return;
    free(d->path);
    free(d);
}

static wf_status blob_to_file(void *userdata, const unsigned char *data,
                              size_t len) {
    return fwrite(data, 1, len, userdata) == len ? WF_OK : WF_ERR_STATE;
}

/* Move the verified download into place. `keep` is set when `part` holds the
 * only copy left. */
static wf_status blob_replace(const char *part, const char *path, int *keep) {
    if (rename(part, path) == 0) return WF_OK;
#if defined(_WIN32) || defined(__3DS__) || defined(__WIIU__) || defined(GEKKO)
    /* These will not rename onto a file. "r+b" opens only a file, so a
     * directory is never removed. */
    FILE *old = fopen(path, "r+b");
    if (old) {
        fclose(old);
        if (remove(path) == 0) {
            if (rename(part, path) == 0) return WF_OK;
            *keep = 1;
        }
    }
#else
    (void)keep;
#endif
    return WF_ERR_STATE;
}

wf_status wf_sync_get_blob_to_file(wf_xrpc_client *client, const char *did,
                                   const char *cid, uint64_t expected_size,
                                   uint64_t max_size, const char *path) {
    if (!client || !path || !*path) return WF_ERR_INVALID_ARG;
    wf_blob_download *download = NULL;
    wf_status status =
        wf_blob_download_new(did, cid, expected_size, max_size, &download);
    if (status != WF_OK) return status;

    size_t cap = strlen(path) + sizeof(".part");
    char *part = malloc(cap);
    FILE *file = NULL;
    if (!part) {
        status = WF_ERR_ALLOC;
    } else {
        snprintf(part, cap, "%s.part", path);
        file = fopen(part, "wb");
        if (!file) status = WF_ERR_STATE;
    }
    if (status == WF_OK)
        status = wf_blob_download_run(download, client, blob_to_file, file);
    if (file) {
        if (fclose(file) != 0 && status == WF_OK) status = WF_ERR_STATE;
        int keep = 0;
        if (status == WF_OK) status = blob_replace(part, path, &keep);
        if (status != WF_OK && !keep) remove(part);
    }
    free(part);
    wf_blob_download_free(download);
    return status;
}
