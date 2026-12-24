#include "wolfram/oauth/scope.h"
#include "wolfram/syntax.h"

#include <stdlib.h>
#include <string.h>

typedef enum {
    RES_NAMED, /* atproto, transition:..., matched by the whole string */
    RES_REPO,
    RES_RPC,
    RES_BLOB,
    RES_ACCOUNT,
    RES_IDENTITY,
    RES_SPACE,
    RES_INCLUDE,
    RES_UNKNOWN
} resource;

/* One permission. `pairs` holds the decoded parameters, positional one
 * included, as "name\0value\0" runs ending in an empty name. */
typedef struct {
    resource kind;
    char *text;
    char *pairs;
} permission;

static const char *const REPO_ACTIONS[] = {"create", "update", "delete"};
static const char *const SPACE_DEFAULT_ACTIONS[] = {"read", "create", "update",
                                                    "delete"};

static const char *next_value(const permission *p, const char *name,
                              const char **cursor) {
    const char *at = *cursor ? *cursor : p->pairs;
    while (*at) {
        const char *value = at + strlen(at) + 1;
        const char *next = value + strlen(value) + 1;
        if (strcmp(at, name) == 0) {
            *cursor = next;
            return value;
        }
        at = next;
    }
    *cursor = at;
    return NULL;
}

static const char *first_value(const permission *p, const char *name) {
    const char *cursor = NULL;
    return next_value(p, name, &cursor);
}

static size_t count_values(const permission *p, const char *name) {
    const char *cursor = NULL;
    size_t n = 0;
    while (next_value(p, name, &cursor)) n++;
    return n;
}

static int has_value(const permission *p, const char *name, const char *want) {
    const char *cursor = NULL, *value;
    while ((value = next_value(p, name, &cursor)) != NULL)
        if (strcmp(value, want) == 0) return 1;
    return 0;
}

static int has_or_star(const permission *p, const char *name,
                       const char *want) {
    return has_value(p, name, want) || has_value(p, name, "*");
}

static int hex_digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* Append `len` bytes of `in`, percent-decoded, and a NUL. 0 for a bad escape
 * or an encoded NUL, which would cut the value short. */
static int decode(const char *in, size_t len, int plus_is_space, char **out) {
    size_t i;
    for (i = 0; i < len; i++) {
        char c = in[i];
        if (c == '%') {
            int high = i + 2 < len ? hex_digit(in[i + 1]) : -1;
            int low = i + 2 < len ? hex_digit(in[i + 2]) : -1;
            if (high < 0 || low < 0 || (high == 0 && low == 0)) return 0;
            c = (char)(high * 16 + low);
            i += 2;
        } else if (c == '+' && plus_is_space) {
            c = ' ';
        }
        *(*out)++ = c;
    }
    *(*out)++ = '\0';
    return 1;
}

static int one_of(const char *value, const char *const *list, size_t count) {
    size_t i;
    for (i = 0; i < count; i++)
        if (strcmp(value, list[i]) == 0) return 1;
    return 0;
}

static int nsid_or_star(const char *v) {
    return strcmp(v, "*") == 0 || wf_syntax_nsid_is_valid(v);
}

/* A DID with a service fragment, or "*". */
static int audience_valid(const char *v) {
    const char *hash = strchr(v, '#');
    char *did;
    int ok;
    if (strcmp(v, "*") == 0) return 1;
    if (!hash || !hash[1] || strchr(hash + 1, '#')) return 0;
    did = malloc((size_t)(hash - v) + 1);
    if (!did) return -1;
    memcpy(did, v, (size_t)(hash - v));
    did[hash - v] = '\0';
    ok = wf_syntax_did_is_valid(did) != 0;
    free(did);
    return ok;
}

/* "type/subtype", "type/" followed by "*", or both halves "*". */
static int mime_valid(const char *v) {
    const char *slash = strchr(v, '/');
    const char *star = strchr(v, '*');
    const char *c;
    if (!slash || slash == v || !slash[1] || strchr(slash + 1, '/')) return 0;
    for (c = v; *c; c++)
        if (*c <= ' ' || *c > '~') return 0;
    if (!star || strcmp(v, "*/*") == 0) return 1;
    return star == slash + 1 && !star[1];
}

