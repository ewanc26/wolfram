/*
 * sha384.h -- streaming SHA-384 (FIPS 180-4). CNSA 1.0 and 2.0 approve SHA-384
 * and SHA-512 for all classification levels; SHA-256 is not on either list.
 *
 * Usage: wf_sha384_init, any number of wf_sha384_update calls, then
 * wf_sha384_final, which also wipes the context. Pure C, no allocation.
 */

#ifndef WOLFRAM_SHA384_H
#define WOLFRAM_SHA384_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define WF_SHA384_DIGEST_LEN 48

typedef struct wf_sha384 {
    uint64_t state[8];
    uint64_t total; /* bytes absorbed so far */
    unsigned char buf[128];
    size_t buf_len;
} wf_sha384;

void wf_sha384_init(wf_sha384 *ctx);
void wf_sha384_update(wf_sha384 *ctx, const void *data, size_t len);
void wf_sha384_final(wf_sha384 *ctx, unsigned char out[WF_SHA384_DIGEST_LEN]);

/* One-shot SHA-384 over an in-memory buffer. */
void wf_sha384_buffer(const void *data, size_t len,
                      unsigned char out[WF_SHA384_DIGEST_LEN]);

#ifdef __cplusplus
}
#endif

#endif /* WOLFRAM_SHA384_H */
