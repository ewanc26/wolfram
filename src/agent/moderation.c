/*
 * moderation.c — moderation decision engine implementation.
 *
 * Computes moderation decisions based on labels, blocks, mutes, hidden posts,
 * and muted words. Self-contained: no network I/O.
 *
 * Reference: atproto/packages/api/src/moderation/ (TypeScript)
 */

#include "wolfram/moderation.h"
#include "moderation_internal.h"
#include "wolfram/util.h"
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <stdio.h>
#include <time.h>
#include <cJSON.h>

/* ------------------------------------------------------------------ */
/* Built-in behavior constants                                          */
/* ------------------------------------------------------------------ */

const wf_mod_behavior WF_MOD_BLOCK_BEHAVIOR = {
    .profile_list = WF_MOD_ACTION_BLUR,
    .profile_view = WF_MOD_ACTION_ALERT,
    .avatar = WF_MOD_ACTION_BLUR,
    .banner = WF_MOD_ACTION_BLUR,
    .display_name = WF_MOD_ACTION_NONE,
    .content_list = WF_MOD_ACTION_BLUR,
    .content_view = WF_MOD_ACTION_BLUR,
    .content_media = WF_MOD_ACTION_NONE};

const wf_mod_behavior WF_MOD_MUTE_BEHAVIOR = {
    .profile_list = WF_MOD_ACTION_INFORM,
    .profile_view = WF_MOD_ACTION_ALERT,
    .avatar = WF_MOD_ACTION_NONE,
    .banner = WF_MOD_ACTION_NONE,
    .display_name = WF_MOD_ACTION_NONE,
    .content_list = WF_MOD_ACTION_BLUR,
    .content_view = WF_MOD_ACTION_INFORM,
    .content_media = WF_MOD_ACTION_NONE};

const wf_mod_behavior WF_MOD_MUTEWORD_BEHAVIOR = {
    .profile_list = WF_MOD_ACTION_NONE,
    .profile_view = WF_MOD_ACTION_NONE,
    .avatar = WF_MOD_ACTION_NONE,
    .banner = WF_MOD_ACTION_NONE,
    .display_name = WF_MOD_ACTION_NONE,
    .content_list = WF_MOD_ACTION_BLUR,
    .content_view = WF_MOD_ACTION_BLUR,
    .content_media = WF_MOD_ACTION_NONE};

const wf_mod_behavior WF_MOD_HIDE_BEHAVIOR = {
    .profile_list = WF_MOD_ACTION_NONE,
    .profile_view = WF_MOD_ACTION_NONE,
    .avatar = WF_MOD_ACTION_NONE,
    .banner = WF_MOD_ACTION_NONE,
    .display_name = WF_MOD_ACTION_NONE,
    .content_list = WF_MOD_ACTION_BLUR,
    .content_view = WF_MOD_ACTION_BLUR,
    .content_media = WF_MOD_ACTION_NONE};

const wf_mod_behavior WF_MOD_NOOP_BEHAVIOR = {
    .profile_list = WF_MOD_ACTION_NONE,
    .profile_view = WF_MOD_ACTION_NONE,
    .avatar = WF_MOD_ACTION_NONE,
    .banner = WF_MOD_ACTION_NONE,
    .display_name = WF_MOD_ACTION_NONE,
    .content_list = WF_MOD_ACTION_NONE,
    .content_view = WF_MOD_ACTION_NONE,
    .content_media = WF_MOD_ACTION_NONE};

/* ------------------------------------------------------------------ */
/* Utility functions                                                    */
/* ------------------------------------------------------------------ */

/* Match the reference SDK's comparison against new Date().toISOString().
 * Lexicon datetime values are RFC 3339 strings; the API emits canonical UTC
 * timestamps, whose fixed-width representation sorts chronologically. */
static int mute_word_has_expired(const char *expires_at) {
    time_t now;
    struct tm utc;
    char now_iso[25];

    if (!expires_at || !expires_at[0]) return 0;
    now = time(NULL);
#if defined(_WIN32)
    if (gmtime_s(&utc, &now) != 0) return 0;
#else
    if (!gmtime_r(&now, &utc)) return 0;
#endif
    if (strftime(now_iso, sizeof(now_iso), "%Y-%m-%dT%H:%M:%S", &utc) == 0)
        return 0;
    snprintf(now_iso + 19, sizeof(now_iso) - 19, ".000Z");
    return strcmp(expires_at, now_iso) < 0;
}

static int str_eq(const char *a, const char *b) {
    if (!a && !b) return 1;
    if (!a || !b) return 0;
    return strcmp(a, b) == 0;
}

__attribute__((unused)) static int str_starts_with(const char *s,
                                                   const char *prefix) {
    if (!s || !prefix) return 0;
    size_t lp = strlen(prefix);
    return strncmp(s, prefix, lp) == 0;
}

static int str_ends_with(const char *s, const char *suffix) {
    if (!s || !suffix) return 0;
    size_t ls = strlen(s), lf = strlen(suffix);
    if (lf > ls) return 0;
    return strcmp(s + ls - lf, suffix) == 0;
}

wf_mod_action wf_mod_behavior_get(const wf_mod_behavior *beh,
                                  wf_mod_context ctx) {
    if (!beh) return WF_MOD_ACTION_NONE;
    switch (ctx) {
        case WF_MOD_CTX_PROFILE_LIST:
            return beh->profile_list;
        case WF_MOD_CTX_PROFILE_VIEW:
            return beh->profile_view;
        case WF_MOD_CTX_AVATAR:
            return beh->avatar;
        case WF_MOD_CTX_BANNER:
            return beh->banner;
        case WF_MOD_CTX_DISPLAY_NAME:
            return beh->display_name;
        case WF_MOD_CTX_CONTENT_LIST:
            return beh->content_list;
        case WF_MOD_CTX_CONTENT_VIEW:
            return beh->content_view;
        case WF_MOD_CTX_CONTENT_MEDIA:
            return beh->content_media;
        default:
            return WF_MOD_ACTION_NONE;
    }
}

/* ------------------------------------------------------------------ */
/* Label definition lookup                                              */
/* ------------------------------------------------------------------ */

const wf_mod_label_def *wf_mod_find_label_def(const wf_mod_opts *opts,
                                              const char *identifier,
                                              const char *labeler_did) {
    if (!opts || !identifier) return NULL;

    /* First, check labeler-specific definitions */
    if (labeler_did) {
        for (size_t i = 0; i < opts->label_def_count; i++) {
            const wf_mod_label_def *def = &opts->label_defs[i];
            if (def->defined_by && str_eq(def->defined_by, labeler_did) &&
                str_eq(def->identifier, identifier)) {
                return def;
            }
        }
    }

    /* Then check global definitions (defined_by == NULL) */
    for (size_t i = 0; i < opts->label_def_count; i++) {
        const wf_mod_label_def *def = &opts->label_defs[i];
        if (def->defined_by == NULL && str_eq(def->identifier, identifier)) {
            return def;
        }
    }

    return NULL;
}

/* Whether `labelers` holds a preference of `did`'s for a label. */
static int find_labeler_pref(wf_mod_label_pref *out,
                             const wf_mod_labeler_pref *labelers, size_t count,
                             const char *did, const char *label) {
    for (size_t i = 0; i < count; i++) {
        const wf_mod_labeler_pref *lp = &labelers[i];
        if (!str_eq(lp->did, did)) continue;
        for (size_t j = 0; j < lp->label_count; j++) {
            if (str_eq(lp->label_identifiers[j], label)) {
                *out = lp->label_prefs[j];
                return 1;
            }
        }
    }
    return 0;
}

wf_mod_label_pref wf_mod_get_label_pref(const wf_mod_opts *opts,
                                        const wf_mod_label_def *def,
                                        const char *labeler_did) {
    if (!def) return WF_MOD_PREF_IGNORE;

    /* If not configurable, use default setting */
    if (!def->configurable) {
        return def->default_setting;
    }

    /* If adult and adult content not enabled, hide */
    if ((def->flags & WF_MOD_FLAG_ADULT) &&
        !opts->prefs.adult_content_enabled) {
        return WF_MOD_PREF_HIDE;
    }

    /* Check labeler-specific preference */
    if (labeler_did && !str_eq(labeler_did, opts->user_did)) {
        wf_mod_label_pref pref;
        if (find_labeler_pref(&pref, opts->prefs.labelers,
                              opts->prefs.labeler_count, labeler_did,
                              def->identifier) ||
            find_labeler_pref(&pref, opts->prefs.other_labelers,
                              opts->prefs.other_labeler_count, labeler_did,
                              def->identifier))
            return pref;
    }

    /* Check global preference */
    for (size_t i = 0; i < opts->prefs.global_label_count; i++) {
        if (str_eq(opts->prefs.global_label_identifiers[i], def->identifier)) {
            return opts->prefs.global_label_prefs[i];
        }
    }

    /* Fall back to default setting */
    return def->default_setting;
}

/* ------------------------------------------------------------------ */
/* Label interpretation                                                 */
/* ------------------------------------------------------------------ */

