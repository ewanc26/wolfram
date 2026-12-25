/**
 * identity.h — DID and handle resolution.
 *
 * Support for did:plc and did:web resolution, plus handle → DID
 * resolution via DNS TXT (_atproto.*) and the well-known HTTP fallback.
 * The implementation also provides DID-document caching, validation, and
 * identity-management XRPC helpers; see src/identity.c.
 */

#ifndef WOLFRAM_IDENTITY_H
#define WOLFRAM_IDENTITY_H

#include "wolfram/xrpc.h"

#include <stddef.h>
#include <time.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum wf_did_method {
    WF_DID_METHOD_UNKNOWN = 0,
    WF_DID_METHOD_PLC,
    WF_DID_METHOD_WEB,
} wf_did_method;

/** A resolved DID document, trimmed to the fields wolfram cares about. */
typedef struct wf_did_document {
    char *did;              /* e.g. "did:plc:ofrbh253gwicbkc5nktqepol" */
    char *pds_endpoint;     /* service endpoint for AtprotoPersonalDataServer */
    char *feedgen_endpoint; /* service endpoint for BskyFeedGenerator */
    char *signing_key;      /* normalized did:key signing key, if present */
    char *notif_endpoint;   /* BskyNotificationService endpoint, if present */
    wf_did_method method;
} wf_did_document;

/** One character-string from a DNS TXT response. */
typedef struct wf_dns_txt_chunk {
    const unsigned char *data;
    size_t length;
    /** Non-zero when this chunk begins a new TXT resource record. */
    int record_start;
} wf_dns_txt_chunk;

/** Identify which DID method a DID string uses, without resolving it. */
wf_did_method wf_did_method_of(const char *did);

/**
 * Configure the process-wide DID document cache that wf_did_resolve (and
 * every function built on it) consults, matching the reference's
 * stale-while-revalidate behaviour (packages/identity/src/did/memory-cache.ts,
 * base-resolver.ts): a document younger than `stale_ttl_seconds` is served
 * straight from cache with no network call; between `stale_ttl_seconds` and
 * `max_ttl_seconds` a refresh is attempted, but the stale copy is still
 * served if that refresh fails (a transient PLC-directory or did:web outage
 * does not have to fail every dependent request); past `max_ttl_seconds` a
 * fetch failure is propagated as a genuine error.
 *
 * Optional: unconfigured, the defaults match the reference (1h / 1d). Pass
 * 0 for either bound to disable that tier (0 stale_ttl_seconds always
 * attempts a refresh; 0 max_ttl_seconds disables caching entirely). Safe to
 * call at any time, including concurrently with resolution in progress.
 */
void wf_did_cache_configure(time_t stale_ttl_seconds, time_t max_ttl_seconds);

/**
 * Drop every entry from the DID document cache. Mainly for tests that need
 * a clean slate between runs sharing the same process.
 */
void wf_did_cache_clear(void);

/**
 * Set the base URL that did:plc documents are fetched from. NULL restores the
 * default, https://plc.directory. Use this for a PLC other than the public
 * directory (a self-hosted or sandbox PLC). The setting is process-wide and
 * applies to every later resolution. A trailing slash is ignored. Only
 * http:// and https:// URLs are accepted.
 */
wf_status wf_did_set_plc_directory(const char *base_url);

/**
 * The current did:plc base URL, without a trailing slash. On WF_OK, `*out` is
 * a heap copy the caller frees with free(); it is safe to read while another
 * thread changes the setting.
 */
wf_status wf_did_plc_directory(char **out);

/**
 * Resolve a DID (did:plc or did:web) to its document.
 *
 * `client` is used purely as an HTTP transport (its base URL is
 * ignored; PLC directory / did:web host are derived from `did`).
 *
 * On WF_OK, `out` is populated and must be released with
 * wf_did_document_free.
 */
wf_status wf_did_resolve(wf_xrpc_client *client, const char *did,
                         wf_did_document *out);

