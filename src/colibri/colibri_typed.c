/* colibri_typed.c -- wolfram/colibri_typed.h. Pure; builds on every target. */

#include "wolfram/colibri_typed.h"
#include "wolfram/colibri_host.h"

#include <cJSON.h>

#include <stdlib.h>
#include <string.h>

static char *dup_cstr(const char *s) {
    size_t n = strlen(s);
    char *out = malloc(n + 1);
    if (out) memcpy(out, s, n + 1);
    return out;
}

/* The string value of `key` on `obj`, or NULL when absent or not a string. */
static const char *str_field(const cJSON *obj, const char *key) {
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(obj, key);
    return cJSON_IsString(v) && v->valuestring ? v->valuestring : NULL;
}

void wf_colibri_community_list_free(wf_colibri_community_list *list) {
    if (!list) return;
    for (size_t i = 0; i < list->count; i++) {
        free(list->items[i].did);
        free(list->items[i].name);
        free(list->items[i].handle);
        free(list->items[i].managing_app);
    }
    free(list->items);
    list->items = NULL;
    list->count = 0;
    list->capacity = 0;
}

/* Append a community built from `item`; on allocation failure the entry is
 * not kept. `unavailable` entries take only a DID, and carry no name. */
static wf_status add_community(wf_colibri_community_list *out,
                               const cJSON *item, bool unavailable) {
    const char *did = str_field(item, "did");
    const char *name = unavailable ? NULL : str_field(item, "name");
    if (!did || (!unavailable && !name)) return WF_OK; /* skipped */

    if (out->count == out->capacity) {
        size_t next = out->capacity ? out->capacity * 2 : 8;
        wf_colibri_community *grown = realloc(out->items, next * sizeof *grown);
        if (!grown) return WF_ERR_ALLOC;
        out->items = grown;
        out->capacity = next;
    }
    /* Counted before any field is allocated, so a failure part-way through
     * still frees what was made. */
    wf_colibri_community *c = &out->items[out->count];
    memset(c, 0, sizeof *c);
    out->count++;
    c->unavailable = unavailable;
    c->did = dup_cstr(did);
    if (!c->did) return WF_ERR_ALLOC;
    if (name) {
        c->name = dup_cstr(name);
        if (!c->name) return WF_ERR_ALLOC;
    }
    const char *handle = str_field(item, "handle");
    if (handle) {
        c->handle = dup_cstr(handle);
        if (!c->handle) return WF_ERR_ALLOC;
    }
    const char *app = str_field(item, "managingApp");
    if (app) {
        c->managing_app = dup_cstr(app);
        if (!c->managing_app) return WF_ERR_ALLOC;
    }
    return WF_OK;
}

wf_status wf_colibri_parse_communities(const char *json, size_t len,
                                       wf_colibri_community_list *out) {
    if (!json || !out) return WF_ERR_INVALID_ARG;
    out->items = NULL;
    out->count = 0;
    out->capacity = 0;

    cJSON *root = cJSON_ParseWithLength(json, len);
    const cJSON *communities =
        cJSON_IsObject(root)
            ? cJSON_GetObjectItemCaseSensitive(root, "communities")
            : NULL;
    if (!cJSON_IsArray(communities)) {
        cJSON_Delete(root);
        return WF_ERR_PARSE;
    }

    wf_status st = WF_OK;
    const cJSON *item;
    cJSON_ArrayForEach(item, communities) {
        if (!cJSON_IsObject(item)) continue;
        st = add_community(out, item, false);
        if (st != WF_OK) break;
    }

    /* Joined Spaces whose AppView did not answer: DID only. */
    const cJSON *unavailable =
        st == WF_OK ? cJSON_GetObjectItemCaseSensitive(root, "unavailable")
                    : NULL;
    if (st == WF_OK && cJSON_IsArray(unavailable)) {
        cJSON_ArrayForEach(item, unavailable) {
            if (!cJSON_IsObject(item)) continue;
            st = add_community(out, item, true);
            if (st != WF_OK) break;
        }
    }

    cJSON_Delete(root);
    if (st != WF_OK) wf_colibri_community_list_free(out);
    return st;
}

/* Duplicate the string value of `key` on `obj` into `*dst`, or leave it NULL
 * when absent. Returns WF_ERR_ALLOC on allocation failure. */
