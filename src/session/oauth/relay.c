/*
 * relay.c -- the console side of the OAuth callback relay and the typed code
 * (see wolfram/oauth/relay.h).
 *
 * Deliberately never logs: a state, a code or a reply is all a sign-in has.
 */

#include "wolfram/oauth/relay.h"
#include "wolfram/sha384.h"

#include <cJSON.h>

#include <stdlib.h>
#include <string.h>

static void relay_wipe(void *p, size_t n) {
    volatile unsigned char *b = (volatile unsigned char *)p;
    while (n--) *b++ = 0;
}

/* The first four bytes of SHA-384 over the parts joined by newlines, as eight
 * hex digits from `digits`. */
static void relay_short_hash(const char *const *parts, size_t count,
                             const char *digits, char out[9]) {
    wf_sha384 ctx;
    unsigned char digest[WF_SHA384_DIGEST_LEN];
    size_t i;
    wf_sha384_init(&ctx);
    for (i = 0; i < count; i++) {
        if (i) wf_sha384_update(&ctx, "\n", 1);
        wf_sha384_update(&ctx, parts[i], strlen(parts[i]));
    }
    wf_sha384_final(&ctx, digest);
    for (i = 0; i < 4; i++) {
        out[i * 2] = digits[digest[i] >> 4];
        out[i * 2 + 1] = digits[digest[i] & 15];
    }
    out[8] = '\0';
}

wf_status wf_oauth_match_code(const char *state,
                              char out[WF_OAUTH_MATCH_CODE_SIZE]) {
    const char *parts[2];
    char hex[9];
    if (!out) return WF_ERR_INVALID_ARG;
    out[0] = '\0';
    if (!state || !state[0]) return WF_ERR_INVALID_ARG;
    parts[0] = "console-match";
    parts[1] = state;
    relay_short_hash(parts, 2, "0123456789ABCDEF", hex);
    memcpy(out, hex, 4);
    out[4] = '-';
    memcpy(out + 5, hex + 4, 5);
    return WF_OK;
}

wf_status wf_oauth_typed_code_check(const char *typed, const char *state,
                                    const char *issuer, char *code,
                                    size_t code_size) {
    char clean[WF_OAUTH_TYPED_CODE_MAX];
    char expected[9];
    const char *parts[4];
    char *dot;
    size_t n = 0;
    unsigned diff = 0;
    wf_status status = WF_ERR_PARSE;
    if (!code || !code_size) return WF_ERR_INVALID_ARG;
    code[0] = '\0';
    if (!typed || !state || !state[0] || !issuer || !issuer[0])
        return WF_ERR_INVALID_ARG;
    for (; *typed; typed++) {
        if (*typed == ' ') continue;
        if (n + 1 >= sizeof(clean)) goto done;
        clean[n++] = *typed;
    }
    clean[n] = '\0';
    dot = strrchr(clean, '.');
    if (!dot || dot == clean || strlen(dot + 1) != 8) goto done;
    *dot = '\0';
    n = (size_t)(dot - clean);
    if (n >= code_size || n >= WF_OAUTH_RELAY_CODE_MAX) goto done;
    parts[0] = "console-manual";
    parts[1] = clean;
    parts[2] = state;
    parts[3] = issuer;
    relay_short_hash(parts, 4, "0123456789abcdef", expected);
    for (size_t i = 0; i < 8; i++) {
        unsigned char c = (unsigned char)dot[1 + i];
        if (c >= 'A' && c <= 'F') c = (unsigned char)(c - 'A' + 'a');
        diff |= c ^ (unsigned char)expected[i];
    }
    if (!diff) {
        memcpy(code, clean, n + 1);
        status = WF_OK;
    }
done:
    relay_wipe(clean, sizeof(clean));
    return status;
}

void wf_oauth_relay_answer_wipe(wf_oauth_relay_answer *answer) {
    if (answer) relay_wipe(answer, sizeof(*answer));
}

void wf_oauth_relay_answer_params(const wf_oauth_relay_answer *answer,
                                  const char *state,
                                  wf_oauth_callback_params *out) {
    if (!out) return;
    memset(out, 0, sizeof(*out));
    if (!answer) return;
    out->state = state;
    out->issuer = answer->issuer[0] ? answer->issuer : NULL;
    out->code = answer->code[0] ? answer->code : NULL;
    out->error = answer->error[0] ? answer->error : NULL;
    out->error_description =
        answer->error_description[0] ? answer->error_description : NULL;
}

