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
