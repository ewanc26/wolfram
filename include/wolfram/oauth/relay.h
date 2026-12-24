#ifndef WOLFRAM_OAUTH_RELAY_H
#define WOLFRAM_OAUTH_RELAY_H

/*
 * How the callback of a console sign-in (signin.h) gets back to the console:
 * the `takeCallback` poll of the croft.click relay, the match code shown while
 * waiting, and the `<code>.<check>` string a person can type instead. The
 * contract is docs/oauth.md in ewanc26/murmur; its client side is summarised in
 * docs/oauth.md here. Showing things to the person and storing what comes back
 * stay with the client.
 *
 * The relay has not been deployed, and nothing here has been run against it or
 * on a console.
 *
 * `state`, `code` and the replies are secrets of a sign-in in progress. Nothing
 * here logs them.
 */

#include <stddef.h>
#include <stdint.h>

#include "wolfram/oauth/callback.h"
#include "wolfram/xrpc.h"

#ifdef __cplusplus
extern "C" {
#endif

#define WF_OAUTH_RELAY_SERVICE "https://croft.click"
#define WF_OAUTH_RELAY_TAKE_NSID "click.croft.oauth.takeCallback"

/* "XXXX-XXXX" and its NUL. */
#define WF_OAUTH_MATCH_CODE_SIZE 10

/* Field capacities, including the terminating NUL. */
#define WF_OAUTH_RELAY_STATE_MAX 129
#define WF_OAUTH_RELAY_CODE_MAX 513
#define WF_OAUTH_RELAY_ISSUER_MAX 256
#define WF_OAUTH_RELAY_ERROR_MAX 65
#define WF_OAUTH_RELAY_DESCRIPTION_MAX 513
/* What a person typed, spaces included. */
#define WF_OAUTH_TYPED_CODE_MAX 1024

/* Poll every 3 s, doubling after a 429 up to 30 s, for at most 5 minutes. */
#define WF_OAUTH_RELAY_POLL_INTERVAL_MS 3000u
#define WF_OAUTH_RELAY_POLL_MAX_INTERVAL_MS 30000u
#define WF_OAUTH_RELAY_WAIT_MAX_MS 300000u
/* How often wf_oauth_relay_wait looks for a cancel or a typed code. */
#define WF_OAUTH_RELAY_TICK_MS 100u

/** The match code for `state`, to show while waiting. */
wf_status wf_oauth_match_code(const char *state,
                              char out[WF_OAUTH_MATCH_CODE_SIZE]);

/**
 * Check a typed `<code>.<check>` against this request's `state` and `issuer`,
 * and copy the code out. Spaces are ignored. WF_ERR_PARSE, with `code` empty,
 * when the string is malformed, does not fit or the check does not agree.
 */
wf_status wf_oauth_typed_code_check(const char *typed, const char *state,
                                    const char *issuer, char *code,
                                    size_t code_size);

typedef enum wf_oauth_relay_state {
    WF_OAUTH_RELAY_PENDING = 0, /* nothing yet: poll again */
    WF_OAUTH_RELAY_CONSUMED,    /* already read, so an earlier reply was lost */
    WF_OAUTH_RELAY_COMPLETE,    /* `issuer`, and `code` or `error` */
    WF_OAUTH_RELAY_RATE_LIMITED, /* HTTP 429: wait longer */
} wf_oauth_relay_state;

typedef struct wf_oauth_relay_answer {
    wf_oauth_relay_state state;
    char code[WF_OAUTH_RELAY_CODE_MAX];
    char issuer[WF_OAUTH_RELAY_ISSUER_MAX];
    char error[WF_OAUTH_RELAY_ERROR_MAX];
    /* Text from outside: do not show it as it arrives. Empty if too long. */
    char error_description[WF_OAUTH_RELAY_DESCRIPTION_MAX];
} wf_oauth_relay_answer;

/** Zero an answer, which holds an authorization code. Not optimised away. */
void wf_oauth_relay_answer_wipe(wf_oauth_relay_answer *answer);

/**
 * Point `out` at the answer's fields, for wf_oauth_signin_complete. `state` is
 * the request's own. `out` borrows from both arguments.
 */
void wf_oauth_relay_answer_params(const wf_oauth_relay_answer *answer,
                                  const char *state,
                                  wf_oauth_callback_params *out);

/** Write the takeCallback body `{"state":...}`. */
wf_status wf_oauth_relay_build_take(const char *state, char *out, size_t cap);

/** Parse a takeCallback reply. `out` is zeroed on any error. */
wf_status wf_oauth_relay_parse_take(const char *body, size_t len,
                                    wf_oauth_relay_answer *out);

/**
 * One takeCallback to the relay at `client`'s base URL. A complete reply is
 * handed out once only, and its `issuer` has not been compared with anything:
 * wf_oauth_signin_complete does that. WF_OK for a reply that was read and for a
 * 429; anything else is passing as far as a sign-in is concerned.
 *
 * Give it its own client, with no bearer token and no proxy, https only
 * (wf_xrpc_client_set_https_only) and a short total timeout, because a cancel
 * waits for the call in hand.
 */
wf_status wf_oauth_relay_take(wf_xrpc_client *client, const char *state,
                              wf_oauth_relay_answer *out);

typedef struct wf_oauth_relay_request {
    const char *state;  /* wf_oauth_signin.state */
    const char *issuer; /* wf_oauth_signin.issuer */
    /* wf_oauth_signin.url_expires_in; <= 0 when not known. */
    int64_t url_expires_in;
} wf_oauth_relay_request;

typedef enum wf_oauth_relay_event {
    /* The relay's one reply was lost. Ask for the typed code. */
    WF_OAUTH_RELAY_EVENT_CONSUMED = 0,
    /* A typed code did not check. Ask for it again. */
    WF_OAUTH_RELAY_EVENT_TYPED_REJECTED,
    /* The relay answered 429; polling slows down. */
    WF_OAUTH_RELAY_EVENT_RATE_LIMITED,
    /* A poll failed: no connection, an HTTP error, a reply that cannot be read
     * or no memory for it. Polling goes on. */
    WF_OAUTH_RELAY_EVENT_UNREACHABLE,
} wf_oauth_relay_event;

/* RATE_LIMITED and UNREACHABLE are reported when polls start failing that way,
 * not on every poll: again only after a poll of the other kind, or one that was
 * read. Recovery is not reported, so offer the typed code rather than saying
 * the relay is gone. Neither ends the wait. */

/* Hooks are called on the thread that calls wf_oauth_relay_wait. `now_ms` and
 * `sleep_ms` are required; the rest may be NULL. */
typedef struct wf_oauth_relay_hooks {
    /* Milliseconds from any origin, never stepping back; it may wrap. */
    uint32_t (*now_ms)(void *userdata);
    void (*sleep_ms)(unsigned ms, void *userdata);
    /* Return nonzero to stop. */
    int (*cancel)(void *userdata);
    /* Return nonzero, once, for each string the person has typed, with it in
     * `out`. */
    int (*take_typed)(char *out, size_t cap, void *userdata);
    void (*on_event)(wf_oauth_relay_event event, void *userdata);
    void *userdata;
} wf_oauth_relay_hooks;

/**
 * Wait for the relay or the person to produce the callback. It blocks. `client`
 * is as for wf_oauth_relay_take, or NULL to accept a typed code only. A failing
 * relay does not end the wait: the typed code still works until time is up.
 *
 *   WF_OK           `out` is COMPLETE, with `code`, or `error` if refused
 *   WF_ERR_PARSE    the reply named another issuer; stop the sign-in
 *   WF_ERR_STATE    cancelled
 *   WF_ERR_TIMEOUT  the request or the relay window ran out
 *
 * `out` is zeroed unless this returns WF_OK. Pass it through
 * wf_oauth_relay_answer_params to wf_oauth_signin_complete, then wipe it.
 */
wf_status wf_oauth_relay_wait(wf_xrpc_client *client,
                              const wf_oauth_relay_request *request,
                              const wf_oauth_relay_hooks *hooks,
                              wf_oauth_relay_answer *out);

#ifdef __cplusplus
}
#endif

#endif /* WOLFRAM_OAUTH_RELAY_H */
