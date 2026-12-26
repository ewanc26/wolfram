/**
 * sync.h — AT Protocol repository synchronization APIs.
 */

#ifndef WOLFRAM_SYNC_H
#define WOLFRAM_SYNC_H

#include "wolfram/repo.h"
#include "wolfram/xrpc.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct wf_sync_blob_list {
    char **cids;
    size_t cid_count;
    char *cursor;
} wf_sync_blob_list;

typedef struct wf_sync_head {
    char *root;
    char *rev;
} wf_sync_head;

typedef struct wf_sync_commit_info {
    char *cid;
    char *rev;
} wf_sync_commit_info;

typedef struct wf_sync_repo_status {
    char *did;
    char *active; /* textual boolean: "true" or "false" */
    char *rev;
} wf_sync_repo_status;

typedef struct wf_sync_repo_entry {
    char *did;
    char *rev;
} wf_sync_repo_entry;

typedef struct wf_sync_repo_list {
    wf_sync_repo_entry *repos;
    size_t repo_count;
    char *cursor;
} wf_sync_repo_list;

/** Download a blob as raw bytes. Caller frees `*out_data` with free(). */
wf_status wf_sync_get_blob(wf_xrpc_client *client, const char *did,
                           const char *cid, unsigned char **out_data,
                           size_t *out_len);

/*
 * Streaming blob download: com.atproto.sync.getBlob handed to a callback as it
 * arrives, checked against the CID once complete, and resumable with Range.
 *
 *     wf_blob_download *dl = NULL;
 *     wf_status s = wf_blob_download_new(did, cid, 0, 0, &dl);
 *     if (s == WF_OK) s = wf_blob_download_run(dl, client, write_fn, file);
 *     // WF_ERR_NETWORK: call run again to continue from where it stopped.
 *     wf_blob_download_free(dl);
 *
 * NOTHING THE CALLBACK RECEIVES IS VERIFIED UNTIL run() RETURNS WF_OK. Do not
 * show, parse or publish the bytes before then.
 *
 * The request goes to the client's service without its credentials, proxy or
 * labeler headers (getBlob needs no auth). The client's response size cap does
 * not apply; its CA bundle and timeouts do, including any total timeout.
 *
 * The Wii and Windows transports cannot stream: run() returns
 * WF_ERR_UNSUPPORTED there unless a handler is installed.
 */

/** Size limit used when neither size is given. */
#define WF_BLOB_DOWNLOAD_DEFAULT_MAX_BYTES ((uint64_t)1 << 30)

/** Take one chunk. Anything but WF_OK stops the download and is returned. */
typedef wf_status (*wf_blob_write_fn)(void *userdata, const unsigned char *data,
                                      size_t len);

typedef struct wf_blob_download wf_blob_download;

/**
 * `cid` must be a raw (blob) CID. `expected_size` is the size the record
 * declared, or 0 when unknown. `max_size` refuses anything larger; 0 means
 * expected_size, or WF_BLOB_DOWNLOAD_DEFAULT_MAX_BYTES without one.
 */
wf_status wf_blob_download_new(const char *did, const char *cid,
                               uint64_t expected_size, uint64_t max_size,
                               wf_blob_download **out);

/**
 * Fetch what is still missing and pass it to `write`, each byte once.
 *
 * WF_OK: all of it arrived and matches the CID and size.
 * WF_ERR_NETWORK, WF_ERR_TLS, WF_ERR_HTTP (see wf_xrpc_last_error) or
 * WF_ERR_PARSE (a reply that does not fit the request): what arrived is kept,
 * and calling again continues after it.
 * WF_ERR_VALIDATION (wrong size or content) or the callback's own status:
 * final. Discard what was written; later calls return WF_ERR_STATE.
 *
 * A reply with neither a length nor chunking ends when the connection closes,
 * so a cut one looks whole. With an expected_size, one that stops short is
 * WF_ERR_NETWORK; without one it is WF_ERR_VALIDATION.
 */
wf_status wf_blob_download_run(wf_blob_download *download,
                               wf_xrpc_client *client, wf_blob_write_fn write,
                               void *userdata);

/** Bytes handed to the callback so far. */
uint64_t wf_blob_download_received(const wf_blob_download *download);

void wf_blob_download_free(wf_blob_download *download);

/**
 * Download a blob to `path` in one attempt, through "<path>.part", which is
 * renamed over `path` only once verified and removed on any failure. Sizes are
 * as for wf_blob_download_new. A file that cannot be written is WF_ERR_STATE.
 *
 * Windows and the consoles cannot rename onto a file, so there an existing
 * `path` is removed first. If the rename then fails, the verified download is
 * left in "<path>.part".
 */
wf_status wf_sync_get_blob_to_file(wf_xrpc_client *client, const char *did,
                                   const char *cid, uint64_t expected_size,
                                   uint64_t max_size, const char *path);

/** Download blocks by CID and parse the response CAR. */
wf_status wf_sync_get_blocks(wf_xrpc_client *client, const char *did,
                             const char *const *cids, size_t cid_count,
                             wf_car *out);

/** Download record proof blocks and parse the response CAR. */
wf_status wf_sync_get_record(wf_xrpc_client *client, const char *did,
                             const char *collection, const char *rkey,
                             wf_car *out);

/** List blob CIDs for an account. Output owns all heap allocations. */
wf_status wf_sync_list_blobs(wf_xrpc_client *client, const char *did,
                             const char *since, int limit, const char *cursor,
                             wf_sync_blob_list *out);
void wf_sync_blob_list_free(wf_sync_blob_list *list);

/** Get the current root CID of a repo. */
wf_status wf_sync_get_head(wf_xrpc_client *client, const char *did,
                           wf_sync_head *out);
void wf_sync_head_free(wf_sync_head *head);

/** Get the latest commit CID and revision for a repo. */
wf_status wf_sync_get_latest_commit(wf_xrpc_client *client, const char *did,
                                    wf_sync_commit_info *out);
void wf_sync_commit_info_free(wf_sync_commit_info *info);

/** Get the hosting status of a repo. */
wf_status wf_sync_get_repo_status(wf_xrpc_client *client, const char *did,
                                  wf_sync_repo_status *out);
void wf_sync_repo_status_free(wf_sync_repo_status *status);

/** List all repos hosted by a PDS. Output owns all heap allocations. */
wf_status wf_sync_list_repos(wf_xrpc_client *client, const char *cursor,
                             int limit, wf_sync_repo_list *out);
void wf_sync_repo_list_free(wf_sync_repo_list *list);

/**
 * Download and parse a repository export using com.atproto.sync.getRepo.
 *
 * `did` is required. Pass NULL for `since` to request a full export, or a
 * repository revision TID to request a diff. On success, `out` owns all CAR
 * allocations and must be released with wf_car_free().
 */
wf_status wf_sync_get_repo(wf_xrpc_client *client, const char *did,
                           const char *since, wf_car *out);

/** Parse and verify an incremental repository CAR response. */
wf_status wf_sync_verify_diff_car(const wf_car *base, const wf_cid *base_commit,
                                  const unsigned char *bytes, size_t len,
                                  const wf_repo_verify_options *options,
                                  wf_repo_diff *out);

#ifdef __cplusplus
}
#endif

#endif /* WOLFRAM_SYNC_H */
