/* media_url.c -- see wolfram/media_url.h. C89. */

#include "wolfram/media_url.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* The value of query parameter `name` in `url`, without its `=`, or NULL.
 * Stops at a fragment. `*len` is set to the value's length. */
static const char *query_param(const char *url, const char *name, size_t *len) {
    const char *q = url ? strchr(url, '?') : NULL;
    size_t nlen = strlen(name);
    while (q) {
        const char *end;
        q++;
        end = q + strcspn(q, "&#");
        if ((size_t)(end - q) > nlen && strncmp(q, name, nlen) == 0 &&
            q[nlen] == '=') {
            *len = (size_t)(end - q) - nlen - 1;
            return q + nlen + 1;
        }
        q = *end == '&' ? end : NULL;
    }
    return NULL;
}

bool wf_media_url_set_variant(const char *url, const char *variant, char *out,
                              size_t cap) {
    size_t vl = 0;
    const char *v;
    int n;
    if (!out || cap == 0) {
        return false;
    }
    out[0] = '\0';
    if (!url || !variant || !strchr(url, '?')) {
        return false;
    }
    v = query_param(url, "variant", &vl);
    if (v) {
        n = snprintf(out, cap, "%.*s%s%s", (int)(v - url), url, variant,
                     v + vl);
    } else {
        const char *hash = strchr(url, '#');
        size_t head = hash ? (size_t)(hash - url) : strlen(url);
        n = snprintf(out, cap, "%.*s&variant=%s%s", (int)head, url, variant,
                     hash ? hash : "");
    }
    if (n < 0 || (size_t)n >= cap) {
        out[0] = '\0';
        return false;
    }
    return true;
}

int64_t wf_media_url_expiry(const char *url) {
    size_t len = 0;
    const char *v = query_param(url, "exp", &len);
    int64_t exp = 0;
    size_t i;
    for (i = 0; v && i < len; i++) {
        if (v[i] < '0' || v[i] > '9' || exp > INT64_MAX / 10 - 10) {
            return 0;
        }
        exp = exp * 10 + (v[i] - '0');
    }
    return exp;
}

bool wf_media_url_key(const char *url, char *out, size_t cap) {
    size_t dl = 0, cl = 0;
    const char *did = query_param(url, "did", &dl);
    const char *cid = query_param(url, "cid", &cl);
    int n;
    if (!out || cap == 0) {
        return false;
    }
    out[0] = '\0';
    if (!did || !cid || dl == 0 || cl == 0) {
        return false;
    }
    n = snprintf(out, cap, "%.*s %.*s", (int)dl, did, (int)cl, cid);
    if (n < 0 || (size_t)n >= cap) {
        out[0] = '\0';
        return false;
    }
    return true;
}
