/*
 * colibri_typed.h -- typed parsers for Colibri's social.colibri.beta responses.
 *
 * Parses the raw JSON body of a Colibri call into owned C structs. Wolfram
 * keeps every field the body gives, unbounded; a client copies what it needs
 * into its own fixed-size storage and applies its own limits. Entries missing
 * a field the lexicon requires are skipped, never guessed.
 *
 * Conventions match bookmark_typed.h: wf_status codes, every heap output has
 * a matching _free, and a failed parse leaves no partial result behind.
 *
 * Builds on every target. C89.
 */

#ifndef WOLFRAM_COLIBRI_TYPED_H
#define WOLFRAM_COLIBRI_TYPED_H

#include "wolfram/_result.h"
#include "wolfram/colibri_host.h"

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* One Space the signed-in account can see: a community from
 * social.colibri.beta.actor.listCommunities. `name` is NULL for a joined
 * Space whose AppView did not answer (`unavailable`), which carries only a
 * DID. Strings are NUL-terminated and owned. */
typedef struct wf_colibri_community {
    char *did;
    char *name;
    char *handle;
    char *managing_app;
    bool unavailable;
} wf_colibri_community;

typedef struct wf_colibri_community_list {
    wf_colibri_community *items;
    size_t count;
    size_t capacity; /* allocated slots; internal, set by the parser */
} wf_colibri_community_list;

/* Parse a listCommunities body into `out`. `communities` entries need `did`
 * and `name`; `unavailable` entries need `did`. Returns WF_ERR_PARSE when the
 * body is not an object with a `communities` array, and WF_ERR_INVALID_ARG on
 * NULL. On any error `out` is left empty. */
wf_status wf_colibri_parse_communities(const char *json, size_t len,
                                       wf_colibri_community_list *out);

/* Free a list from wf_colibri_parse_communities and reset it to empty. NULL
 * is accepted. */
void wf_colibri_community_list_free(wf_colibri_community_list *list);

/* One channel from social.colibri.beta.community.listChannels. `space` is
 * canonical (at:space/...), `name` and `space` are always set, and the other
 * strings are NULL when the body omits them. `type` is the raw lexicon type
 * NSID, left for the client to compare. */
typedef struct wf_colibri_channel {
    char *space;
    char *name;
    char *description;
    char *category;
    char *type;
} wf_colibri_channel;

typedef struct wf_colibri_channel_list {
    wf_colibri_channel *items;
    size_t count;
    size_t capacity; /* allocated slots; internal, set by the parser */
} wf_colibri_channel_list;

/* Parse a listChannels body into `out`. Entries missing `space` or `name` are
 * skipped; a `space` in the legacy form is canonicalised. Returns WF_ERR_PARSE
 * when the body is not an object with a `channels` array. On any error `out`
 * is left empty. */
wf_status wf_colibri_parse_channels(const char *json, size_t len,
                                    wf_colibri_channel_list *out);

/* Free a list from wf_colibri_parse_channels and reset it to empty. NULL is
 * accepted. */
void wf_colibri_channel_list_free(wf_colibri_channel_list *list);

#ifdef __cplusplus
}
#endif

#endif /* WOLFRAM_COLIBRI_TYPED_H */