static wf_status copy_field(const cJSON *obj, const char *key, char **dst) {
    const char *v = str_field(obj, key);
    if (!v) return WF_OK;
    *dst = dup_cstr(v);
    return *dst ? WF_OK : WF_ERR_ALLOC;
}

void wf_colibri_channel_list_free(wf_colibri_channel_list *list) {
    if (!list) return;
    for (size_t i = 0; i < list->count; i++) {
        free(list->items[i].space);
        free(list->items[i].name);
        free(list->items[i].description);
        free(list->items[i].category);
        free(list->items[i].type);
    }
    free(list->items);
    list->items = NULL;
    list->count = 0;
    list->capacity = 0;
}

wf_status wf_colibri_parse_channels(const char *json, size_t len,
                                    wf_colibri_channel_list *out) {
    if (!json || !out) return WF_ERR_INVALID_ARG;
    out->items = NULL;
    out->count = 0;
    out->capacity = 0;

    cJSON *root = cJSON_ParseWithLength(json, len);
    const cJSON *channels =
        cJSON_IsObject(root)
            ? cJSON_GetObjectItemCaseSensitive(root, "channels")
            : NULL;
    if (!cJSON_IsArray(channels)) {
        cJSON_Delete(root);
        return WF_ERR_PARSE;
    }

    wf_status st = WF_OK;
    const cJSON *item;
    cJSON_ArrayForEach(item, channels) {
        if (!cJSON_IsObject(item)) continue;
        const char *space = str_field(item, "space");
        const char *name = str_field(item, "name");
        if (!space || !name) continue;

        if (out->count == out->capacity) {
            size_t next = out->capacity ? out->capacity * 2 : 8;
            wf_colibri_channel *grown =
                realloc(out->items, next * sizeof *grown);
            if (!grown) {
                st = WF_ERR_ALLOC;
                break;
            }
            out->items = grown;
            out->capacity = next;
        }
        /* Counted before any field is allocated, as for communities. */
        wf_colibri_channel *c = &out->items[out->count];
        memset(c, 0, sizeof *c);
        out->count++;

        /* The canonical form is the input plus at most a few bytes (at:// to
         * at:space/), so a buffer of the input's length plus slack always fits.
         */
        const size_t canon_cap = strlen(space) + 16;
        char *canon = malloc(canon_cap);
        if (!canon) {
            st = WF_ERR_ALLOC;
            break;
        }
        if (!wf_colibri_canonical_space(space, canon, canon_cap)) {
            free(canon);
            out->count--; /* not a reference this parser can canonicalise */
            continue;
        }
        c->space = canon;
        c->name = dup_cstr(name);
        if (!c->name) {
            st = WF_ERR_ALLOC;
            break;
        }
        if ((st = copy_field(item, "description", &c->description)) != WF_OK)
            break;
        if ((st = copy_field(item, "category", &c->category)) != WF_OK) break;
        if ((st = copy_field(item, "type", &c->type)) != WF_OK) break;
    }

    cJSON_Delete(root);
    if (st != WF_OK) wf_colibri_channel_list_free(out);
    return st;
}

/* ---- messages ---- */

/* Grow a list's storage by one slot when it is full. `esize` is the element
 * size; `items` and `capacity` are the list's own fields. */
static wf_status grow(void **items, size_t *capacity, size_t count,
                      size_t esize) {
    if (count < *capacity) return WF_OK;
    size_t next = *capacity ? *capacity * 2 : 8;
    void *grown = realloc(*items, next * esize);
    if (!grown) return WF_ERR_ALLOC;
    *items = grown;
    *capacity = next;
    return WF_OK;
}

static void free_strings(char **v, size_t n) {
    if (!v) return;
    for (size_t i = 0; i < n; i++) free(v[i]);
    free(v);
}

/* Copy the string entries of a JSON array into a new owned array. */
static wf_status copy_string_array(const cJSON *arr, char ***out,
                                   size_t *count) {
    *out = NULL;
    *count = 0;
    if (!cJSON_IsArray(arr)) return WF_OK;
    size_t n = (size_t)cJSON_GetArraySize(arr);
    if (n == 0) return WF_OK;
    char **v = calloc(n, sizeof *v);
    if (!v) return WF_ERR_ALLOC;
    const cJSON *e;
    cJSON_ArrayForEach(e, arr) {
        if (!cJSON_IsString(e) || !e->valuestring) continue;
        char *d = dup_cstr(e->valuestring);
        if (!d) {
            free_strings(v, n);
            return WF_ERR_ALLOC;
        }
        v[*count] = d;
        (*count)++;
    }
    *out = v;
    return WF_OK;
}