/**
 * Resolve a DID the same way as wf_did_resolve (same cache, same did:plc /
 * did:web dispatch), but return the full, untrimmed DID document as raw
 * JSON instead of the fields wf_did_document keeps. Use this when a caller
 * needs alsoKnownAs, the full verificationMethod/service arrays, or any
 * other field wf_did_document does not carry.
 *
 * `client` is used purely as an HTTP transport; see wf_did_resolve.
 *
 * On WF_OK, *out_json is heap-allocated and owned by the caller; free with
 * plain free().
 */
wf_status wf_did_resolve_raw(wf_xrpc_client *client, const char *did,
                             char **out_json);

/**
 * wf_did_resolve_raw that also reports why the server refused. When the call
 * returns WF_ERR_HTTP, *out_http_status is the response status, so a caller
 * can tell a did:plc tombstone (410) or an unknown DID (404) from a server
 * fault (5xx). Otherwise it is 0. `out_http_status` may be NULL.
 *
 * A document still within the cache's maximum age is served when a refresh
 * fails, and the call then returns WF_OK.
 */
wf_status wf_did_resolve_raw_status(wf_xrpc_client *client, const char *did,
                                    char **out_json, long *out_http_status);

/**
 * Resolve a known atproto service by its canonical ID and expected type.
 * Unknown service types return WF_ERR_NOT_FOUND; use the by-ID API below for
 * extensions.
 */
wf_status wf_did_resolve_service(wf_xrpc_client *client, const char *did,
                                 const char *service_type, char **out_endpoint);

/* Resolve a service by canonical fragment (for example "#atproto_pds").
 * `service_type` optionally enforces an exact type. Relative and absolute IDs
 * in the DID document are accepted. Only valid HTTP(S) endpoints are returned.
 */
wf_status wf_did_resolve_service_by_id(wf_xrpc_client *client, const char *did,
                                       const char *service_id,
                                       const char *service_type,
                                       char **out_endpoint);

/* Resolve a verification method by its canonical fragment (for example
 * "#atproto" or "#atproto_label") and return its key normalized to
 * `did:key:z...` form. Relative (`#fragment`) and absolute (`did#fragment`)
 * ids in the DID document are accepted; the method must carry both a `type`
 * and a `publicKeyMultibase`. Unknown methods and unsupported key material
 * return WF_ERR_NOT_FOUND (matching the reference getVerificationMaterial
 * semantics). On WF_OK, `*out_didkey` is heap-allocated and owned by the
 * caller (free()). */
wf_status wf_did_resolve_verification_key(wf_xrpc_client *client,
                                          const char *did, const char *key_id,
                                          char **out_didkey);

/**
 * Parse a DID document from its JSON representation.
 *
 * Useful for a DID document embedded in another response (for example the
 * `didDoc` field returned by com.atproto.server.createSession /
 * refreshSession), where no network fetch is needed. The same field subset as
 * wf_did_resolve is extracted (pds_endpoint, feedgen_endpoint, signing_key,
 * notif_endpoint) and `method` is inferred from the document's `id`.
 *
 * On WF_OK, `out` is populated and must be released with wf_did_document_free.
 */
wf_status wf_did_document_parse(const char *json, size_t json_len,
                                wf_did_document *out);

/** Release the owned strings inside a wf_did_document. */
void wf_did_document_free(wf_did_document *doc);

/**
 * Parse DNS TXT chunks according to the AT Protocol handle format.
 *
 * Chunks belonging to one resource record are concatenated. Exactly one
 * complete record must begin with `did=` and its value must begin with `did:`;
 * unrelated TXT records are ignored. On WF_OK, `*out_did` is heap allocated
 * and must be released with free(). This entry point is also useful to DNS
 * adapters that do not use wolfram's built-in resolver.
 */
wf_status wf_handle_parse_dns_txt(const wf_dns_txt_chunk *chunks,
                                  size_t chunk_count, char **out_did);