/* 1 if every parameter is known and valid, 0 if not, -1 on allocation. */
static int permission_valid(const permission *p) {
    static const char *const attrs[] = {"email", "repo", "status"};
    static const char *const account_actions[] = {"read", "manage"};
    static const char *const space_actions[] = {"read_self", "read", "create",
                                                "update", "delete"};
    const char *at = p->pairs;
    while (*at) {
        const char *v = at + strlen(at) + 1;
        int ok = 0;
        switch (p->kind) {
            case RES_REPO:
                if (strcmp(at, "collection") == 0)
                    ok = nsid_or_star(v);
                else if (strcmp(at, "action") == 0)
                    ok = one_of(v, REPO_ACTIONS, 3);
                break;
            case RES_RPC:
                if (strcmp(at, "lxm") == 0)
                    ok = nsid_or_star(v);
                else if (strcmp(at, "aud") == 0)
                    ok = audience_valid(v);
                break;
            case RES_BLOB:
                if (strcmp(at, "accept") == 0) ok = mime_valid(v);
                break;
            case RES_ACCOUNT:
                if (strcmp(at, "attr") == 0)
                    ok = one_of(v, attrs, 3);
                else if (strcmp(at, "action") == 0)
                    ok = one_of(v, account_actions, 2);
                break;
            case RES_IDENTITY:
                if (strcmp(at, "attr") == 0)
                    ok = strcmp(v, "handle") == 0 || strcmp(v, "*") == 0;
                break;
            case RES_SPACE:
                if (strcmp(at, "spaceType") == 0 ||
                    strcmp(at, "collection") == 0)
                    ok = nsid_or_star(v);
                else if (strcmp(at, "authority") == 0)
                    ok = strcmp(v, "*") == 0 || strcmp(v, "self") == 0 ||
                         wf_syntax_did_is_valid(v);
                else if (strcmp(at, "skey") == 0)
                    ok =
                        strcmp(v, "*") == 0 || wf_syntax_record_key_is_valid(v);
                else if (strcmp(at, "action") == 0)
                    ok = one_of(v, space_actions, 5);
                else if (strcmp(at, "manage") == 0)
                    ok = one_of(v, REPO_ACTIONS, 3);
                break;
            default:
                break;
        }
        if (ok <= 0) return ok;
        at = v + strlen(v) + 1;
    }
    switch (p->kind) {
        case RES_REPO:
            return count_values(p, "collection") > 0;
        case RES_RPC:
            return count_values(p, "lxm") > 0 && count_values(p, "aud") == 1 &&
                   !(has_value(p, "lxm", "*") && has_value(p, "aud", "*"));
        case RES_BLOB:
            return count_values(p, "accept") > 0;
        case RES_ACCOUNT:
        case RES_IDENTITY:
            return count_values(p, "attr") == 1;
        case RES_SPACE:
            return count_values(p, "spaceType") == 1 &&
                   count_values(p, "authority") <= 1 &&
                   count_values(p, "skey") <= 1;
        default:
            return 0;
    }
}

static void permission_free(permission *p) {
    free(p->text);
    free(p->pairs);
    p->text = p->pairs = NULL;
}

/* Parse one token. WF_ERR_PARSE for a malformed permission; RES_NAMED,
 * RES_INCLUDE and RES_UNKNOWN keep only their text. */