wf_status wf_oauth_relay_build_take(const char *state, char *out, size_t cap) {
    cJSON *body;
    char *text;
    size_t n;
    wf_status status = WF_ERR_INVALID_ARG;
    if (!out || !cap) return WF_ERR_INVALID_ARG;
    out[0] = '\0';
    if (!state || !state[0] || strlen(state) >= WF_OAUTH_RELAY_STATE_MAX)
        return WF_ERR_INVALID_ARG;
    body = cJSON_CreateObject();
    if (!body || !cJSON_AddStringToObject(body, "state", state)) {
        cJSON_Delete(body);
        return WF_ERR_ALLOC;
    }
    text = cJSON_PrintUnformatted(body);
    relay_wipe(body->child->valuestring, strlen(body->child->valuestring));
    cJSON_Delete(body);
    if (!text) return WF_ERR_ALLOC;
    n = strlen(text);
    if (n < cap) {
        memcpy(out, text, n + 1);
        status = WF_OK;
    }
    relay_wipe(text, n);
    free(text);
    return status;
}

/* A member of `root`, with a JSON null read as absent. */
static const cJSON *relay_field(const cJSON *root, const char *key) {
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(root, key);
    return cJSON_IsNull(item) ? NULL : item;
}

/* Copy a required non-empty string that fits; 0 otherwise. */
static int relay_take_string(const cJSON *item, char *out, size_t cap) {
    size_t n;
    if (!cJSON_IsString(item) || !item->valuestring || !item->valuestring[0])
        return 0;
    n = strlen(item->valuestring);
    if (n >= cap) return 0;
    memcpy(out, item->valuestring, n + 1);
    return 1;
}

wf_status wf_oauth_relay_parse_take(const char *body, size_t len,
                                    wf_oauth_relay_answer *out) {
    cJSON *root, *item;
    const cJSON *state, *code, *error, *description;
    wf_status status = WF_ERR_PARSE;
    if (!out) return WF_ERR_INVALID_ARG;
    wf_oauth_relay_answer_wipe(out);
    if (!body) return WF_ERR_INVALID_ARG;
    root = cJSON_ParseWithLength(body, len);
    state = cJSON_IsObject(root)
                ? cJSON_GetObjectItemCaseSensitive(root, "status")
                : NULL;
    if (!cJSON_IsString(state) || !state->valuestring) goto done;
    if (strcmp(state->valuestring, "pending") == 0) {
        out->state = WF_OAUTH_RELAY_PENDING;
        status = WF_OK;
    } else if (strcmp(state->valuestring, "consumed") == 0) {
        out->state = WF_OAUTH_RELAY_CONSUMED;
        status = WF_OK;
    } else if (strcmp(state->valuestring, "complete") == 0) {
        code = relay_field(root, "code");
        error = relay_field(root, "error");
        description = relay_field(root, "error_description");
        /* Exactly one of code and error, as a callback has. */
        if (!relay_take_string(cJSON_GetObjectItemCaseSensitive(root, "iss"),
                               out->issuer, sizeof(out->issuer)) ||
            !code == !error ||
            (code && !relay_take_string(code, out->code, sizeof(out->code))) ||
            (error &&
             !relay_take_string(error, out->error, sizeof(out->error))))
            goto done;
        /* The entry is already gone, so a description never fails a reply. */
        if (error)
            relay_take_string(description, out->error_description,
                              sizeof(out->error_description));
        out->state = WF_OAUTH_RELAY_COMPLETE;
        status = WF_OK;
    }
done:
    cJSON_ArrayForEach(item, root) {
        if (cJSON_IsString(item) && item->valuestring)
            relay_wipe(item->valuestring, strlen(item->valuestring));
    }
    cJSON_Delete(root);
    if (status != WF_OK) wf_oauth_relay_answer_wipe(out);
    return status;
}

wf_status wf_oauth_relay_take(wf_xrpc_client *client, const char *state,
                              wf_oauth_relay_answer *out) {
    char body[WF_OAUTH_RELAY_STATE_MAX * 6 + 16];
    wf_response response;
    wf_status status;
    if (!out) return WF_ERR_INVALID_ARG;
    wf_oauth_relay_answer_wipe(out);
    if (!client) return WF_ERR_INVALID_ARG;
    status = wf_oauth_relay_build_take(state, body, sizeof(body));
    if (status != WF_OK) return status;
    memset(&response, 0, sizeof(response));
    status =
        wf_xrpc_procedure(client, WF_OAUTH_RELAY_TAKE_NSID, body, &response);
    if (response.status == 429) {
        out->state = WF_OAUTH_RELAY_RATE_LIMITED;
        status = WF_OK;
    } else if (status == WF_OK) {
        status = wf_oauth_relay_parse_take(response.body ? response.body : "",
                                           response.body_len, out);
    }
    if (response.body) relay_wipe(response.body, response.body_len);
    wf_response_free(&response);
    relay_wipe(body, sizeof(body));
    return status;
}