/**
 * Resolve a handle (e.g. "ewancroft.uk") to a DID string.
 *
 * Tries DNS TXT `_atproto.<handle>` first, then falls back to
 * `https://<handle>/.well-known/atproto-did`.
 *
 * `*out_did` is heap-allocated on success; caller must free() it.
 *
 * Returns WF_ERR_INVALID_ARG, and looks nothing up, if `handle` is not one
 * wf_syntax_handle_is_valid accepts (after IDNA conversion, where built in).
 *
 * This and DID document lookups carry no access token, proxy or labeler
 * headers. An HTTPS lookup stays on HTTPS and follows at most 3 redirects.
 */
wf_status wf_handle_resolve(wf_xrpc_client *client, const char *handle,
                            char **out_did);

/**
 * Answer the DNS TXT lookup that wf_handle_resolve makes first, in place of the
 * built-in resolver. `qname` is `_atproto.<handle>`. On WF_OK the callee sets
 * `*out_did` to a heap-allocated DID, as wf_handle_resolve does. Any other
 * status means the DNS answer is unavailable, and the .well-known lookup
 * decides as usual. The .well-known lookup still runs alongside it, so a test
 * must mock that path too: it is made on the client passed to
 * wf_handle_resolve, so wf_xrpc_set_handler on that client answers it, and
 * nothing then reaches the network. When neither finds a DID, the DNS status is
 * returned, unless it is WF_ERR_NOT_FOUND, when the .well-known one is.
 *
 * Pass NULL to restore the built-in resolver. The setting is process-wide: set
 * it before any resolution starts, and make the callee safe to call from the
 * resolver's worker thread. Lets an embedding application or a test supply the
 * answer without network access.
 */
typedef wf_status (*wf_dns_txt_resolver_fn)(void *userdata, const char *qname,
                                            char **out_did);

/** Install (or, with NULL, remove) the DNS TXT resolver used by
 * wf_handle_resolve. */
void wf_handle_set_dns_txt_resolver(wf_dns_txt_resolver_fn fn, void *userdata);

/**
 * Account / identity-management operations for the com.atproto.identity
 * lexicon. These are thin XRPC wrappers over the directory/identity
 * endpoints that complement the resolution helpers above. The PLC write
 * helpers (build/sign/submit of a `plc_operation`) live in plc.h; the
 * request/submit helpers here delegate to those where appropriate.
 *
 * Every heap-allocated output has a matching `_free` function documented
 * next to it. The free functions are safe to call with NULL.
 */

/** Output of com.atproto.identity.getRecommendedDidCredentials. */
typedef struct wf_identity_recommended_did_credentials {
    char **rotation_keys; /* NULL if none; array of did:key strings */
    size_t rotation_keys_count;
    char **also_known_as; /* NULL if none; array of "at://..." strings */
    size_t also_known_as_count;
    char *verification_methods; /* raw JSON object string, or NULL */
    char *services;             /* raw JSON object string, or NULL */
} wf_identity_recommended_did_credentials;

/**
 * Fetch recommended DID credentials for the authenticated account.
 * Calls GET com.atproto.identity.getRecommendedDidCredentials.
 *
 * On WF_OK, `out` is populated and must be released with
 * wf_identity_recommended_did_credentials_free.
 */
wf_status wf_identity_get_recommended_did_credentials(
    wf_xrpc_client *client, wf_identity_recommended_did_credentials *out);

/** Free a wf_identity_recommended_did_credentials. Safe to call with NULL. */
void wf_identity_recommended_did_credentials_free(
    wf_identity_recommended_did_credentials *creds);

/**
 * Request a PLC operation signature token for `did`.
 * Delegates to wf_plc_request_signature (com.atproto.identity.
 * requestPlcOperationSignature). The `did` receives an email with a code
 * used as the `token` field of wf_identity_sign_plc_operation.
 */
wf_status wf_identity_request_plc_operation_signature(wf_xrpc_client *client,
                                                      const char *did);

/** Input for com.atproto.identity.signPlcOperation (server-side token signing).
 */