wf_status wf_mod_interpret_label_def(wf_mod_label_def *out,
                                     const char *identifier,
                                     const char *defined_by, const char *blurs,
                                     const char *severity, int adult_only,
                                     const char *default_setting) {
    if (!out || !identifier) return WF_ERR_INVALID_ARG;

    memset(out, 0, sizeof(*out));
    out->identifier = wf_str_dup(identifier);
    out->defined_by = wf_str_dup(defined_by);
    out->configurable = 1;

    /* Default setting */
    if (default_setting && str_eq(default_setting, "hide")) {
        out->default_setting = WF_MOD_PREF_HIDE;
    } else if (default_setting && str_eq(default_setting, "ignore")) {
        out->default_setting = WF_MOD_PREF_IGNORE;
    } else {
        out->default_setting = WF_MOD_PREF_WARN;
    }

    /* Flags */
    out->flags = WF_MOD_FLAG_NO_SELF;
    if (adult_only) {
        out->flags |= WF_MOD_FLAG_ADULT;
    }

    /* Determine alert/inform action from severity */
    wf_mod_action alert_or_inform = WF_MOD_ACTION_NONE;
    if (severity && str_eq(severity, "alert")) {
        alert_or_inform = WF_MOD_ACTION_ALERT;
    } else if (severity && str_eq(severity, "inform")) {
        alert_or_inform = WF_MOD_ACTION_INFORM;
    }

    /* Initialize all behaviors to none */
    for (int i = 0; i < 3; i++) {
        out->behaviors[i] = WF_MOD_NOOP_BEHAVIOR;
    }

    /* Compute behaviors based on blurs target */
    if (blurs && str_eq(blurs, "content")) {
        /* target=account */
        out->behaviors[WF_MOD_TARGET_ACCOUNT].profile_list = alert_or_inform;
        out->behaviors[WF_MOD_TARGET_ACCOUNT].profile_view = alert_or_inform;
        out->behaviors[WF_MOD_TARGET_ACCOUNT].content_list = WF_MOD_ACTION_BLUR;
        out->behaviors[WF_MOD_TARGET_ACCOUNT].content_view =
            adult_only ? WF_MOD_ACTION_BLUR : alert_or_inform;
        /* target=profile */
        out->behaviors[WF_MOD_TARGET_PROFILE].profile_list = alert_or_inform;
        out->behaviors[WF_MOD_TARGET_PROFILE].profile_view = alert_or_inform;
        /* target=content */
        out->behaviors[WF_MOD_TARGET_CONTENT].content_list = WF_MOD_ACTION_BLUR;
        out->behaviors[WF_MOD_TARGET_CONTENT].content_view =
            adult_only ? WF_MOD_ACTION_BLUR : alert_or_inform;
    } else if (blurs && str_eq(blurs, "media")) {
        /* target=account */
        out->behaviors[WF_MOD_TARGET_ACCOUNT].profile_list = alert_or_inform;
        out->behaviors[WF_MOD_TARGET_ACCOUNT].profile_view = alert_or_inform;
        out->behaviors[WF_MOD_TARGET_ACCOUNT].avatar = WF_MOD_ACTION_BLUR;
        out->behaviors[WF_MOD_TARGET_ACCOUNT].banner = WF_MOD_ACTION_BLUR;
        /* target=profile */
        out->behaviors[WF_MOD_TARGET_PROFILE].profile_list = alert_or_inform;
        out->behaviors[WF_MOD_TARGET_PROFILE].profile_view = alert_or_inform;
        out->behaviors[WF_MOD_TARGET_PROFILE].avatar = WF_MOD_ACTION_BLUR;
        out->behaviors[WF_MOD_TARGET_PROFILE].banner = WF_MOD_ACTION_BLUR;
        /* target=content */
        out->behaviors[WF_MOD_TARGET_CONTENT].content_media =
            WF_MOD_ACTION_BLUR;
    } else {
        /* blurs=none */
        /* target=account */
        out->behaviors[WF_MOD_TARGET_ACCOUNT].profile_list = alert_or_inform;
        out->behaviors[WF_MOD_TARGET_ACCOUNT].profile_view = alert_or_inform;
        out->behaviors[WF_MOD_TARGET_ACCOUNT].content_list = alert_or_inform;
        out->behaviors[WF_MOD_TARGET_ACCOUNT].content_view = alert_or_inform;
        /* target=profile */
        out->behaviors[WF_MOD_TARGET_PROFILE].profile_list = alert_or_inform;
        out->behaviors[WF_MOD_TARGET_PROFILE].profile_view = alert_or_inform;
        /* target=content */
        out->behaviors[WF_MOD_TARGET_CONTENT].content_list = alert_or_inform;
        out->behaviors[WF_MOD_TARGET_CONTENT].content_view = alert_or_inform;
    }

    return WF_OK;
}

void wf_mod_label_def_free(wf_mod_label_def *def) {
    if (!def) return;
    free(def->identifier);
    free(def->defined_by);
    def->identifier = NULL;
    def->defined_by = NULL;
}

/* ------------------------------------------------------------------ */
/* Decision lifecycle                                                   */
/* ------------------------------------------------------------------ */

wf_status wf_mod_decision_init(wf_mod_decision *d) {
    if (!d) return WF_ERR_INVALID_ARG;
    memset(d, 0, sizeof(*d));
    d->cause_capacity = 8;
    d->causes = calloc(d->cause_capacity, sizeof(wf_mod_cause));
    if (!d->causes) {
        d->cause_capacity = 0;
        return WF_ERR_ALLOC;
    }
    return WF_OK;
}

static void cause_free(wf_mod_cause *c) {
    if (!c) return;
    if (c->type == WF_MOD_CAUSE_LABEL) {
        free(c->label.src);
        free(c->label.uri);
        free(c->label.val);
        free(c->label.cts);
        free(c->label.cid);
        free(c->label.exp);
    }
    if (c->type == WF_MOD_CAUSE_MUTE_WORD && c->matches) {
        for (size_t i = 0; i < c->match_count; i++) {
            free(c->matches[i].value);
            free(c->matches[i].predicate);
        }
        free(c->matches);
    }
    memset(c, 0, sizeof(*c));
}

void wf_mod_decision_free(wf_mod_decision *d) {
    if (!d) return;
    for (size_t i = 0; i < d->cause_count; i++) {
        cause_free(&d->causes[i]);
    }
    free(d->causes);
    free(d->did);
    memset(d, 0, sizeof(*d));
}

static wf_status ensure_capacity(wf_mod_decision *d) {
    if (d->cause_count < d->cause_capacity) return WF_OK;
    size_t new_cap = d->cause_capacity * 2;
    if (new_cap == 0) new_cap = 8;
    wf_mod_cause *new_arr = realloc(d->causes, new_cap * sizeof(wf_mod_cause));
    if (!new_arr) return WF_ERR_ALLOC;
    /* Zero the new slots */
    memset(new_arr + d->cause_count, 0,
           (new_cap - d->cause_count) * sizeof(wf_mod_cause));
    d->causes = new_arr;
    d->cause_capacity = new_cap;
    return WF_OK;
}

static wf_status add_cause(wf_mod_decision *d, const wf_mod_cause *cause) {
    wf_status st = ensure_capacity(d);
    if (st != WF_OK) return st;
    d->causes[d->cause_count++] = *cause;
    return WF_OK;
}

/* Deep-copy a cause into dst, taking ownership of any copied heap data.
 * The copy is independent: freeing src does not affect dst. */
static wf_status cause_copy_deep(wf_mod_cause *dst, const wf_mod_cause *src) {
    *dst = *src;
    if (src->type == WF_MOD_CAUSE_LABEL) {
        dst->label.src = wf_str_dup(src->label.src);
        dst->label.uri = wf_str_dup(src->label.uri);
        dst->label.val = wf_str_dup(src->label.val);
        dst->label.cts = wf_str_dup(src->label.cts);
        dst->label.cid = wf_str_dup(src->label.cid);
        dst->label.exp = wf_str_dup(src->label.exp);
        dst->label.neg = src->label.neg;
        dst->label.has_cid = src->label.has_cid;
        dst->label.ver = src->label.ver;
    } else if (src->type == WF_MOD_CAUSE_MUTE_WORD && src->match_count > 0) {
        dst->matches = calloc(src->match_count, sizeof(wf_mod_mute_word_match));
        if (!dst->matches) return WF_ERR_ALLOC;
        for (size_t i = 0; i < src->match_count; i++) {
            dst->matches[i].value = wf_str_dup(src->matches[i].value);
            dst->matches[i].predicate = wf_str_dup(src->matches[i].predicate);
        }
    }
    return WF_OK;
}

wf_status wf_mod_decision_merge(wf_mod_decision *out, const wf_mod_decision *a,
                                const wf_mod_decision *b) {
    if (!out) return WF_ERR_INVALID_ARG;
    wf_status st = wf_mod_decision_init(out);
    if (st != WF_OK) return st;

    const wf_mod_decision *first = a ? a : b;
    if (first) {
        out->did = wf_str_dup(first->did);
        out->is_me = first->is_me;
    }

    if (a) {
        for (size_t i = 0; i < a->cause_count; i++) {
            wf_mod_cause c;
            wf_status cs = cause_copy_deep(&c, &a->causes[i]);
            if (cs != WF_OK) {
                wf_mod_decision_free(out);
                return cs;
            }
            st = add_cause(out, &c);
            if (st != WF_OK) {
                cause_free(&c);
                wf_mod_decision_free(out);
                return st;
            }
        }
    }
    if (b) {
        for (size_t i = 0; i < b->cause_count; i++) {
            wf_mod_cause c;
            wf_status cs = cause_copy_deep(&c, &b->causes[i]);
            if (cs != WF_OK) {
                wf_mod_decision_free(out);
                return cs;
            }
            st = add_cause(out, &c);
            if (st != WF_OK) {
                cause_free(&c);
                wf_mod_decision_free(out);
                return st;
            }
        }
    }
    return WF_OK;
}

void wf_mod_decision_downgrade(wf_mod_decision *d) {
    if (!d) return;
    for (size_t i = 0; i < d->cause_count; i++) {
        d->causes[i].downgraded = 1;
    }
}

int wf_mod_decision_blocked(const wf_mod_decision *d) {
    if (!d) return 0;
    for (size_t i = 0; i < d->cause_count; i++) {
        if (d->causes[i].type == WF_MOD_CAUSE_BLOCKING ||
            d->causes[i].type == WF_MOD_CAUSE_BLOCKED_BY ||
            d->causes[i].type == WF_MOD_CAUSE_BLOCK_OTHER) {
            return 1;
        }
    }
    return 0;
}

