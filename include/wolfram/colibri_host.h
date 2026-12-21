/*
 * colibri_host.h -- where a Colibri client writes a space record.
 *
 * Colibri hosts a space's repo either on the PDS (native mode) or on its
 * AppView (polyfill and migrating modes), and says which through
 * polyfill.getStatus. A client routes each write to the host the mode names,
 * and retries once on the other host when the answer says it guessed wrong.
 * These helpers are that rule, pure and host-independent, so no client copies
 * it. Writes follow Colibri's own client (host-mode.ts, transport.ts).
 *
 * Also here: a space reference is canonical as at:space/<did>/<rest>, and the
 * legacy at://<did>/space/<rest> form is rewritten to it. Wolfram parses only
 * the canonical form.
 *
 * Builds on every target. C89.
 */

#ifndef WOLFRAM_COLIBRI_HOST_H
#define WOLFRAM_COLIBRI_HOST_H

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum wf_colibri_host_mode {
    WF_COLIBRI_HOST_UNKNOWN =
        0,                  /* no answer, or a mode this build does not know */
    WF_COLIBRI_HOST_NATIVE, /* the PDS: com.atproto.space.createRecord */
    WF_COLIBRI_HOST_POLYFILL, /* the AppView: polyfill.applyWrites */
    WF_COLIBRI_HOST_MIGRATING /* the AppView stays authoritative: applyWrites */
} wf_colibri_host_mode;

/* Parse polyfill.getStatus's `mode` from its JSON body. A missing or unknown
 * value, or a body that is not an object, is WF_COLIBRI_HOST_UNKNOWN. */
wf_colibri_host_mode wf_colibri_parse_host_mode(const char *json, size_t len);

/* True when a write goes to the PDS. POLYFILL and MIGRATING go to the AppView;
 * everything else, including UNKNOWN (a getStatus that failed), goes to the
 * PDS, as Colibri's client does. */
bool wf_colibri_write_via_pds(wf_colibri_host_mode mode);

/* True when a write error means the client hit the wrong host: a 501, or one
 * of RepoNotHosted, MethodNotImplemented or SpacesUnsupported. The caller
 * refreshes the mode and retries once on the other host. `error` may be NULL.
 */
bool wf_colibri_host_mismatch(const char *error, long http_status);

/* True when an XRPC error is a stock PDS reporting it does not serve
 * com.atproto.space.* methods: error "InvalidRequest" with a message starting
 * "No service configured for com.atproto.space." (Colibri's
 * isSpaceMethodUnserved). Treated as a host mismatch until host_mismatch
 * inspects the message too. Either argument may be NULL. */
bool wf_colibri_space_unserved(const char *error, const char *message);

/* Write the canonical form of space reference `in` into `out`. at://<authority>
 * /space/<rest>, with <rest> of 2 or 5 non-empty segments, becomes
 * at:space/<authority>/<rest>; anything else is copied unchanged. A NULL `in`
 * gives the empty string and returns true. Returns false when `out` is NULL,
 * `cap` is 0, or the result does not fit `cap`. */
bool wf_colibri_canonical_space(const char *in, char *out, size_t cap);

#ifdef __cplusplus
}
#endif

#endif /* WOLFRAM_COLIBRI_HOST_H */