typedef struct wf_identity_sign_plc_operation_input {
    /**
     * Token received via wf_identity_request_plc_operation_signature. NULL or
     * empty omits the field.
     */
    const char *token;
    /** Rotation keys (array of did:key strings). NULL/0 -> omitted. */
    const char *const *rotation_keys;
    size_t rotation_keys_count;
    /** alsoKnownAs entries (array of "at://..." strings). NULL/0 -> omitted. */
    const char *const *also_known_as;
    size_t also_known_as_count;
    /**
     * verificationMethods map as a JSON object string, e.g.
     * "{\"atproto\":\"did:key:...\"}". NULL -> omitted.
     */
    const char *verification_methods_json;
    /**
     * services map as a JSON object string, e.g.
     * "{\"atproto_pds\":\"https://...\"}". NULL -> omitted.
     */
    const char *services_json;
} wf_identity_sign_plc_operation_input;

/** Output of com.atproto.identity.signPlcOperation. */
typedef struct wf_identity_sign_plc_operation_result {
    char *operation; /* the signed plc_operation JSON string */
} wf_identity_sign_plc_operation_result;

/**
 * Sign a PLC operation server-side using a token from
 * wf_identity_request_plc_operation_signature.
 * Calls POST com.atproto.identity.signPlcOperation.
 *
 * On WF_OK, `out` is populated and must be released with
 * wf_identity_sign_plc_operation_result_free.
 */
wf_status wf_identity_sign_plc_operation(
    wf_xrpc_client *client, const wf_identity_sign_plc_operation_input *input,
    wf_identity_sign_plc_operation_result *out);

/** Free a wf_identity_sign_plc_operation_result. Safe to call with NULL. */
void wf_identity_sign_plc_operation_result_free(
    wf_identity_sign_plc_operation_result *result);

/**
 * Submit a signed PLC operation to com.atproto.identity.submitPlcOperation.
 * `signed_op_json` must be the full signed operation JSON (e.g. from
 * wf_identity_sign_plc_operation or the plc module). Delegates to
 * wf_plc_submit_operation.
 */
wf_status wf_identity_submit_plc_operation(wf_xrpc_client *client,
                                           const char *signed_op_json);

/**
 * Update the authenticated account's handle.
 * Delegates to wf_plc_update_handle (com.atproto.identity.updateHandle).
 */
wf_status wf_identity_update_handle(wf_xrpc_client *client, const char *handle);

/** Input for com.atproto.identity.checkHandle. */
typedef struct wf_identity_check_handle_input {
    const char *handle; /* required */
    const char *did;    /* optional; the DID the handle is expected to map to */
} wf_identity_check_handle_input;

/** Output of com.atproto.identity.checkHandle. */
typedef struct wf_identity_check_handle_result {
    int valid; /* 1 if the handle is available/valid, 0 otherwise; -1 if absent
                */
} wf_identity_check_handle_result;

/**
 * Check whether a handle is available / correctly configured.
 * Calls GET com.atproto.identity.checkHandle?handle=...[&did=...].
 *
 * On WF_OK, `out` is populated (out->valid reflects the `valid` response).
 */
wf_status wf_identity_check_handle(wf_xrpc_client *client,
                                   const wf_identity_check_handle_input *input,
                                   wf_identity_check_handle_result *out);

/**
 * Verify that a handle bi-directionally matches a DID. Resolves the handle to
 * a DID (wf_handle_resolve) and the DID to its document handle
 * (wf_did_resolve), returning WF_OK with *out_valid set to 1 only when both
 * directions agree. There is no com.atproto.identity.verifyHandle XRPC; this is
 * a local convenience built on the existing resolvers.
 *
 * On WF_OK, *out_valid is set to 1 (match) or 0 (mismatch).
 */
wf_status wf_identity_verify_handle(wf_xrpc_client *client, const char *handle,
                                    int *out_valid);

#ifdef __cplusplus
}
#endif

#endif /* WOLFRAM_IDENTITY_H */