int wf_mod_decision_muted(const wf_mod_decision *d) {
    if (!d) return 0;
    for (size_t i = 0; i < d->cause_count; i++) {
        if (d->causes[i].type == WF_MOD_CAUSE_MUTED) {
            return 1;
        }
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* UI computation                                                       */
/* ------------------------------------------------------------------ */

static int cause_is_block(const wf_mod_cause *c) {
    return c->type == WF_MOD_CAUSE_BLOCKING ||
           c->type == WF_MOD_CAUSE_BLOCKED_BY ||
           c->type == WF_MOD_CAUSE_BLOCK_OTHER;
}

static wf_status ui_append(wf_mod_cause **arr, size_t *count, size_t *cap,
                           const wf_mod_cause *cause) {
    if (*count >= *cap) {
        size_t nc = (*cap == 0) ? 4 : *cap * 2;
        wf_mod_cause *na = realloc(*arr, nc * sizeof(wf_mod_cause));
        if (!na) return WF_ERR_ALLOC;
        *arr = na;
        *cap = nc;
    }
    (*arr)[(*count)++] = *cause;
    return WF_OK;
}

wf_status wf_mod_decision_ui(const wf_mod_decision *d, wf_mod_context ctx,
                             wf_mod_ui *out) {
    if (!d || !out) return WF_ERR_INVALID_ARG;
    memset(out, 0, sizeof(*out));

    for (size_t i = 0; i < d->cause_count; i++) {
        const wf_mod_cause *c = &d->causes[i];

        if (cause_is_block(c)) {
            if (d->is_me) continue;
            if (ctx == WF_MOD_CTX_PROFILE_LIST ||
                ctx == WF_MOD_CTX_CONTENT_LIST) {
                ui_append(&out->filters, &out->filter_count, &(size_t){0}, c);
            }
            if (!c->downgraded) {
                wf_mod_action a =
                    wf_mod_behavior_get(&WF_MOD_BLOCK_BEHAVIOR, ctx);
                if (a == WF_MOD_ACTION_BLUR) {
                    out->no_override = 1;
                    ui_append(&out->blurs, &out->blur_count, &(size_t){0}, c);
                } else if (a == WF_MOD_ACTION_ALERT) {
                    ui_append(&out->alerts, &out->alert_count, &(size_t){0}, c);
                } else if (a == WF_MOD_ACTION_INFORM) {
                    ui_append(&out->informs, &out->inform_count, &(size_t){0},
                              c);
                }
            }
        } else if (c->type == WF_MOD_CAUSE_MUTED) {
            if (d->is_me) continue;
            if (ctx == WF_MOD_CTX_PROFILE_LIST ||
                ctx == WF_MOD_CTX_CONTENT_LIST) {
                ui_append(&out->filters, &out->filter_count, &(size_t){0}, c);
            }
            if (!c->downgraded) {
                wf_mod_action a =
                    wf_mod_behavior_get(&WF_MOD_MUTE_BEHAVIOR, ctx);
                if (a == WF_MOD_ACTION_BLUR) {
                    ui_append(&out->blurs, &out->blur_count, &(size_t){0}, c);
                } else if (a == WF_MOD_ACTION_ALERT) {
                    ui_append(&out->alerts, &out->alert_count, &(size_t){0}, c);
                } else if (a == WF_MOD_ACTION_INFORM) {
                    ui_append(&out->informs, &out->inform_count, &(size_t){0},
                              c);
                }
            }
        } else if (c->type == WF_MOD_CAUSE_MUTE_WORD) {
            if (d->is_me) continue;
            if (ctx == WF_MOD_CTX_CONTENT_LIST) {
                ui_append(&out->filters, &out->filter_count, &(size_t){0}, c);
            }
            if (!c->downgraded) {
                wf_mod_action a =
                    wf_mod_behavior_get(&WF_MOD_MUTEWORD_BEHAVIOR, ctx);
                if (a == WF_MOD_ACTION_BLUR) {
                    ui_append(&out->blurs, &out->blur_count, &(size_t){0}, c);
                } else if (a == WF_MOD_ACTION_ALERT) {
                    ui_append(&out->alerts, &out->alert_count, &(size_t){0}, c);
                } else if (a == WF_MOD_ACTION_INFORM) {
                    ui_append(&out->informs, &out->inform_count, &(size_t){0},
                              c);
                }
            }
        } else if (c->type == WF_MOD_CAUSE_HIDDEN) {
            if (ctx == WF_MOD_CTX_PROFILE_LIST ||
                ctx == WF_MOD_CTX_CONTENT_LIST) {
                ui_append(&out->filters, &out->filter_count, &(size_t){0}, c);
            }
            if (!c->downgraded) {
                wf_mod_action a =
                    wf_mod_behavior_get(&WF_MOD_HIDE_BEHAVIOR, ctx);
                if (a == WF_MOD_ACTION_BLUR) {
                    ui_append(&out->blurs, &out->blur_count, &(size_t){0}, c);
                } else if (a == WF_MOD_ACTION_ALERT) {
                    ui_append(&out->alerts, &out->alert_count, &(size_t){0}, c);
                } else if (a == WF_MOD_ACTION_INFORM) {
                    ui_append(&out->informs, &out->inform_count, &(size_t){0},
                              c);
                }
            }
        } else if (c->type == WF_MOD_CAUSE_LABEL) {
            /* Filter logic for hide settings */
            if (ctx == WF_MOD_CTX_PROFILE_LIST &&
                c->target == WF_MOD_TARGET_ACCOUNT) {
                if (c->setting == WF_MOD_PREF_HIDE && !d->is_me) {
                    ui_append(&out->filters, &out->filter_count, &(size_t){0},
                              c);
                }
            } else if (ctx == WF_MOD_CTX_CONTENT_LIST &&
                       (c->target == WF_MOD_TARGET_ACCOUNT ||
                        c->target == WF_MOD_TARGET_CONTENT)) {
                if (c->setting == WF_MOD_PREF_HIDE && !d->is_me) {
                    ui_append(&out->filters, &out->filter_count, &(size_t){0},
                              c);
                }
            }
            if (!c->downgraded) {
                wf_mod_action a = wf_mod_behavior_get(&c->behavior, ctx);
                if (a == WF_MOD_ACTION_BLUR) {
                    ui_append(&out->blurs, &out->blur_count, &(size_t){0}, c);
                    if (c->no_override && !d->is_me) {
                        out->no_override = 1;
                    }
                } else if (a == WF_MOD_ACTION_ALERT) {
                    ui_append(&out->alerts, &out->alert_count, &(size_t){0}, c);
                } else if (a == WF_MOD_ACTION_INFORM) {
                    ui_append(&out->informs, &out->inform_count, &(size_t){0},
                              c);
                }
            }
        }
    }

    return WF_OK;
}

void wf_mod_ui_free(wf_mod_ui *ui) {
    if (!ui) return;
    free(ui->filters);
    free(ui->blurs);
    free(ui->alerts);
    free(ui->informs);
    memset(ui, 0, sizeof(*ui));
}

/* ------------------------------------------------------------------ */
/* Cause adders                                                         */
/* ------------------------------------------------------------------ */

wf_status wf_mod_add_blocking(wf_mod_decision *d, const char *blocking_uri) {
    if (!d) return WF_ERR_INVALID_ARG;
    if (!blocking_uri) return WF_OK;
    wf_mod_cause c = {0};
    c.type = WF_MOD_CAUSE_BLOCKING;
    c.priority = 3;
    return add_cause(d, &c);
}

wf_status wf_mod_add_blocked_by(wf_mod_decision *d, int blocked_by) {
    if (!d) return WF_ERR_INVALID_ARG;
    if (!blocked_by) return WF_OK;
    wf_mod_cause c = {0};
    c.type = WF_MOD_CAUSE_BLOCKED_BY;
    c.priority = 4;
    return add_cause(d, &c);
}

wf_status wf_mod_add_block_other(wf_mod_decision *d, int block_other) {
    if (!d) return WF_ERR_INVALID_ARG;
    if (!block_other) return WF_OK;
    wf_mod_cause c = {0};
    c.type = WF_MOD_CAUSE_BLOCK_OTHER;
    c.priority = 4;
    return add_cause(d, &c);
}

wf_status wf_mod_add_muted(wf_mod_decision *d, int muted) {
    if (!d) return WF_ERR_INVALID_ARG;
    if (!muted) return WF_OK;
    wf_mod_cause c = {0};
    c.type = WF_MOD_CAUSE_MUTED;
    c.priority = 6;
    return add_cause(d, &c);
}

wf_status wf_mod_add_hidden(wf_mod_decision *d, int hidden) {
    if (!d) return WF_ERR_INVALID_ARG;
    if (!hidden) return WF_OK;
    wf_mod_cause c = {0};
    c.type = WF_MOD_CAUSE_HIDDEN;
    c.priority = 6;
    return add_cause(d, &c);
}

wf_status wf_mod_add_muted_word(wf_mod_decision *d,
                                const wf_mod_mute_word_match *matches,
                                size_t match_count) {
    if (!d) return WF_ERR_INVALID_ARG;
    if (!matches || match_count == 0) return WF_OK;

    wf_mod_cause c = {0};
    c.type = WF_MOD_CAUSE_MUTE_WORD;
    c.priority = 6;
    c.match_count = match_count;
    c.matches = calloc(match_count, sizeof(wf_mod_mute_word_match));
    if (!c.matches) return WF_ERR_ALLOC;
    for (size_t i = 0; i < match_count; i++) {
        c.matches[i].value = wf_str_dup(matches[i].value);
        c.matches[i].predicate = wf_str_dup(matches[i].predicate);
    }
    return add_cause(d, &c);
}

wf_status wf_mod_add_label(wf_mod_decision *d, wf_mod_label_target target,
                           const wf_mod_label *label, const wf_mod_opts *opts) {
    if (!d || !label || !opts) return WF_ERR_INVALID_ARG;

    /* Find label definition */
    const wf_mod_label_def *def =
        wf_mod_find_label_def(opts, label->val, label->src);
    if (!def) {
        /* Ignore labels we don't understand */
        return WF_OK;
    }

    /* Self-labelled means applied by the subject itself (upstream compares
     * against the decision's DID, the author), not by the viewer: authors
     * mark their own posts porn, nudity and so on, and are not labelers
     * anybody subscribes to. */
    int is_self = d->did && label->src && str_eq(label->src, d->did);

    /* Skip labelers not configured by the user (unless self) */
    if (!is_self) {
        int found = 0;
        for (size_t i = 0; i < opts->prefs.labeler_count; i++) {
            if (str_eq(opts->prefs.labelers[i].did, label->src)) {
                found = 1;
                break;
            }
        }
        if (!found) return WF_OK;
    }

    /* Skip self-labels with no-self flag */
    if (is_self && (def->flags & WF_MOD_FLAG_NO_SELF)) {
        return WF_OK;
    }

    /* Get label preference */
    wf_mod_label_pref pref = wf_mod_get_label_pref(opts, def, label->src);

    /* Ignore labels the user has asked to ignore */
    if (pref == WF_MOD_PREF_IGNORE) {
        return WF_OK;
    }

    /* Ignore 'unauthed' labels when the user is authed */
    if ((def->flags & WF_MOD_FLAG_UNAUTHED) && opts->user_did) {
        return WF_OK;
    }

    /* Compute priority */
    int priority;
    int no_override = 0;

    if ((def->flags & WF_MOD_FLAG_NO_OVERRIDE) ||
        ((def->flags & WF_MOD_FLAG_ADULT) &&
         !opts->prefs.adult_content_enabled)) {
        priority = 1;
        no_override = 1;
    } else if (pref == WF_MOD_PREF_HIDE) {
        priority = 2;
    } else {
        /* Determine severity from behavior */
        const wf_mod_behavior *beh = &def->behaviors[target];
        if (beh->profile_view == WF_MOD_ACTION_BLUR ||
            beh->content_view == WF_MOD_ACTION_BLUR) {
            priority = 5;
        } else if (beh->content_list == WF_MOD_ACTION_BLUR ||
                   beh->content_media == WF_MOD_ACTION_BLUR) {
            priority = 7;
        } else {
            priority = 8;
        }
    }

    /* Add the cause */
    wf_mod_cause c = {0};
    c.type = WF_MOD_CAUSE_LABEL;
    c.priority = (uint32_t)priority;
    c.downgraded = 0;
    c.label.src = wf_str_dup(label->src);
    c.label.uri = wf_str_dup(label->uri);
    c.label.val = wf_str_dup(label->val);
    c.label.cts = wf_str_dup(label->cts);
    c.label.cid = wf_str_dup(label->cid);
    c.label.exp = wf_str_dup(label->exp);
    c.label.neg = label->neg;
    c.label.has_cid = label->has_cid;
    c.label.ver = label->ver;
    c.label_def = def;
    c.target = target;
    c.setting = pref;
    c.behavior = def->behaviors[target];
    c.no_override = no_override;

    return add_cause(d, &c);
}

/* ------------------------------------------------------------------ */
/* Subject deciders                                                     */
/* ------------------------------------------------------------------ */

static void set_did_and_me(wf_mod_decision *d, const char *did,
                           const wf_mod_opts *opts) {
    d->did = wf_str_dup(did);
    d->is_me = (opts->user_did && str_eq(did, opts->user_did)) ? 1 : 0;
}

static int is_account_label(const wf_mod_label *label) {
    /* Account labels are those NOT on the profile/self URI */
    if (!label->uri) return 1;
    return !str_ends_with(label->uri, "/app.bsky.actor.profile/self") ||
           str_eq(label->val, "!no-unauthenticated");
}

static int is_profile_label(const wf_mod_label *label) {
    if (!label->uri) return 0;
    return str_ends_with(label->uri, "/app.bsky.actor.profile/self");
}

/* True when label L is revoked by some negation label in `labels`: a negation
 * label (neg==1) of the same value from the same source, scoped to the same
 * subject (by cid when both carry a cid, otherwise by uri). Implements atproto
 * label-negation semantics (a later negated label cancels an earlier one). */
static int label_is_negated(const wf_mod_label *L, const wf_mod_label *labels,
                            size_t count) {
    for (size_t i = 0; i < count; i++) {
        const wf_mod_label *N = &labels[i];
        if (!N->neg) continue;
        if (!str_eq(N->val, L->val)) continue;
        if (!str_eq(N->src, L->src)) continue;
        if (N->has_cid) {
            if (!L->has_cid) continue;
            if (!str_eq(N->cid, L->cid)) continue;
        } else {
            if (!str_eq(N->uri, L->uri)) continue;
        }
        return 1;
    }
    return 0;
}

/* Add a label to the decision, honoring negation: a negation label produces no
 * active cause, and a label revoked by a negation label in the set is skipped.
 */
static wf_status
add_label_negation_aware(wf_mod_decision *out, wf_mod_label_target target,
                         const wf_mod_label *label, const wf_mod_label *labels,
                         size_t count, const wf_mod_opts *opts) {
    if (label->neg) return WF_OK;
    if (label_is_negated(label, labels, count)) return WF_OK;
    return wf_mod_add_label(out, target, label, opts);
}

wf_status wf_mod_decide_account(wf_mod_decision *out,
                                const wf_mod_subject_profile *subject,
                                const wf_mod_opts *opts) {
    if (!out || !subject || !opts) return WF_ERR_INVALID_ARG;

    wf_status st = wf_mod_decision_init(out);
    if (st != WF_OK) return st;

    set_did_and_me(out, subject->did, opts);

    /* Mute */
    if (subject->viewer.muted) {
        wf_mod_add_muted(out, 1);
    }
    /* Blocking */
    if (subject->viewer.blocking) {
        wf_mod_add_blocking(out, subject->viewer.blocking);
    }
    /* Blocked by */
    if (subject->viewer.blocked_by) {
        wf_mod_add_blocked_by(out, 1);
    }

    /* Account labels */
    for (size_t i = 0; i < subject->label_count; i++) {
        if (is_account_label(&subject->labels[i])) {
            add_label_negation_aware(out, WF_MOD_TARGET_ACCOUNT,
                                     &subject->labels[i], subject->labels,
                                     subject->label_count, opts);
        }
    }

    return WF_OK;
}

wf_status wf_mod_decide_profile(wf_mod_decision *out,
                                const wf_mod_subject_profile *subject,
                                const wf_mod_opts *opts) {
    if (!out || !subject || !opts) return WF_ERR_INVALID_ARG;

    wf_status st = wf_mod_decision_init(out);
    if (st != WF_OK) return st;

    set_did_and_me(out, subject->did, opts);

    /* Profile labels only */
    for (size_t i = 0; i < subject->label_count; i++) {
        if (is_profile_label(&subject->labels[i])) {
            add_label_negation_aware(out, WF_MOD_TARGET_PROFILE,
                                     &subject->labels[i], subject->labels,
                                     subject->label_count, opts);
        }
    }

    return WF_OK;
}

wf_status wf_mod_decide_post(wf_mod_decision *out,
                             const wf_mod_subject_post *subject,
                             const wf_mod_opts *opts) {
    if (!out || !subject || !opts) return WF_ERR_INVALID_ARG;

    /* Build subject decision (content labels + hidden + mute words) */
    wf_mod_decision subject_d;
    wf_status st = wf_mod_decision_init(&subject_d);
    if (st != WF_OK) return st;

    set_did_and_me(&subject_d, subject->author.did, opts);

    /* Content labels */
    for (size_t i = 0; i < subject->label_count; i++) {
        add_label_negation_aware(&subject_d, WF_MOD_TARGET_CONTENT,
                                 &subject->labels[i], subject->labels,
                                 subject->label_count, opts);
    }

    /* Check hidden posts */
    int hidden = 0;
    for (size_t i = 0; i < opts->prefs.hidden_post_count; i++) {
        if (str_eq(opts->prefs.hidden_posts[i], subject->uri)) {
            hidden = 1;
            break;
        }
    }
    wf_mod_add_hidden(&subject_d, hidden);

    /* Mute word matching */
    if (!subject_d.is_me && opts->prefs.muted_word_count > 0 && subject->text) {
        wf_mod_mute_word_match *matches = NULL;
        size_t match_count = 0;
        wf_mod_match_mute_words(&matches, &match_count, opts->prefs.muted_words,
                                opts->prefs.muted_word_count, subject->text,
                                NULL, 0, NULL, 0);
        if (match_count > 0) {
            wf_mod_add_muted_word(&subject_d, matches, match_count);
            wf_mod_mute_word_matches_free(matches, match_count);
        }
    }

    /* Build account decision */
    wf_mod_decision account_d;
    st = wf_mod_decide_account(&account_d, &subject->author, opts);
    if (st != WF_OK) {
        wf_mod_decision_free(&subject_d);
        return st;
    }

    /* Build profile decision */
    wf_mod_decision profile_d;
    st = wf_mod_decide_profile(&profile_d, &subject->author, opts);
    if (st != WF_OK) {
        wf_mod_decision_free(&subject_d);
        wf_mod_decision_free(&account_d);
        return st;
    }

    /* Merge: subject + account + profile */
    wf_mod_decision merged1;
    st = wf_mod_decision_merge(&merged1, &subject_d, &account_d);
    if (st != WF_OK) {
        wf_mod_decision_free(&subject_d);
        wf_mod_decision_free(&account_d);
        wf_mod_decision_free(&profile_d);
        return st;
    }

    wf_mod_decision merged2;
    st = wf_mod_decision_merge(&merged2, &merged1, &profile_d);
    if (st != WF_OK) {
        wf_mod_decision_free(&subject_d);
        wf_mod_decision_free(&account_d);
        wf_mod_decision_free(&profile_d);
        wf_mod_decision_free(&merged1);
        return st;
    }

    *out = merged2;

    wf_mod_decision_free(&subject_d);
    wf_mod_decision_free(&account_d);
    wf_mod_decision_free(&profile_d);
    wf_mod_decision_free(&merged1);

    return WF_OK;
}

wf_status wf_mod_decide_notification(wf_mod_decision *out,
                                     const wf_mod_subject_post *subject,
                                     const wf_mod_opts *opts) {
    /* Notification moderation is the same as post moderation for now */
    return wf_mod_decide_post(out, subject, opts);
}

wf_status wf_mod_decide_feed_generator(wf_mod_decision *out,
                                       const wf_mod_subject_feed_gen *subject,
                                       const wf_mod_opts *opts) {
    if (!out || !subject || !opts) return WF_ERR_INVALID_ARG;

    /* Merge account + profile + content labels */
    wf_mod_decision account_d;
    wf_status st = wf_mod_decide_account(&account_d, &subject->creator, opts);
    if (st != WF_OK) return st;

    wf_mod_decision profile_d;
    st = wf_mod_decide_profile(&profile_d, &subject->creator, opts);
    if (st != WF_OK) {
        wf_mod_decision_free(&account_d);
        return st;
    }

    /* Content labels on the feed generator */
    wf_mod_decision content_d;
    st = wf_mod_decision_init(&content_d);
    if (st != WF_OK) {
        wf_mod_decision_free(&account_d);
        wf_mod_decision_free(&profile_d);
        return st;
    }
    set_did_and_me(&content_d, subject->creator.did, opts);
    for (size_t i = 0; i < subject->label_count; i++) {
        add_label_negation_aware(&content_d, WF_MOD_TARGET_CONTENT,
                                 &subject->labels[i], subject->labels,
                                 subject->label_count, opts);
    }

    wf_mod_decision merged1;
    st = wf_mod_decision_merge(&merged1, &account_d, &profile_d);
    if (st != WF_OK) {
        wf_mod_decision_free(&account_d);
        wf_mod_decision_free(&profile_d);
        wf_mod_decision_free(&content_d);
        return st;
    }

    st = wf_mod_decision_merge(out, &merged1, &content_d);
    wf_mod_decision_free(&account_d);
    wf_mod_decision_free(&profile_d);
    wf_mod_decision_free(&content_d);
    wf_mod_decision_free(&merged1);

    return st;
}

wf_status wf_mod_decide_user_list(wf_mod_decision *out,
                                  const wf_mod_subject_user_list *subject,
                                  const wf_mod_opts *opts) {
    if (!out || !subject || !opts) return WF_ERR_INVALID_ARG;

    /* Merge account + profile + content labels */
    wf_mod_decision account_d;
    wf_status st = wf_mod_decide_account(&account_d, &subject->creator, opts);
    if (st != WF_OK) return st;

    wf_mod_decision profile_d;
    st = wf_mod_decide_profile(&profile_d, &subject->creator, opts);
    if (st != WF_OK) {
        wf_mod_decision_free(&account_d);
        return st;
    }

    /* Content labels on the list */
    wf_mod_decision content_d;
    st = wf_mod_decision_init(&content_d);
    if (st != WF_OK) {
        wf_mod_decision_free(&account_d);
        wf_mod_decision_free(&profile_d);
        return st;
    }
    set_did_and_me(&content_d, subject->creator.did, opts);
    for (size_t i = 0; i < subject->label_count; i++) {
        add_label_negation_aware(&content_d, WF_MOD_TARGET_CONTENT,
                                 &subject->labels[i], subject->labels,
                                 subject->label_count, opts);
    }

    wf_mod_decision merged1;
    st = wf_mod_decision_merge(&merged1, &account_d, &profile_d);
    if (st != WF_OK) {
        wf_mod_decision_free(&account_d);
        wf_mod_decision_free(&profile_d);
        wf_mod_decision_free(&content_d);
        return st;
    }

    st = wf_mod_decision_merge(out, &merged1, &content_d);
    wf_mod_decision_free(&account_d);
    wf_mod_decision_free(&profile_d);
    wf_mod_decision_free(&content_d);
    wf_mod_decision_free(&merged1);

    return st;
}

wf_status wf_mod_decide_status(wf_mod_decision *out,
                               const wf_mod_subject_profile *subject,
                               const wf_mod_opts *opts) {
    /* Status moderation is account-level only for now */
    return wf_mod_decide_account(out, subject, opts);
}

/* ------------------------------------------------------------------ */
/* Mute word matching                                                   */
/* ------------------------------------------------------------------ */

/* Language exceptions — languages that don't use spaces */
static int is_language_exception(const char *lang) {
    if (!lang) return 0;
    return str_eq(lang, "ja") || str_eq(lang, "zh") || str_eq(lang, "ko") ||
           str_eq(lang, "th") || str_eq(lang, "vi");
}

/* Check if a character is a punctuation character (simplified) */
static int is_punct(char c) {
    return (c >= '!' && c <= '/') || (c >= ':' && c <= '@') ||
           (c >= '[' && c <= '`') || (c >= '{' && c <= '~');
}

/* Check if a character is whitespace */
static int is_space(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' ||
           c == '\v';
}

/* Lowercase a string in-place */
static void to_lower(char *s) {
    for (; *s; s++) *s = (char)tolower((unsigned char)*s);
}

/* Check if word contains any punctuation */
static int word_has_punct(const char *w) {
    for (; *w; w++)
        if (is_punct(*w)) return 1;
    return 0;
}

/* Check if word contains space or punctuation */
static int word_has_space_or_punct(const char *w) {
    for (; *w; w++)
        if (is_space(*w) || is_punct(*w)) return 1;
    return 0;
}

/* Trim leading/trailing punctuation from the word of `len` bytes at s (returns
 * pointer into s). The word is not NUL-terminated: it ends where the text's
 * next space is, so its length is given, not taken from strlen. */
static const char *trim_punct(const char *s, size_t len, size_t *out_len) {
    while (len > 0 && is_punct(s[0])) {
        s++;
        len--;
    }
    while (len > 0 && is_punct(s[len - 1])) len--;
    *out_len = len;
    return s;
}

wf_status wf_mod_match_mute_words(wf_mod_mute_word_match **out_matches,
                                  size_t *out_count,
                                  const wf_mod_muted_word *muted_words,
                                  size_t muted_word_count, const char *text,
                                  const char *const *tags, size_t tag_count,
                                  const char *lang, int following) {
    if (!out_matches || !out_count) return WF_ERR_INVALID_ARG;
    *out_matches = NULL;
    *out_count = 0;

    if (!muted_words || muted_word_count == 0 || !text) return WF_OK;

    int exception = is_language_exception(lang);

    /* Lowercase the text */
    size_t text_len = strlen(text);
    char *post_text = malloc(text_len + 1);
    if (!post_text) return WF_ERR_ALLOC;
    memcpy(post_text, text, text_len + 1);
    to_lower(post_text);

    /* Collect lowercase tags */
    char **lower_tags = NULL;
    if (tag_count > 0) {
        lower_tags = calloc(tag_count, sizeof(char *));
        if (!lower_tags) {
            free(post_text);
            return WF_ERR_ALLOC;
        }
        for (size_t i = 0; i < tag_count; i++) {
            if (tags[i]) {
                lower_tags[i] = wf_str_dup(tags[i]);
                if (lower_tags[i]) to_lower(lower_tags[i]);
            }
        }
    }

    /* Allocate result array (max = muted_word_count) */
    wf_mod_mute_word_match *results =
        calloc(muted_word_count, sizeof(wf_mod_mute_word_match));
    if (!results) {
        free(post_text);
        for (size_t i = 0; i < tag_count; i++)
            free(lower_tags ? lower_tags[i] : NULL);
        free(lower_tags);
        return WF_ERR_ALLOC;
    }
    size_t result_count = 0;

    for (size_t i = 0; i < muted_word_count; i++) {
        const wf_mod_muted_word *mw = &muted_words[i];
        if (!mw->value) continue;

        char *muted_word = wf_str_dup(mw->value);
        if (!muted_word) continue;
        to_lower(muted_word);
        size_t mw_len = strlen(muted_word);

        /* Expired mute words are ignored; future timed mutes remain active. */
        if (mute_word_has_expired(mw->expires_at)) {
            free(muted_word);
            continue;
        }

        /* Check actor target */
        if (mw->actor_target && str_eq(mw->actor_target, "exclude-following") &&
            following) {
            free(muted_word);
            continue;
        }

        /* Check tags */
        int tag_match = 0;
        for (size_t t = 0; t < tag_count; t++) {
            if (lower_tags && lower_tags[t] &&
                str_eq(lower_tags[t], muted_word)) {
                tag_match = 1;
                break;
            }
        }
        if (tag_match) {
            results[result_count].value = wf_str_dup(mw->value);
            results[result_count].predicate = wf_str_dup(mw->value);
            result_count++;
            free(muted_word);
            continue;
        }

        /* Rest of checks are for content target only */
        if (!mw->targets_content) {
            free(muted_word);
            continue;
        }

        /* Single character or language exception: use substring match */
        if (mw_len == 1 || exception) {
            if (strstr(post_text, muted_word)) {
                results[result_count].value = wf_str_dup(mw->value);
                results[result_count].predicate = wf_str_dup(mw->value);
                result_count++;
            }
            free(muted_word);
            continue;
        }

        /* Too long */
        if (mw_len > text_len) {
            free(muted_word);
            continue;
        }

        /* Exact match */
        if (strcmp(muted_word, post_text) == 0) {
            results[result_count].value = wf_str_dup(mw->value);
            results[result_count].predicate = wf_str_dup(mw->value);
            result_count++;
            free(muted_word);
            continue;
        }

        /* Muted phrase with space or punctuation */
        if (word_has_space_or_punct(muted_word) &&
            strstr(post_text, muted_word)) {
            results[result_count].value = wf_str_dup(mw->value);
            results[result_count].predicate = wf_str_dup(mw->value);
            result_count++;
            free(muted_word);
            continue;
        }

        /* Split text into words and compare */
        {
            char *p = post_text;
            int found = 0;
            while (*p && !found) {
                /* Skip whitespace */
                while (*p && is_space(*p)) p++;
                if (!*p) break;

                /* Find end of word */
                char *word_start = p;
                while (*p && !is_space(*p)) p++;
                size_t word_len = (size_t)(p - word_start);

                /* Compare exact word */
                if (word_len == mw_len &&
                    strncmp(word_start, muted_word, mw_len) == 0) {
                    results[result_count].value = wf_str_dup(mw->value);
                    /* Copy the matched word */
                    char *pred = malloc(word_len + 1);
                    if (pred) {
                        memcpy(pred, word_start, word_len);
                        pred[word_len] = '\0';
                        results[result_count].predicate = pred;
                    }
                    result_count++;
                    found = 1;
                    break;
                }

                /* Trim punctuation and compare */
                size_t trimmed_len;
                const char *trimmed =
                    trim_punct(word_start, word_len, &trimmed_len);
                if (trimmed_len > 0) {
                    /* Punctuation at the muted word's end is ignored too:
                     * "cat." matches "cat" (muted_words.h). */
                    size_t key_len = mw_len;
                    while (key_len > 0 && is_punct(muted_word[key_len - 1]))
                        key_len--;
                    if (key_len > 0 && trimmed_len == key_len &&
                        strncmp(trimmed, muted_word, key_len) == 0) {
                        results[result_count].value = wf_str_dup(mw->value);
                        char *pred = malloc(word_len + 1);
                        if (pred) {
                            memcpy(pred, word_start, word_len);
                            pred[word_len] = '\0';
                            results[result_count].predicate = pred;
                        }
                        result_count++;
                        found = 1;
                        break;
                    }

                    /* If word has internal punctuation, try splitting */
                    if (trimmed_len > 0 && word_has_punct(trimmed)) {
                        /* Try replacing punctuation with spaces */
                        char *spaced = malloc(trimmed_len + 1);
                        if (spaced) {
                            memcpy(spaced, trimmed, trimmed_len);
                            spaced[trimmed_len] = '\0';
                            for (size_t c = 0; c < trimmed_len; c++) {
                                if (is_punct(spaced[c])) spaced[c] = ' ';
                            }
                            if (strcmp(spaced, muted_word) == 0) {
                                results[result_count].value =
                                    wf_str_dup(mw->value);
                                char *pred = malloc(word_len + 1);
                                if (pred) {
                                    memcpy(pred, word_start, word_len);
                                    pred[word_len] = '\0';
                                    results[result_count].predicate = pred;
                                }
                                result_count++;
                                found = 1;
                                free(spaced);
                                break;
                            }

                            /* Try contiguous (remove spaces) */
                            char *contig = malloc(trimmed_len + 1);
                            if (contig) {
                                size_t ci = 0;
                                for (size_t c = 0; c < trimmed_len; c++) {
                                    if (!is_space(spaced[c]))
                                        contig[ci++] = spaced[c];
                                }
                                contig[ci] = '\0';
                                if (strcmp(contig, muted_word) == 0) {
                                    results[result_count].value =
                                        wf_str_dup(mw->value);
                                    char *pred = malloc(word_len + 1);
                                    if (pred) {
                                        memcpy(pred, word_start, word_len);
                                        pred[word_len] = '\0';
                                        results[result_count].predicate = pred;
                                    }
                                    result_count++;
                                    found = 1;
                                    free(contig);
                                    free(spaced);
                                    break;
                                }
                                free(contig);
                            }
                            free(spaced);
                        }
                    }
                }
            }
        }

        free(muted_word);
    }

    free(post_text);
    for (size_t i = 0; i < tag_count; i++)
        free(lower_tags ? lower_tags[i] : NULL);
    free(lower_tags);

    if (result_count > 0) {
        *out_matches = results;
        *out_count = result_count;
    } else {
        free(results);
    }

    return WF_OK;
}

void wf_mod_mute_word_matches_free(wf_mod_mute_word_match *matches,
                                   size_t count) {
    if (!matches) return;
    for (size_t i = 0; i < count; i++) {
        free(matches[i].value);
        free(matches[i].predicate);
    }
    free(matches);
}

/* ------------------------------------------------------------------ */
/* JSON ingestion                                                       */
/* ------------------------------------------------------------------ */

/* Forward declarations for the mutually-referential pref parsers. */
static wf_status parse_pref_item(wf_mod_prefs *p, const cJSON *item);
static wf_status parse_moderation_prefs(wf_mod_prefs *p, const cJSON *mp);

/* Append a duplicated string to a growable char* array. */
static wf_status json_strarr_push(char ***arr, size_t *count, size_t *cap,
                                  const char *s) {
    if (!s) return WF_OK;
    if (*count >= *cap) {
        size_t nc = (*cap == 0) ? 4 : *cap * 2;
        char **na = realloc(*arr, nc * sizeof(char *));
        if (!na) return WF_ERR_ALLOC;
        *arr = na;
        *cap = nc;
    }
    (*arr)[*count] = wf_str_dup(s);
    if (!(*arr)[*count]) return WF_ERR_ALLOC;
    (*count)++;
    return WF_OK;
}

/* Append a labeler preference (DID only) to a growable labeler array. */
static wf_status json_labeler_push(wf_mod_labeler_pref **arr, size_t *count,
                                   size_t *cap, const char *did) {
    if (!did) return WF_OK;
    if (*count >= *cap) {
        size_t nc = (*cap == 0) ? 2 : *cap * 2;
        wf_mod_labeler_pref *na =
            realloc(*arr, nc * sizeof(wf_mod_labeler_pref));
        if (!na) return WF_ERR_ALLOC;
        *arr = na;
        *cap = nc;
    }
    wf_mod_labeler_pref *lp = &(*arr)[*count];
    memset(lp, 0, sizeof(*lp));
    lp->did = wf_str_dup(did);
    if (!lp->did) return WF_ERR_ALLOC;
    (*count)++;
    return WF_OK;
}

/* Append a muted word to a growable muted-word array. */
static wf_status json_muted_word_push(wf_mod_muted_word **arr, size_t *count,
                                      size_t *cap,
                                      const wf_mod_muted_word *mw) {
    if (*count >= *cap) {
        size_t nc = (*cap == 0) ? 4 : *cap * 2;
        wf_mod_muted_word *na = realloc(*arr, nc * sizeof(wf_mod_muted_word));
        if (!na) return WF_ERR_ALLOC;
        *arr = na;
        *cap = nc;
    }
    wf_mod_muted_word *dst = &(*arr)[*count];
    memset(dst, 0, sizeof(*dst));
    dst->value = wf_str_dup(mw->value);
    dst->actor_target = wf_str_dup(mw->actor_target);
    dst->expires_at = wf_str_dup(mw->expires_at);
    dst->targets_content = mw->targets_content;
    dst->targets_tag = mw->targets_tag;
    if (!dst->value) return WF_ERR_ALLOC;
    (*count)++;
    return WF_OK;
}

static const char *json_str(const cJSON *item) {
    if (item && cJSON_IsString(item) && item->valuestring) {
        return item->valuestring;
    }
    return NULL;
}

/* Map a visibility string to a label preference. */
static wf_mod_label_pref json_visibility_to_pref(const char *vis) {
    if (!vis) return WF_MOD_PREF_WARN;
    if (strcmp(vis, "hide") == 0) return WF_MOD_PREF_HIDE;
    /* "show" is the old spelling of "ignore". */
    if (strcmp(vis, "ignore") == 0 || strcmp(vis, "show") == 0)
        return WF_MOD_PREF_IGNORE;
    return WF_MOD_PREF_WARN;
}

/* Apply one content-label / global label entry to prefs. */
static wf_status apply_global_label(wf_mod_prefs *p, const char *label,
                                    const char *vis) {
    if (!label) return WF_OK;
    wf_mod_label_pref pref = json_visibility_to_pref(vis);
    /* Overwrite if the label already exists. */
    for (size_t i = 0; i < p->global_label_count; i++) {
        if (str_eq(p->global_label_identifiers[i], label)) {
            p->global_label_prefs[i] = pref;
            return WF_OK;
        }
    }
    if (p->global_label_count >= p->global_label_cap) {
        size_t nc = (p->global_label_cap == 0) ? 4 : p->global_label_cap * 2;
        /* Keep each array as soon as it has moved: realloc frees the old one.
         */
        char **ids = realloc(p->global_label_identifiers, nc * sizeof(char *));
        if (!ids) return WF_ERR_ALLOC;
        p->global_label_identifiers = ids;
        wf_mod_label_pref *prefs =
            realloc(p->global_label_prefs, nc * sizeof(wf_mod_label_pref));
        if (!prefs) return WF_ERR_ALLOC;
        p->global_label_prefs = prefs;
        p->global_label_cap = nc;
    }
    p->global_label_identifiers[p->global_label_count] = wf_str_dup(label);
    p->global_label_prefs[p->global_label_count] = pref;
    if (!p->global_label_identifiers[p->global_label_count])
        return WF_ERR_ALLOC;
    p->global_label_count++;
    return WF_OK;
}

/* Set one label's preference for one subscribed labeler. */
static wf_status apply_labeler_label(wf_mod_labeler_pref *lp, const char *label,
                                     const char *vis) {
    wf_mod_label_pref pref = json_visibility_to_pref(vis);
    for (size_t i = 0; i < lp->label_count; i++) {
        if (str_eq(lp->label_identifiers[i], label)) {
            lp->label_prefs[i] = pref;
            return WF_OK;
        }
    }
    size_t n = lp->label_count + 1;
    char **ids = realloc(lp->label_identifiers, n * sizeof(char *));
    if (!ids) return WF_ERR_ALLOC;
    lp->label_identifiers = ids;
    wf_mod_label_pref *prefs =
        realloc(lp->label_prefs, n * sizeof(wf_mod_label_pref));
    if (!prefs) return WF_ERR_ALLOC;
    lp->label_prefs = prefs;
    ids[lp->label_count] = wf_str_dup(label);
    if (!ids[lp->label_count]) return WF_ERR_ALLOC;
    prefs[lp->label_count] = pref;
    lp->label_count++;
    return WF_OK;
}

/* Apply an app.bsky.actor.defs#contentLabelPref. One that names a labeler the
 * user does not subscribe to is set aside, in case the client adds it. */
static wf_status apply_content_label_pref(wf_mod_prefs *p, const cJSON *item) {
    const char *label =
        json_str(cJSON_GetObjectItemCaseSensitive(item, "label"));
    const char *vis =
        json_str(cJSON_GetObjectItemCaseSensitive(item, "visibility"));
    const char *did =
        json_str(cJSON_GetObjectItemCaseSensitive(item, "labelerDid"));
    if (!label) return WF_OK;
    if (!did) return apply_global_label(p, label, vis);
    for (size_t i = 0; i < p->labeler_count; i++) {
        if (str_eq(p->labelers[i].did, did))
            return apply_labeler_label(&p->labelers[i], label, vis);
    }
    size_t i = 0;
    while (i < p->other_labeler_count && !str_eq(p->other_labelers[i].did, did))
        i++;
    if (i == p->other_labeler_count) {
        wf_status st =
            json_labeler_push(&p->other_labelers, &p->other_labeler_count,
                              &p->other_labeler_cap, did);
        if (st != WF_OK) return st;
    }
    return apply_labeler_label(&p->other_labelers[i], label, vis);
}

/* Carry a preference saved under an old label name over to the new one. */
static wf_status remap_legacy_labels(wf_mod_prefs *p) {
    static const char *const names[][2] = {
        {"gore", "graphic-media"}, {"nsfw", "porn"}, {"suggestive", "sexual"}};
    for (size_t n = 0; n < sizeof(names) / sizeof(names[0]); n++) {
        for (size_t i = 0; i < p->global_label_count; i++) {
            if (!str_eq(p->global_label_identifiers[i], names[n][0])) continue;
            wf_mod_label_pref old = p->global_label_prefs[i];
            const char *vis = old == WF_MOD_PREF_HIDE     ? "hide"
                              : old == WF_MOD_PREF_IGNORE ? "ignore"
                                                          : "warn";
            wf_status st = apply_global_label(p, names[n][1], vis);
            if (st != WF_OK) return st;
            break;
        }
    }
    return WF_OK;
}

/* Apply one muted-word object (with value/targets/actorTarget/expiresAt). */
static wf_status apply_muted_word(wf_mod_prefs *p, const cJSON *word) {
    const char *value =
        json_str(cJSON_GetObjectItemCaseSensitive(word, "value"));
    if (!value) return WF_OK;
    wf_mod_muted_word mw;
    memset(&mw, 0, sizeof(mw));
    mw.value = (char *)value;
    mw.actor_target =
        (char *)json_str(cJSON_GetObjectItemCaseSensitive(word, "actorTarget"));
    mw.expires_at =
        (char *)json_str(cJSON_GetObjectItemCaseSensitive(word, "expiresAt"));
    cJSON *targets = cJSON_GetObjectItemCaseSensitive(word, "targets");
    if (cJSON_IsArray(targets)) {
        cJSON *t;
        cJSON_ArrayForEach(t, targets) {
            const char *ts = json_str(t);
            if (!ts) continue;
            if (strcmp(ts, "content") == 0)
                mw.targets_content = 1;
            else if (strcmp(ts, "tag") == 0)
                mw.targets_tag = 1;
        }
    }
    return json_muted_word_push(&p->muted_words, &p->muted_word_count,
                                &p->muted_word_cap, &mw);
}

/* Parse a single preference item (by its $type). */
static wf_status parse_pref_item(wf_mod_prefs *p, const cJSON *item) {
    const char *type =
        json_str(cJSON_GetObjectItemCaseSensitive(item, "$type"));
    if (!type) return WF_OK;

    if (str_ends_with(type, "#adultContentPref")) {
        cJSON *enabled = cJSON_GetObjectItemCaseSensitive(item, "enabled");
        if (cJSON_IsBool(enabled)) {
            p->adult_content_enabled = cJSON_IsTrue(enabled) ? 1 : 0;
        }
        return WF_OK;
    }
    if (str_ends_with(type, "#labelersPref")) {
        cJSON *labelers = cJSON_GetObjectItemCaseSensitive(item, "labelers");
        if (cJSON_IsArray(labelers)) {
            cJSON *l;
            cJSON_ArrayForEach(l, labelers) {
                const char *did =
                    json_str(cJSON_GetObjectItemCaseSensitive(l, "did"));
                wf_status st = json_labeler_push(
                    &p->labelers, &p->labeler_count, &p->labeler_cap, did);
                if (st != WF_OK) return st;
            }
        }
        return WF_OK;
    }
    if (str_ends_with(type, "#contentLabelPrefs")) {
        cJSON *values = cJSON_GetObjectItemCaseSensitive(item, "values");
        if (cJSON_IsArray(values)) {
            cJSON *v;
            cJSON_ArrayForEach(v, values) {
                const char *label =
                    json_str(cJSON_GetObjectItemCaseSensitive(v, "label"));
                const char *vis =
                    json_str(cJSON_GetObjectItemCaseSensitive(v, "visibility"));
                wf_status st = apply_global_label(p, label, vis);
                if (st != WF_OK) return st;
            }
        }
        return WF_OK;
    }
    if (str_ends_with(type, "#hiddenPostsPref")) {
        cJSON *posts = cJSON_GetObjectItemCaseSensitive(item, "items");
        if (!posts) posts = cJSON_GetObjectItemCaseSensitive(item, "posts");
        if (cJSON_IsArray(posts)) {
            cJSON *pp;
            cJSON_ArrayForEach(pp, posts) {
                wf_status st =
                    json_strarr_push(&p->hidden_posts, &p->hidden_post_count,
                                     &p->hidden_post_cap, json_str(pp));
                if (st != WF_OK) return st;
            }
        }
        return WF_OK;
    }
    if (str_ends_with(type, "#mutedWordsPref")) {
        cJSON *words = cJSON_GetObjectItemCaseSensitive(item, "items");
        if (!words) words = cJSON_GetObjectItemCaseSensitive(item, "words");
        if (cJSON_IsArray(words)) {
            cJSON *w;
            cJSON_ArrayForEach(w, words) {
                wf_status st = apply_muted_word(p, w);
                if (st != WF_OK) return st;
            }
        }
        return WF_OK;
    }
    if (str_ends_with(type, "#moderationPrefs")) {
        return parse_moderation_prefs(p, item);
    }
    return WF_OK;
}

/* Parse a bundled moderationPrefs object (or the sub-object of one). */
static wf_status parse_moderation_prefs(wf_mod_prefs *p, const cJSON *mp) {
    cJSON *adult = cJSON_GetObjectItemCaseSensitive(mp, "adultContentEnabled");
    if (cJSON_IsBool(adult)) {
        p->adult_content_enabled = cJSON_IsTrue(adult) ? 1 : 0;
    }
    cJSON *labelers = cJSON_GetObjectItemCaseSensitive(mp, "labelers");
    if (cJSON_IsArray(labelers)) {
        cJSON *l;
        cJSON_ArrayForEach(l, labelers) {
            const char *did =
                json_str(cJSON_GetObjectItemCaseSensitive(l, "did"));
            wf_status st = json_labeler_push(&p->labelers, &p->labeler_count,
                                             &p->labeler_cap, did);
            if (st != WF_OK) return st;
        }
    }
    cJSON *labels = cJSON_GetObjectItemCaseSensitive(mp, "labels");
    if (cJSON_IsArray(labels)) {
        cJSON *v;
        cJSON_ArrayForEach(v, labels) {
            const char *label =
                json_str(cJSON_GetObjectItemCaseSensitive(v, "label"));
            const char *vis =
                json_str(cJSON_GetObjectItemCaseSensitive(v, "visibility"));
            wf_status st = apply_global_label(p, label, vis);
            if (st != WF_OK) return st;
        }
    }
    cJSON *hidden = cJSON_GetObjectItemCaseSensitive(mp, "hiddenPosts");
    if (cJSON_IsArray(hidden)) {
        cJSON *pp;
        cJSON_ArrayForEach(pp, hidden) {
            wf_status st =
                json_strarr_push(&p->hidden_posts, &p->hidden_post_count,
                                 &p->hidden_post_cap, json_str(pp));
            if (st != WF_OK) return st;
        }
    }
    cJSON *words = cJSON_GetObjectItemCaseSensitive(mp, "mutedWords");
    if (cJSON_IsArray(words)) {
        cJSON *w;
        cJSON_ArrayForEach(w, words) {
            wf_status st = apply_muted_word(p, w);
            if (st != WF_OK) return st;
        }
    }
    return WF_OK;
}

wf_status wf_mod_prefs_from_json(wf_mod_prefs *out, const char *json) {
    if (!out || !json) return WF_ERR_INVALID_ARG;
    memset(out, 0, sizeof(*out));

    cJSON *root = cJSON_Parse(json);
    if (!root) {
        memset(out, 0, sizeof(*out));
        return WF_ERR_INVALID_ARG;
    }

    wf_status st = WF_OK;

    /* Resolve to the preferences collection. */
    cJSON *items = root;
    cJSON *prefs_field = cJSON_GetObjectItemCaseSensitive(root, "preferences");
    if (cJSON_IsArray(prefs_field)) {
        items = prefs_field;
    }

    if (cJSON_IsArray(items)) {
        cJSON *item;
        cJSON_ArrayForEach(item, items) {
            st = parse_pref_item(out, item);
            if (st != WF_OK) goto done;
        }
        /* Second pass: a per-labeler preference may come before the
         * labelersPref that names its labeler. */
        cJSON_ArrayForEach(item, items) {
            const char *type =
                json_str(cJSON_GetObjectItemCaseSensitive(item, "$type"));
            if (!type || !str_ends_with(type, "#contentLabelPref")) continue;
            st = apply_content_label_pref(out, item);
            if (st != WF_OK) goto done;
        }
        st = remap_legacy_labels(out);
    } else if (cJSON_IsObject(items)) {
        /* Could be a flat moderationPrefs object. */
        st = parse_moderation_prefs(out, items);
    }

done:
    cJSON_Delete(root);
    if (st != WF_OK) wf_mod_prefs_free(out);
    return st;
}

static void free_labeler_prefs(wf_mod_labeler_pref *labelers, size_t count) {
    for (size_t i = 0; i < count; i++) {
        free(labelers[i].did);
        free(labelers[i].label_prefs);
        for (size_t j = 0; j < labelers[i].label_count; j++) {
            free(labelers[i].label_identifiers[j]);
        }
        free(labelers[i].label_identifiers);
    }
    free(labelers);
}

void wf_mod_prefs_free(wf_mod_prefs *prefs) {
    if (!prefs) return;
    for (size_t i = 0; i < prefs->global_label_count; i++) {
        free(prefs->global_label_identifiers[i]);
    }
    free(prefs->global_label_identifiers);
    free(prefs->global_label_prefs);

    free_labeler_prefs(prefs->labelers, prefs->labeler_count);
    free_labeler_prefs(prefs->other_labelers, prefs->other_labeler_count);

    for (size_t i = 0; i < prefs->muted_word_count; i++) {
        free(prefs->muted_words[i].value);
        free(prefs->muted_words[i].actor_target);
        free(prefs->muted_words[i].expires_at);
    }
    free(prefs->muted_words);

    for (size_t i = 0; i < prefs->hidden_post_count; i++) {
        free(prefs->hidden_posts[i]);
    }
    free(prefs->hidden_posts);

    memset(prefs, 0, sizeof(*prefs));
}

wf_status wf_mod_label_defs_from_labeler(const char *labeler_did,
                                         const char *json,
                                         wf_mod_label_def **out,
                                         size_t *out_count) {
    if (!out || !out_count || !json) return WF_ERR_INVALID_ARG;
    *out = NULL;
    *out_count = 0;

    cJSON *root = cJSON_Parse(json);
    if (!root) return WF_ERR_INVALID_ARG;

    wf_status st = WF_OK;
    cJSON *defs =
        cJSON_GetObjectItemCaseSensitive(root, "labelValueDefinitions");
    if (!defs) {
        cJSON *policies = cJSON_GetObjectItemCaseSensitive(root, "policies");
        if (cJSON_IsObject(policies)) {
            defs = cJSON_GetObjectItemCaseSensitive(policies,
                                                    "labelValueDefinitions");
        }
    }
    if (!cJSON_IsArray(defs)) {
        cJSON_Delete(root);
        return WF_ERR_INVALID_ARG;
    }

    size_t cap = 0;
    wf_mod_label_def *arr = NULL;
    cJSON *d;
    cJSON_ArrayForEach(d, defs) {
        const char *id =
            json_str(cJSON_GetObjectItemCaseSensitive(d, "identifier"));
        const char *blurs =
            json_str(cJSON_GetObjectItemCaseSensitive(d, "blurs"));
        const char *severity =
            json_str(cJSON_GetObjectItemCaseSensitive(d, "severity"));
        const char *default_setting =
            json_str(cJSON_GetObjectItemCaseSensitive(d, "defaultSetting"));
        cJSON *adult = cJSON_GetObjectItemCaseSensitive(d, "adultOnly");
        int adult_only = cJSON_IsTrue(adult) ? 1 : 0;
        if (!id) continue;
        if (*out_count >= cap) {
            size_t nc = (cap == 0) ? 4 : cap * 2;
            wf_mod_label_def *na = realloc(arr, nc * sizeof(wf_mod_label_def));
            if (!na) {
                st = WF_ERR_ALLOC;
                goto done;
            }
            arr = na;
            cap = nc;
        }
        wf_mod_label_def *def = &arr[*out_count];
        memset(def, 0, sizeof(*def));
        st = wf_mod_interpret_label_def(def, id, labeler_did, blurs, severity,
                                        adult_only, default_setting);
        if (st != WF_OK) goto done;
        (*out_count)++;
    }

done:
    cJSON_Delete(root);
    if (st != WF_OK) {
        if (arr) {
            for (size_t i = 0; i < *out_count; i++)
                wf_mod_label_def_free(&arr[i]);
            free(arr);
        }
        *out = NULL;
        *out_count = 0;
    } else {
        *out = arr;
    }
    return st;
}

/* ------------------------------------------------------------------ */
/* Global label definitions                                             */
/* ------------------------------------------------------------------ */

/* Blurs every surface of whatever the label is on: the shape `!hide`,
 * `!warn` and `!no-unauthenticated` share upstream. */
static void global_blur_all(wf_mod_label_def *def, int display_name_on_acct) {
    wf_mod_behavior *a = &def->behaviors[WF_MOD_TARGET_ACCOUNT];
    wf_mod_behavior *p = &def->behaviors[WF_MOD_TARGET_PROFILE];
    wf_mod_behavior *c = &def->behaviors[WF_MOD_TARGET_CONTENT];
    a->profile_list = WF_MOD_ACTION_BLUR;
    a->profile_view = WF_MOD_ACTION_BLUR;
    a->avatar = WF_MOD_ACTION_BLUR;
    a->banner = WF_MOD_ACTION_BLUR;
    if (display_name_on_acct) a->display_name = WF_MOD_ACTION_BLUR;
    a->content_list = WF_MOD_ACTION_BLUR;
    a->content_view = WF_MOD_ACTION_BLUR;
    p->avatar = WF_MOD_ACTION_BLUR;
    p->banner = WF_MOD_ACTION_BLUR;
    p->display_name = WF_MOD_ACTION_BLUR;
    c->content_list = WF_MOD_ACTION_BLUR;
    c->content_view = WF_MOD_ACTION_BLUR;
}

/* Blurs media only: the shape of the self-applicable adult/graphic labels. */
static void global_blur_media(wf_mod_label_def *def) {
    def->behaviors[WF_MOD_TARGET_ACCOUNT].avatar = WF_MOD_ACTION_BLUR;
    def->behaviors[WF_MOD_TARGET_ACCOUNT].banner = WF_MOD_ACTION_BLUR;
    def->behaviors[WF_MOD_TARGET_PROFILE].avatar = WF_MOD_ACTION_BLUR;
    def->behaviors[WF_MOD_TARGET_PROFILE].banner = WF_MOD_ACTION_BLUR;
    def->behaviors[WF_MOD_TARGET_CONTENT].content_media = WF_MOD_ACTION_BLUR;
}

wf_status wf_mod_global_label_defs(wf_mod_label_def **out, size_t *out_count) {
    static const struct {
        const char *id;
        int configurable;
        wf_mod_label_pref def_setting;
        uint32_t flags;
        int blur_all;             /* 0: media only */
        int display_name_on_acct; /* !warn leaves the account name alone */
    } spec[] = {
        {"!hide", 0, WF_MOD_PREF_HIDE,
         WF_MOD_FLAG_NO_OVERRIDE | WF_MOD_FLAG_NO_SELF, 1, 1},
        {"!warn", 0, WF_MOD_PREF_WARN, WF_MOD_FLAG_NO_SELF, 1, 0},
        {"!no-unauthenticated", 0, WF_MOD_PREF_HIDE,
         WF_MOD_FLAG_NO_OVERRIDE | WF_MOD_FLAG_UNAUTHED, 1, 1},
        {"porn", 1, WF_MOD_PREF_HIDE, WF_MOD_FLAG_ADULT, 0, 0},
        {"sexual", 1, WF_MOD_PREF_WARN, WF_MOD_FLAG_ADULT, 0, 0},
        {"nudity", 1, WF_MOD_PREF_IGNORE, WF_MOD_FLAG_NONE, 0, 0},
        {"graphic-media", 1, WF_MOD_PREF_WARN, WF_MOD_FLAG_ADULT, 0, 0},
        {"gore", 1, WF_MOD_PREF_WARN, WF_MOD_FLAG_ADULT, 0, 0},
    };
    const size_t n = sizeof(spec) / sizeof(spec[0]);

    if (!out || !out_count) return WF_ERR_INVALID_ARG;
    *out = NULL;
    *out_count = 0;

    wf_mod_label_def *defs = calloc(n, sizeof(*defs));
    if (!defs) return WF_ERR_ALLOC;

    for (size_t i = 0; i < n; i++) {
        wf_mod_label_def *def = &defs[i];
        def->identifier = wf_str_dup(spec[i].id);
        if (!def->identifier) {
            wf_mod_label_defs_free(defs, i);
            return WF_ERR_ALLOC;
        }
        def->defined_by = NULL;
        def->configurable = spec[i].configurable;
        def->default_setting = spec[i].def_setting;
        def->flags = spec[i].flags;
        for (int t = 0; t < 3; t++) def->behaviors[t] = WF_MOD_NOOP_BEHAVIOR;
        if (spec[i].blur_all) {
            global_blur_all(def, spec[i].display_name_on_acct);
        } else {
            global_blur_media(def);
        }
    }

    *out = defs;
    *out_count = n;
    return WF_OK;
}

void wf_mod_label_defs_free(wf_mod_label_def *defs, size_t count) {
    if (!defs) return;
    for (size_t i = 0; i < count; i++) {
        wf_mod_label_def_free(&defs[i]);
    }
    free(defs);
}

wf_status wf_mod_labels_from_json(wf_mod_label **out, size_t *out_count,
                                  const char *json) {
    if (!out || !out_count || !json) return WF_ERR_INVALID_ARG;
    *out = NULL;
    *out_count = 0;

    cJSON *root = cJSON_Parse(json);
    if (!root) return WF_ERR_INVALID_ARG;
    wf_status st = wf_mod_labels_from_cjson(out, out_count, root);
    cJSON_Delete(root);
    return st;
}

wf_status wf_mod_labels_from_cjson(wf_mod_label **out, size_t *out_count,
                                   const cJSON *root) {
    if (!out || !out_count || !root) return WF_ERR_INVALID_ARG;
    *out = NULL;
    *out_count = 0;

    wf_status st = WF_OK;
    const cJSON *arr_json = root;
    const cJSON *labels_field =
        cJSON_GetObjectItemCaseSensitive(root, "labels");
    if (cJSON_IsArray(labels_field)) {
        arr_json = labels_field;
    }
    if (!cJSON_IsArray(arr_json)) {
        return WF_ERR_INVALID_ARG;
    }

    size_t cap = 0;
    wf_mod_label *arr = NULL;
    cJSON *l;
    cJSON_ArrayForEach(l, arr_json) {
        const char *src = json_str(cJSON_GetObjectItemCaseSensitive(l, "src"));
        const char *uri = json_str(cJSON_GetObjectItemCaseSensitive(l, "uri"));
        const char *val = json_str(cJSON_GetObjectItemCaseSensitive(l, "val"));
        const char *cts = json_str(cJSON_GetObjectItemCaseSensitive(l, "cts"));
        const char *cid = json_str(cJSON_GetObjectItemCaseSensitive(l, "cid"));
        const char *exp = json_str(cJSON_GetObjectItemCaseSensitive(l, "exp"));
        cJSON *neg_item = cJSON_GetObjectItemCaseSensitive(l, "neg");
        bool neg = cJSON_IsBool(neg_item) && cJSON_IsTrue(neg_item);
        cJSON *ver_item = cJSON_GetObjectItemCaseSensitive(l, "ver");
        int ver = cJSON_IsNumber(ver_item) ? ver_item->valueint : 0;
        if (!val) continue;
        if (*out_count >= cap) {
            size_t nc = (cap == 0) ? 4 : cap * 2;
            wf_mod_label *na = realloc(arr, nc * sizeof(wf_mod_label));
            if (!na) {
                st = WF_ERR_ALLOC;
                goto done;
            }
            arr = na;
            cap = nc;
        }
        wf_mod_label *lab = &arr[*out_count];
        memset(lab, 0, sizeof(*lab));
        lab->src = wf_str_dup(src);
        lab->uri = wf_str_dup(uri);
        lab->val = wf_str_dup(val);
        lab->cts = wf_str_dup(cts);
        lab->cid = wf_str_dup(cid);
        lab->exp = wf_str_dup(exp);
        lab->neg = neg;
        lab->has_cid = (cid != NULL);
        lab->ver = ver;
        if (!lab->val || (src && !lab->src) || (uri && !lab->uri) ||
            (cts && !lab->cts) || (cid && !lab->cid) || (exp && !lab->exp)) {
            st = WF_ERR_ALLOC;
            goto done;
        }
        (*out_count)++;
    }

done:
    if (st != WF_OK) {
        if (arr) {
            for (size_t i = 0; i < *out_count; i++) {
                free(arr[i].src);
                free(arr[i].uri);
                free(arr[i].val);
                free(arr[i].cts);
                free(arr[i].cid);
                free(arr[i].exp);
            }
            free(arr);
        }
        *out = NULL;
        *out_count = 0;
    } else {
        *out = arr;
    }
    return st;
}

void wf_mod_labels_free(wf_mod_label *labels, size_t count) {
    if (!labels) return;
    for (size_t i = 0; i < count; i++) {
        free(labels[i].src);
        free(labels[i].uri);
        free(labels[i].val);
        free(labels[i].cts);
        free(labels[i].cid);
        free(labels[i].exp);
    }
    free(labels);
}

/* ------------------------------------------------------------------ */
/* Building wf_mod_opts                                                 */
/* ------------------------------------------------------------------ */

/* Move `count` definitions from `batch` to the end of `out->label_defs`. Takes
 * the batch either way. */
static wf_status append_label_defs(wf_mod_opts *out, wf_mod_label_def *batch,
                                   size_t count) {
    if (count == 0) {
        free(batch);
        return WF_OK;
    }
    wf_mod_label_def *grown =
        realloc(out->label_defs,
                (out->label_def_count + count) * sizeof(wf_mod_label_def));
    if (!grown) {
        wf_mod_label_defs_free(batch, count);
        return WF_ERR_ALLOC;
    }
    memcpy(grown + out->label_def_count, batch,
           count * sizeof(wf_mod_label_def));
    out->label_defs = grown;
    out->label_def_count += count;
    free(batch);
    return WF_OK;
}

wf_status wf_mod_opts_add_global_defs(wf_mod_opts *out) {
    wf_mod_label_def *defs = NULL;
    size_t count = 0;
    wf_status st = wf_mod_global_label_defs(&defs, &count);
    return st == WF_OK ? append_label_defs(out, defs, count) : st;
}

wf_status wf_mod_opts_add_labeler_record(wf_mod_opts *out, const char *did,
                                         const char *record, size_t len) {
    cJSON *root = cJSON_ParseWithLength(record, len);
    if (!root) return WF_OK;
    const cJSON *value = cJSON_GetObjectItemCaseSensitive(root, "value");
    char *json = cJSON_PrintUnformatted(value ? value : root);
    cJSON_Delete(root);
    if (!json) return WF_ERR_ALLOC;

    wf_mod_label_def *defs = NULL;
    size_t count = 0;
    wf_status st = wf_mod_label_defs_from_labeler(did, json, &defs, &count);
    free(json);
    if (st == WF_ERR_ALLOC) return st;
    return st == WF_OK ? append_label_defs(out, defs, count) : WF_OK;
}

wf_status wf_mod_opts_from_json(wf_mod_opts *out, const char *user_did,
                                const char *preferences_json,
                                const wf_mod_labeler_record *records,
                                size_t record_count) {
    if (!out) return WF_ERR_INVALID_ARG;
    memset(out, 0, sizeof(*out));
    if (!preferences_json || (!records && record_count))
        return WF_ERR_INVALID_ARG;

    out->user_did = user_did;
    wf_status st = wf_mod_prefs_from_json(&out->prefs, preferences_json);
    if (st == WF_OK) st = wf_mod_opts_add_global_defs(out);

    for (size_t i = 0; st == WF_OK && i < out->prefs.labeler_count; i++) {
        const char *did = out->prefs.labelers[i].did;
        for (size_t j = 0; j < record_count; j++) {
            if (!records[j].json || !str_eq(records[j].did, did)) continue;
            st = wf_mod_opts_add_labeler_record(out, did, records[j].json,
                                                strlen(records[j].json));
            break;
        }
    }

    if (st != WF_OK) wf_mod_opts_free(out);
    return st;
}

void wf_mod_opts_free(wf_mod_opts *opts) {
    if (!opts) return;
    wf_mod_label_defs_free(opts->label_defs, opts->label_def_count);
    wf_mod_prefs_free(&opts->prefs);
    memset(opts, 0, sizeof(*opts));
}