static int64_t int_of(const cJSON *obj, const char *key) {
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(obj, key);
    return cJSON_IsNumber(v) ? (int64_t)v->valuedouble : 0;
}

static void blob_free(wf_colibri_blob *b) {
    free(b->url);
    free(b->mime_type);
    free(b->preview_url);
    free(b->name);
    free(b->alt);
}

static void embed_free(wf_colibri_embed *e) {
    free(e->uri);
    free(e->title);
    free(e->description);
    free(e->site_name);
    free(e->image_url);
}

static void label_free(wf_colibri_label *l) {
    free(l->val);
    free_strings(l->scope, l->scope_count);
}

static void message_free(wf_colibri_message *m) {
    free(m->uri);
    free(m->rkey);
    free(m->author_did);
    free(m->author_handle);
    free(m->author_display_name);
    free(m->text);
    free(m->created_at);
    free(m->updated_at);
    for (size_t i = 0; i < m->attachments.count; i++)
        blob_free(&m->attachments.items[i]);
    free(m->attachments.items);
    if (m->forward) {
        free(m->forward->source_name);
        free(m->forward->text);
        for (size_t i = 0; i < m->forward->attachments.count; i++)
            blob_free(&m->forward->attachments.items[i]);
        free(m->forward->attachments.items);
        for (size_t i = 0; i < m->forward->embeds.count; i++)
            embed_free(&m->forward->embeds.items[i]);
        free(m->forward->embeds.items);
        free(m->forward);
    }
    for (size_t i = 0; i < m->embeds.count; i++)
        embed_free(&m->embeds.items[i]);
    free(m->embeds.items);
    free_strings(m->suppressed_embeds, m->suppressed_count);
    for (size_t i = 0; i < m->labels.count; i++)
        label_free(&m->labels.items[i]);
    free(m->labels.items);
}

void wf_colibri_message_list_free(wf_colibri_message_list *list) {
    if (!list) return;
    for (size_t i = 0; i < list->count; i++) message_free(&list->items[i]);
    free(list->items);
    list->items = NULL;
    list->count = 0;
    list->capacity = 0;
}

/* Append a blob when `a` is an object with a non-empty url and mimeType. */
static wf_status add_blobs(wf_colibri_blob_list *out, const cJSON *arr) {
    const cJSON *a;
    cJSON_ArrayForEach(a, arr) {
        if (!cJSON_IsObject(a)) continue;
        const char *url = str_field(a, "url");
        const char *mime = str_field(a, "mimeType");
        if (!url || !url[0] || !mime || !mime[0]) continue;
        wf_status st = grow((void **)&out->items, &out->capacity, out->count,
                            sizeof *out->items);
        if (st != WF_OK) return st;
        wf_colibri_blob *b = &out->items[out->count];
        memset(b, 0, sizeof *b);
        out->count++;
        if (!(b->url = dup_cstr(url)) || !(b->mime_type = dup_cstr(mime)))
            return WF_ERR_ALLOC;
        if ((st = copy_field(a, "previewUrl", &b->preview_url)) != WF_OK)
            return st;
        if ((st = copy_field(a, "name", &b->name)) != WF_OK) return st;
        if ((st = copy_field(a, "alt", &b->alt)) != WF_OK) return st;
        const cJSON *size = cJSON_GetObjectItemCaseSensitive(a, "size");
        b->size = cJSON_IsNumber(size) && size->valuedouble > 0
                      ? (int64_t)size->valuedouble
                      : 0;
        b->width = int_of(a, "width");
        b->height = int_of(a, "height");
        const cJSON *sp = cJSON_GetObjectItemCaseSensitive(a, "spoiler");
        b->spoiler = cJSON_IsTrue(sp);
    }
    return WF_OK;
}