static wf_status permission_parse(const char *token, size_t len,
                                  permission *p) {
    static const struct {
        const char *name;
        resource kind;
        const char *positional;
    } kinds[] = {
        {"repo", RES_REPO, "collection"},   {"rpc", RES_RPC, "lxm"},
        {"blob", RES_BLOB, "accept"},       {"account", RES_ACCOUNT, "attr"},
        {"identity", RES_IDENTITY, "attr"}, {"space", RES_SPACE, "spaceType"},
        {"include", RES_INCLUDE, NULL},     {"transition", RES_NAMED, NULL},
        {"atproto", RES_NAMED, NULL}};
    const char *end, *query, *colon, *name = NULL;
    size_t prefix, i;
    char *out;
    int valid;

    memset(p, 0, sizeof(*p));
    p->text = malloc(len + 1);
    if (!p->text) return WF_ERR_ALLOC;
    memcpy(p->text, token, len);
    p->text[len] = '\0';
    end = p->text + len;
    query = strchr(p->text, '?');
    colon = strchr(p->text, ':');
    if (colon && query && colon > query) colon = NULL;
    prefix = (size_t)((colon ? colon : query ? query : end) - p->text);

    p->kind = RES_UNKNOWN;
    for (i = 0; i < sizeof(kinds) / sizeof(kinds[0]); i++) {
        if (strlen(kinds[i].name) == prefix &&
            memcmp(p->text, kinds[i].name, prefix) == 0) {
            p->kind = kinds[i].kind;
            name = kinds[i].positional;
        }
    }
    if (p->kind == RES_NAMED || p->kind == RES_INCLUDE ||
        p->kind == RES_UNKNOWN)
        return WF_OK;

    /* Decoding only shortens; the room beyond `len` is for the positional
     * parameter's name, the terminators and a value for a bare name. */
    p->pairs = malloc(len * 2 + 16);
    if (!p->pairs) return WF_ERR_ALLOC;
    out = p->pairs;
    if (colon) {
        const char *stop = query ? query : end;
        strcpy(out, name);
        out += strlen(name) + 1;
        if (!decode(colon + 1, (size_t)(stop - colon - 1), 0, &out))
            return WF_ERR_PARSE;
    }
    while (query && query[1]) {
        const char *start = query + 1;
        const char *stop = strchr(start, '&');
        const char *equals;
        char *key = out;
        if (!stop) stop = end;
        query = stop < end ? stop : NULL;
        if (stop == start) continue;
        equals = memchr(start, '=', (size_t)(stop - start));
        if (!equals) equals = stop;
        if (!decode(start, (size_t)(equals - start), 1, &out) || !*key)
            return WF_ERR_PARSE;
        /* A parameter may not be given both ways. */
        if (colon && strcmp(key, name) == 0) return WF_ERR_PARSE;
        if (!decode(equals < stop ? equals + 1 : stop,
                    (size_t)(equals < stop ? stop - equals - 1 : 0), 1, &out))
            return WF_ERR_PARSE;
    }
    *out = '\0';
    valid = permission_valid(p);
    if (valid < 0) return WF_ERR_ALLOC;
    return valid ? WF_OK : WF_ERR_PARSE;
}

/* The next space-separated token of `*cursor`, or NULL. */
static const char *next_token(const char **cursor, size_t *len) {
    const char *start = *cursor;
    while (*start == ' ') start++;
    if (!*start) return NULL;
    *len = strcspn(start, " ");
    *cursor = start + *len;
    return start;
}

typedef struct {
    permission *items;
    size_t count;
    const char *subject;
} grant;

/* Every granted permission that can be used. */
static wf_status grant_parse(const char *scope, const char *subject,
                             grant *out) {
    const char *cursor = scope, *token;
    size_t len, total = 0;
    out->items = NULL;
    out->count = 0;
    out->subject = subject;
    while (next_token(&cursor, &len)) total++;
    if (!total) return WF_OK;
    out->items = calloc(total, sizeof(*out->items));
    if (!out->items) return WF_ERR_ALLOC;
    cursor = scope;
    while ((token = next_token(&cursor, &len)) != NULL) {
        permission *p = &out->items[out->count];
        wf_status s = permission_parse(token, len, p);
        if (s == WF_OK) {
            out->count++;
        } else {
            permission_free(p);
            if (s != WF_ERR_PARSE) return s;
        }
    }
    return WF_OK;
}

static void grant_free(grant *g) {
    size_t i;
    for (i = 0; i < g->count; i++) permission_free(&g->items[i]);
    free(g->items);
}

static int named_granted(const grant *g, const char *text) {
    size_t i;
    for (i = 0; i < g->count; i++)
        if (g->items[i].kind == RES_NAMED &&
            strcmp(g->items[i].text, text) == 0)
            return 1;
    return 0;
}

static int repo_granted(const grant *g, const char *collection,
                        const char *action) {
    size_t i;
    for (i = 0; i < g->count; i++) {
        const permission *p = &g->items[i];
        if (p->kind == RES_REPO && has_or_star(p, "collection", collection) &&
            (!first_value(p, "action") || has_value(p, "action", action)))
            return 1;
    }
    return 0;
}

