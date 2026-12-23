#ifndef WOLFRAM_TRANSPORT_PERCENT_H
#define WOLFRAM_TRANSPORT_PERCENT_H

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* Percent-encodes s the way curl_easy_escape does: RFC 3986 unreserved
 * characters pass through, everything else becomes %XX in uppercase hex.
 * The Wii U libcurl returns NULL from curl_easy_escape for some short inputs,
 * so nothing built for a console may depend on it. Returns a malloc'd string
 * or NULL. */
static inline char *wf_percent_encode(const char *s) {
    static const char hex[] = "0123456789ABCDEF";
    size_t len = strlen(s);
    if (len > (SIZE_MAX - 1) / 3) return NULL;
    char *out = malloc(len * 3 + 1);
    if (!out) return NULL;
    size_t o = 0;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '.' || c == '_' ||
            c == '~') {
            out[o++] = (char)c;
        } else {
            out[o++] = '%';
            out[o++] = hex[c >> 4];
            out[o++] = hex[c & 15];
        }
    }
    out[o] = '\0';
    return out;
}

#endif /* WOLFRAM_TRANSPORT_PERCENT_H */
