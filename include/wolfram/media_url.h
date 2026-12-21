/*
 * media_url.h -- helpers for signed media links served by an AppView.
 *
 * An AppView signs each media link for one viewer and one time bucket: the
 * link carries `viewer`, `exp` and `sig`, and the signature does not cover a
 * `variant` parameter. So a client may change the variant on a link it was
 * given, but must never build a link itself. These helpers do only that, and
 * read the expiry, so no caller hand-parses a query string.
 *
 * Pure string work. Builds on every target. C89.
 */

#ifndef WOLFRAM_MEDIA_URL_H
#define WOLFRAM_MEDIA_URL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Write `url` into `out` with its `variant` query parameter set to `variant`,
 * replacing an existing one or adding one before any fragment. Returns false
 * when `url` has no query string (a link that is not signed is not rewritten),
 * when an argument is NULL, or when the result does not fit `cap`; `out` is
 * then the empty string. */
bool wf_media_url_set_variant(const char *url, const char *variant, char *out,
                              size_t cap);

/* The `exp` query parameter as Unix seconds, or 0 when it is absent, empty,
 * not all digits, or too large for int64_t. */
int64_t wf_media_url_expiry(const char *url);

/* The blob identity carried by a signed media link: writes "<did> <cid>" into
 * `out` when both query parameters are present and non-empty. Returns false
 * (and the empty string) when either is missing, when arguments are NULL, or
 * when the result does not fit `cap`. */
bool wf_media_url_key(const char *url, char *out, size_t cap);

#ifdef __cplusplus
}
#endif

#endif /* WOLFRAM_MEDIA_URL_H */