static int rpc_granted(const grant *g, const char *lxm, const char *aud) {
    size_t i;
    for (i = 0; i < g->count; i++) {
        const permission *p = &g->items[i];
        if (p->kind == RES_RPC && has_or_star(p, "lxm", lxm) &&
            has_or_star(p, "aud", aud))
            return 1;
    }
    return 0;
}

static int same_text_ignoring_case(const char *a, const char *b, size_t n) {
    size_t i;
    for (i = 0; i < n; i++) {
        char x = a[i], y = b[i];
        if (x >= 'A' && x <= 'Z') x = (char)(x - 'A' + 'a');
        if (y >= 'A' && y <= 'Z') y = (char)(y - 'A' + 'a');
        if (x != y) return 0;
        if (!x) break;
    }
    return 1;
}

static int blob_granted(const grant *g, const char *mime) {
    size_t i;
    for (i = 0; i < g->count; i++) {
        const permission *p = &g->items[i];
        const char *cursor = NULL, *accept;
        if (p->kind != RES_BLOB) continue;
        while ((accept = next_value(p, "accept", &cursor)) != NULL) {
            size_t n = strlen(accept);
            if (strcmp(accept, "*/*") == 0 ||
                same_text_ignoring_case(accept, mime, strlen(mime) + 1) ||
                (n > 2 && strcmp(accept + n - 2, "/*") == 0 &&
                 same_text_ignoring_case(accept, mime, n - 1)))
                return 1;
        }
    }
    return 0;
}

static int account_granted(const grant *g, const char *attr,
                           const char *action) {
    size_t i;
    for (i = 0; i < g->count; i++) {
        const permission *p = &g->items[i];
        if (p->kind != RES_ACCOUNT || !has_value(p, "attr", attr)) continue;
        if (has_value(p, "action", "manage") ||
            has_value(p, "action", action) ||
            (!first_value(p, "action") && strcmp(action, "read") == 0))
            return 1;
    }
    return 0;
}

static int identity_granted(const grant *g, const char *attr) {
    size_t i;
    for (i = 0; i < g->count; i++)
        if (g->items[i].kind == RES_IDENTITY &&
            has_or_star(&g->items[i], "attr", attr))
            return 1;
    return 0;
}

static const char *space_authority(const permission *p, const char *subject) {
    const char *v = first_value(p, "authority");
    if (!v) v = "self";
    return subject && strcmp(v, "self") == 0 ? subject : v;
}

/* One operation on the spaces `required` names: `action` on `collection`
 * (NULL for a read) or the management operation `manage`. */
static int space_granted(const grant *g, const permission *required,
                         const char *action, const char *collection,
                         const char *manage) {
    const char *type = first_value(required, "spaceType");
    const char *authority = space_authority(required, g->subject);
    const char *skey = first_value(required, "skey");
    size_t i;
    if (!skey) skey = "*";
    for (i = 0; i < g->count; i++) {
        const permission *p = &g->items[i];
        const char *held;
        if (p->kind != RES_SPACE || !has_or_star(p, "spaceType", type))
            continue;
        held = space_authority(p, g->subject);
        if (strcmp(held, "*") != 0 && strcmp(held, authority) != 0) continue;
        held = first_value(p, "skey");
        if (held && strcmp(held, "*") != 0 && strcmp(held, skey) != 0) continue;
        if (manage) {
            if (has_value(p, "manage", manage)) return 1;
        } else if (strcmp(action, "read") == 0 ||
                   strcmp(action, "read_self") == 0) {
            if (!first_value(p, "action") || has_value(p, "action", "read") ||
                has_value(p, "action", action))
                return 1;
        } else if ((!first_value(p, "action") ||
                    has_value(p, "action", action)) &&
                   /* No collection grants no write. */
                   has_or_star(p, "collection", collection)) {
            return 1;
        }
    }
    return 0;
}

static int space_is_write(const char *action) {
    return strcmp(action, "read") != 0 && strcmp(action, "read_self") != 0;
}