/* Append an embed for each object with a `uri`. */
static wf_status add_embeds(wf_colibri_embed_list *out, const cJSON *arr) {
    const cJSON *e;
    cJSON_ArrayForEach(e, arr) {
        if (!cJSON_IsObject(e)) continue;
        const char *uri = str_field(e, "uri");
        if (!uri) continue;
        wf_status st = grow((void **)&out->items, &out->capacity, out->count,
                            sizeof *out->items);
        if (st != WF_OK) return st;
        wf_colibri_embed *x = &out->items[out->count];
        memset(x, 0, sizeof *x);
        out->count++;
        if (!(x->uri = dup_cstr(uri))) return WF_ERR_ALLOC;
        if ((st = copy_field(e, "title", &x->title)) != WF_OK) return st;
        if ((st = copy_field(e, "description", &x->description)) != WF_OK)
            return st;
        if ((st = copy_field(e, "siteName", &x->site_name)) != WF_OK) return st;
        const cJSON *image = cJSON_GetObjectItemCaseSensitive(e, "image");
        if (cJSON_IsObject(image)) {
            const char *src = str_field(image, "url");
            if (src) {
                x->image_url = dup_cstr(src);
                if (!x->image_url) return WF_ERR_ALLOC;
                x->image_width = int_of(image, "width");
                x->image_height = int_of(image, "height");
            }
        }
    }
    return WF_OK;
}

static wf_status add_labels(wf_colibri_label_list *out, const cJSON *arr) {
    const cJSON *l;
    cJSON_ArrayForEach(l, arr) {
        if (!cJSON_IsObject(l)) continue;
        const char *val = str_field(l, "val");
        if (!val) continue;
        wf_status st = grow((void **)&out->items, &out->capacity, out->count,
                            sizeof *out->items);
        if (st != WF_OK) return st;
        wf_colibri_label *x = &out->items[out->count];
        memset(x, 0, sizeof *x);
        out->count++;
        if (!(x->val = dup_cstr(val))) return WF_ERR_ALLOC;
        const cJSON *scope = cJSON_GetObjectItemCaseSensitive(l, "scope");
        x->scope_nonempty =
            cJSON_IsArray(scope) && cJSON_GetArraySize(scope) > 0;
        if ((st = copy_string_array(scope, &x->scope, &x->scope_count)) !=
            WF_OK)
            return st;
    }
    return WF_OK;
}

/* Build one message from `item`, or return WF_OK without appending when a
 * required field is missing. */
static wf_status add_message(wf_colibri_message_list *out, const cJSON *item) {
    const char *uri = str_field(item, "uri");
    const char *created = str_field(item, "createdAt");
    const cJSON *author = cJSON_GetObjectItemCaseSensitive(item, "author");
    const char *did = cJSON_IsObject(author) ? str_field(author, "did") : NULL;
    if (!uri || !created || !did) return WF_OK; /* skipped */

    wf_status st = grow((void **)&out->items, &out->capacity, out->count,
                        sizeof *out->items);
    if (st != WF_OK) return st;
    wf_colibri_message *m = &out->items[out->count];
    memset(m, 0, sizeof *m);
    out->count++;

    if (!(m->uri = dup_cstr(uri))) return WF_ERR_ALLOC;
    if (!(m->created_at = dup_cstr(created))) return WF_ERR_ALLOC;
    if (!(m->author_did = dup_cstr(did))) return WF_ERR_ALLOC;
    if ((st = copy_field(item, "rkey", &m->rkey)) != WF_OK) return st;
    if ((st = copy_field(author, "handle", &m->author_handle)) != WF_OK)
        return st;
    if ((st = copy_field(author, "displayName", &m->author_display_name)) !=
        WF_OK)
        return st;
    if ((st = copy_field(item, "text", &m->text)) != WF_OK) return st;
    if ((st = copy_field(item, "updatedAt", &m->updated_at)) != WF_OK)
        return st;

    if ((st = add_blobs(&m->attachments, cJSON_GetObjectItemCaseSensitive(
                                             item, "attachments"))) != WF_OK)
        return st;
    if ((st = add_embeds(&m->embeds, cJSON_GetObjectItemCaseSensitive(
                                         item, "embeds"))) != WF_OK)
        return st;
    if ((st = copy_string_array(
             cJSON_GetObjectItemCaseSensitive(item, "suppressedEmbeds"),
             &m->suppressed_embeds, &m->suppressed_count)) != WF_OK)
        return st;
    if ((st = add_labels(&m->labels, cJSON_GetObjectItemCaseSensitive(
                                         item, "labels"))) != WF_OK)
        return st;

    const cJSON *forward = cJSON_GetObjectItemCaseSensitive(item, "forward");
    if (cJSON_IsObject(forward)) {
        m->forward = calloc(1, sizeof *m->forward);
        if (!m->forward) return WF_ERR_ALLOC;
        if ((st = copy_field(forward, "sourceName",
                             &m->forward->source_name)) != WF_OK)
            return st;
        if ((st = copy_field(forward, "text", &m->forward->text)) != WF_OK)
            return st;
        if ((st = add_blobs(&m->forward->attachments,
                            cJSON_GetObjectItemCaseSensitive(
                                forward, "attachments"))) != WF_OK)
            return st;
        if ((st = add_embeds(
                 &m->forward->embeds,
                 cJSON_GetObjectItemCaseSensitive(forward, "embeds"))) != WF_OK)
            return st;
    }
    return WF_OK;
}