static int relay_cancelled(const wf_oauth_relay_hooks *hooks) {
    return hooks->cancel && hooks->cancel(hooks->userdata);
}

static void relay_event(const wf_oauth_relay_hooks *hooks,
                        wf_oauth_relay_event event) {
    if (hooks->on_event) hooks->on_event(event, hooks->userdata);
}

wf_status wf_oauth_relay_wait(wf_xrpc_client *client,
                              const wf_oauth_relay_request *request,
                              const wf_oauth_relay_hooks *hooks,
                              wf_oauth_relay_answer *out) {
    uint32_t window = WF_OAUTH_RELAY_WAIT_MAX_MS;
    uint32_t interval = WF_OAUTH_RELAY_POLL_INTERVAL_MS;
    uint32_t start, last_poll, now;
    int polling = client != NULL;
    /* The failure events reported since a poll was last read, one bit each. */
    unsigned told = 0;
    wf_status status;
    if (!out) return WF_ERR_INVALID_ARG;
    wf_oauth_relay_answer_wipe(out);
    if (!request || !request->state || !request->state[0] ||
        strlen(request->state) >= WF_OAUTH_RELAY_STATE_MAX ||
        !request->issuer || !request->issuer[0] ||
        strlen(request->issuer) >= WF_OAUTH_RELAY_ISSUER_MAX || !hooks ||
        !hooks->now_ms || !hooks->sleep_ms)
        return WF_ERR_INVALID_ARG;
    if (request->url_expires_in > 0 &&
        request->url_expires_in < WF_OAUTH_RELAY_WAIT_MAX_MS / 1000)
        window = (uint32_t)request->url_expires_in * 1000u;
    start = last_poll = hooks->now_ms(hooks->userdata);

    for (;;) {
        if (relay_cancelled(hooks)) return WF_ERR_STATE;

        if (hooks->take_typed) {
            char typed[WF_OAUTH_TYPED_CODE_MAX];
            typed[0] = '\0';
            if (hooks->take_typed(typed, sizeof(typed), hooks->userdata)) {
                typed[sizeof(typed) - 1] = '\0';
                status = wf_oauth_typed_code_check(typed, request->state,
                                                   request->issuer, out->code,
                                                   sizeof(out->code));
                relay_wipe(typed, sizeof(typed));
                if (status == WF_OK) {
                    memcpy(out->issuer, request->issuer,
                           strlen(request->issuer) + 1);
                    out->state = WF_OAUTH_RELAY_COMPLETE;
                    return WF_OK;
                }
                relay_event(hooks, WF_OAUTH_RELAY_EVENT_TYPED_REJECTED);
            }
        }

        /* Unsigned differences stay right when the clock wraps. */
        now = hooks->now_ms(hooks->userdata);
        if (now - start >= window) return WF_ERR_TIMEOUT;

        if (polling && now - last_poll >= interval) {
            status = wf_oauth_relay_take(client, request->state, out);
            last_poll = hooks->now_ms(hooks->userdata);
            /* A cancel made while the call was out still counts. */
            if (relay_cancelled(hooks)) {
                wf_oauth_relay_answer_wipe(out);
                return WF_ERR_STATE;
            }
            if (status == WF_OK && out->state == WF_OAUTH_RELAY_COMPLETE) {
                if (strcmp(out->issuer, request->issuer) != 0) {
                    wf_oauth_relay_answer_wipe(out);
                    return WF_ERR_PARSE;
                }
                return WF_OK;
            }
            if (status == WF_OK && out->state == WF_OAUTH_RELAY_CONSUMED) {
                polling = 0;
                relay_event(hooks, WF_OAUTH_RELAY_EVENT_CONSUMED);
            }
            {
                int trouble = -1;
                if (status != WF_OK) {
                    trouble = WF_OAUTH_RELAY_EVENT_UNREACHABLE;
                } else if (out->state == WF_OAUTH_RELAY_RATE_LIMITED) {
                    trouble = WF_OAUTH_RELAY_EVENT_RATE_LIMITED;
                    interval *= 2u;
                    if (interval > WF_OAUTH_RELAY_POLL_MAX_INTERVAL_MS)
                        interval = WF_OAUTH_RELAY_POLL_MAX_INTERVAL_MS;
                }
                if (trouble < 0) {
                    told = 0;
                } else if (!(told & (1u << trouble))) {
                    told |= 1u << trouble;
                    relay_event(hooks, (wf_oauth_relay_event)trouble);
                }
            }
            wf_oauth_relay_answer_wipe(out);
        }

        hooks->sleep_ms(WF_OAUTH_RELAY_TICK_MS, hooks->userdata);
    }
}