/* Every operation `required` asks for, one at a time. */
static int space_allowed(const grant *g, const permission *required) {
    const char *cursor = NULL, *value;
    int named = first_value(required, "action") != NULL;
    size_t i = 0;
    for (;;) {
        const char *action = named
                                 ? next_value(required, "action", &cursor)
                                 : (i < 4 ? SPACE_DEFAULT_ACTIONS[i++] : NULL);
        const char *held = NULL, *collection;
        if (!action) break;
        if (!space_is_write(action)) {
            if (!space_granted(g, required, action, NULL, NULL)) return 0;
            continue;
        }
        while ((collection = next_value(required, "collection", &held)) != NULL)
            if (!space_granted(g, required, action, collection, NULL)) return 0;
    }
    cursor = NULL;
    while ((value = next_value(required, "manage", &cursor)) != NULL)
        if (!space_granted(g, required, NULL, NULL, value)) return 0;
    return 1;
}

static int permission_allowed(const grant *g, const permission *r) {
    const char *cursor = NULL, *value;
    size_t i;
    switch (r->kind) {
        case RES_NAMED:
            return named_granted(g, r->text);
        case RES_REPO:
            while ((value = next_value(r, "collection", &cursor)) != NULL) {
                if (first_value(r, "action")) {
                    const char *held = NULL, *action;
                    while ((action = next_value(r, "action", &held)) != NULL)
                        if (!repo_granted(g, value, action)) return 0;
                } else {
                    for (i = 0; i < 3; i++)
                        if (!repo_granted(g, value, REPO_ACTIONS[i])) return 0;
                }
            }
            return 1;
        case RES_RPC:
            while ((value = next_value(r, "lxm", &cursor)) != NULL)
                if (!rpc_granted(g, value, first_value(r, "aud"))) return 0;
            return 1;
        case RES_BLOB:
            while ((value = next_value(r, "accept", &cursor)) != NULL)
                if (!blob_granted(g, value)) return 0;
            return 1;
        case RES_ACCOUNT:
            if (!first_value(r, "action"))
                return account_granted(g, first_value(r, "attr"), "read");
            while ((value = next_value(r, "action", &cursor)) != NULL)
                if (!account_granted(g, first_value(r, "attr"), value))
                    return 0;
            return 1;
        case RES_IDENTITY:
            return identity_granted(g, first_value(r, "attr"));
        case RES_SPACE:
            return space_allowed(g, r);
        default:
            return 0;
    }
}

/* Whether a space permission asks to write without saying what. */
static int space_write_unnamed(const permission *p) {
    const char *cursor = NULL, *action;
    if (p->kind != RES_SPACE || first_value(p, "collection")) return 0;
    if (!first_value(p, "action")) return 1;
    while ((action = next_value(p, "action", &cursor)) != NULL)
        if (space_is_write(action)) return 1;
    return 0;
}

wf_status wf_oauth_scope_allows(const char *granted, const char *required,
                                const char *subject, int *allowed) {
    grant g;
    const char *cursor, *token;
    size_t len, seen = 0;
    wf_status status;
    int all = 1;
    if (!allowed) return WF_ERR_INVALID_ARG;
    *allowed = 0;
    if (!granted || !required || (subject && !wf_syntax_did_is_valid(subject)))
        return WF_ERR_INVALID_ARG;
    status = grant_parse(granted, subject, &g);
    if (status != WF_OK) {
        grant_free(&g);
        return status;
    }
    /* Every required permission is checked even after one is refused, so an
     * error in `required` shows whatever was granted. */
    cursor = required;
    while (status == WF_OK && (token = next_token(&cursor, &len)) != NULL) {
        permission r;
        status = permission_parse(token, len, &r);
        if (status == WF_ERR_PARSE ||
            (status == WF_OK && r.kind == RES_UNKNOWN))
            status = WF_ERR_INVALID_ARG;
        else if (status == WF_OK &&
                 (r.kind == RES_INCLUDE || space_write_unnamed(&r)))
            status = WF_ERR_UNSUPPORTED;
        if (status == WF_OK && !permission_allowed(&g, &r)) all = 0;
        permission_free(&r);
        seen++;
    }
    if (status == WF_OK && !seen) status = WF_ERR_INVALID_ARG;
    if (status == WF_OK) *allowed = all && named_granted(&g, "atproto");
    grant_free(&g);
    return status;
}