wf_status wf_colibri_parse_messages(const char *json, size_t len,
                                    wf_colibri_message_list *out) {
    if (!json || !out) return WF_ERR_INVALID_ARG;
    out->items = NULL;
    out->count = 0;
    out->capacity = 0;

    cJSON *root = cJSON_ParseWithLength(json, len);
    const cJSON *messages =
        cJSON_IsObject(root)
            ? cJSON_GetObjectItemCaseSensitive(root, "messages")
            : NULL;
    if (!cJSON_IsArray(messages)) {
        cJSON_Delete(root);
        return WF_ERR_PARSE;
    }

    wf_status st = WF_OK;
    const cJSON *item;
    cJSON_ArrayForEach(item, messages) {
        if (!cJSON_IsObject(item)) continue;
        st = add_message(out, item);
        if (st != WF_OK) break;
    }

    cJSON_Delete(root);
    if (st != WF_OK) wf_colibri_message_list_free(out);
    return st;
}

/* ---- unread status ---- */

void wf_colibri_unread_list_free(wf_colibri_unread_list *list) {
    if (!list) return;
    for (size_t i = 0; i < list->count; i++) {
        free(list->items[i].channel);
        free(list->items[i].cursor);
    }
    free(list->items);
    list->items = NULL;
    list->count = 0;
    list->capacity = 0;
}

wf_status wf_colibri_parse_unread_statuses(const char *json, size_t len,
                                           wf_colibri_unread_list *out) {
    if (!json || !out) return WF_ERR_INVALID_ARG;
    out->items = NULL;
    out->count = 0;
    out->capacity = 0;

    cJSON *root = cJSON_ParseWithLength(json, len);
    const cJSON *statuses =
        cJSON_IsObject(root)
            ? cJSON_GetObjectItemCaseSensitive(root, "statuses")
            : NULL;
    if (!cJSON_IsArray(statuses)) {
        cJSON_Delete(root);
        return WF_ERR_PARSE;
    }

    wf_status st = WF_OK;
    const cJSON *item;
    cJSON_ArrayForEach(item, statuses) {
        if (!cJSON_IsObject(item)) continue;
        const char *channel = str_field(item, "channel");
        const cJSON *has = cJSON_GetObjectItemCaseSensitive(item, "hasUnread");
        const cJSON *mentions =
            cJSON_GetObjectItemCaseSensitive(item, "unreadMentions");
        if (!channel || !cJSON_IsBool(has) || !cJSON_IsNumber(mentions))
            continue;

        st = grow((void **)&out->items, &out->capacity, out->count,
                  sizeof *out->items);
        if (st != WF_OK) break;
        wf_colibri_unread_status *u = &out->items[out->count];
        memset(u, 0, sizeof *u);
        out->count++;
        u->has_unread = cJSON_IsTrue(has);
        u->unread_mentions = (int64_t)mentions->valuedouble;
        /* The channel is a space reference: canonicalise it as the channel
         * parser does. */
        const size_t canon_cap = strlen(channel) + 16;
        char *canon = malloc(canon_cap);
        if (!canon) {
            st = WF_ERR_ALLOC;
            break;
        }
        if (!wf_colibri_canonical_space(channel, canon, canon_cap)) {
            free(canon);
            out->count--;
            continue;
        }
        u->channel = canon;
        if ((st = copy_field(item, "cursor", &u->cursor)) != WF_OK) break;
    }

    cJSON_Delete(root);
    if (st != WF_OK) wf_colibri_unread_list_free(out);
    return st;
}
