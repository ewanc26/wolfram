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
#include <stdint.h>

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

/* A media attachment on a message or its forward: a blob with a `url` and a
 * `mimeType`. Entries missing either are skipped. Width and height are 0
 * when absent; size is 0 when absent or not positive. */
typedef struct wf_colibri_blob {
    char *url;
    char *mime_type;
    char *preview_url;
    char *name;
    char *alt;
    int64_t size;
    int64_t width;
    int64_t height;
    bool spoiler;
} wf_colibri_blob;

typedef struct wf_colibri_blob_list {
    wf_colibri_blob *items;
    size_t count;
    size_t capacity; /* internal */
} wf_colibri_blob_list;

/* A link card from a message or its forward. `uri` is required; the image is
 * present only when the body gives its `url`. */
typedef struct wf_colibri_embed {
    char *uri;
    char *title;
    char *description;
    char *site_name;
    char *image_url;
    int64_t image_width;
    int64_t image_height;
} wf_colibri_embed;

typedef struct wf_colibri_embed_list {
    wf_colibri_embed *items;
    size_t count;
    size_t capacity; /* internal */
} wf_colibri_embed_list;

/* A message label. `val` is required. `scope_nonempty` is true when the body
 * gives a non-empty `scope` array; `scope` lists its string entries. */
typedef struct wf_colibri_label {
    char *val;
    bool scope_nonempty;
    char **scope;
    size_t scope_count;
} wf_colibri_label;

typedef struct wf_colibri_label_list {
    wf_colibri_label *items;
    size_t count;
    size_t capacity; /* internal */
} wf_colibri_label_list;

/* A forwarded message's source: present only when the body has a `forward`
 * object. */
typedef struct wf_colibri_forward {
    char *source_name;
    char *text;
    wf_colibri_blob_list attachments;
    wf_colibri_embed_list embeds;
} wf_colibri_forward;

/* One message from social.colibri.beta.channel.listMessages. `uri`,
 * `createdAt` and `author.did` are required; an entry missing one is skipped.
 * `updated_at` is set when the body gives an `updatedAt`. `forward` is NULL
 * when the body has no forward. `suppressed_embeds` is the author's list of
 * link URIs; `labels` are the message's labels. Policy (what to show, which
 * link wins, suppression) stays with the client. */
typedef struct wf_colibri_message {
    char *uri;
    char *rkey;
    char *author_did;
    char *author_handle;
    char *author_display_name;
    char *text;
    char *created_at;
    char *updated_at;
    wf_colibri_blob_list attachments;
    wf_colibri_forward *forward;
    wf_colibri_embed_list embeds;
    char **suppressed_embeds;
    size_t suppressed_count;
    wf_colibri_label_list labels;
} wf_colibri_message;

typedef struct wf_colibri_message_list {
    wf_colibri_message *items;
    size_t count;
    size_t capacity; /* internal */
} wf_colibri_message_list;

/* Parse a listMessages body (newest first, as served) into `out`, in the
 * order the body gives. Returns WF_ERR_PARSE when the body is not an object
 * with a `messages` array. On any error `out` is left empty. */
wf_status wf_colibri_parse_messages(const char *json, size_t len,
                                    wf_colibri_message_list *out);

/* Free a list from wf_colibri_parse_messages and reset it to empty. NULL is
 * accepted. */
void wf_colibri_message_list_free(wf_colibri_message_list *list);

/* Per-channel unread state from social.colibri.beta.channel.listUnreadStatus.
 * `channel` is canonical (at:space/...) and `cursor` is NULL when the body
 * omits it. */
typedef struct wf_colibri_unread_status {
    char *channel;
    bool has_unread;
    int64_t unread_mentions;
    char *cursor;
} wf_colibri_unread_status;

typedef struct wf_colibri_unread_list {
    wf_colibri_unread_status *items;
    size_t count;
    size_t capacity; /* internal */
} wf_colibri_unread_list;

/* Parse a listUnreadStatus body into `out`. Entries missing `channel`,
 * `hasUnread` or `unreadMentions` are skipped. Returns WF_ERR_PARSE when the
 * body is not an object with a `statuses` array. On any error `out` is left
 * empty. */
wf_status wf_colibri_parse_unread_statuses(const char *json, size_t len,
                                           wf_colibri_unread_list *out);

/* Free a list from wf_colibri_parse_unread_statuses and reset it to empty.
 * NULL is accepted. */
void wf_colibri_unread_list_free(wf_colibri_unread_list *list);

#ifdef __cplusplus
}
#endif

#endif /* WOLFRAM_COLIBRI_TYPED_H */
