/*
 * scope.h — does a granted OAuth scope allow what a client needs?
 *
 * The rules are those of https://atproto.com/specs/permission, following the
 * reference implementation where the specification is silent.
 */

#ifndef WOLFRAM_OAUTH_SCOPE_H
#define WOLFRAM_OAUTH_SCOPE_H

#include "wolfram/xrpc.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Set `*allowed` to 1 if `granted` allows everything in `required`, else 0.
 *
 * `granted` is the `scope` of a token response or session. `required` is one or
 * more space-separated permissions the client needs, such as
 * "repo:app.bsky.feed.post?action=create blob:image/png". All must be
 * allowed; different granted permissions may each allow part of one. Parameter
 * order, positional against named form and percent-encoding do not matter.
 *
 * `subject` is the account's DID, or NULL. A space permission's authority
 * "self" (also the default) means this account, and servers grant it as the
 * DID, so pass `session.subject` when checking space permissions.
 *
 * Nothing is allowed unless `granted` holds "atproto". A granted permission
 * that is malformed or of an unknown kind grants nothing. "transition:..."
 * scopes are matched only by name: they never satisfy a granular permission.
 *
 * Do not pass the string the client asked for. A server replaces each
 * "include:" with the permissions in that set, so name those you need.
 *
 * A space permission naming no action asks for every action, writes included,
 * even if it also names "manage"; add "action=read" to ask about managing.
 *
 * Returns WF_OK with the answer in `*allowed`; WF_ERR_INVALID_ARG for a
 * malformed `required` or `subject`; WF_ERR_UNSUPPORTED for what cannot be
 * decided here ("include:", or a space write naming no collection); or
 * WF_ERR_ALLOC. `*allowed` is 0 on any error.
 */
wf_status wf_oauth_scope_allows(const char *granted, const char *required,
                                const char *subject, int *allowed);

#ifdef __cplusplus
}
#endif

#endif /* WOLFRAM_OAUTH_SCOPE_H */
