#ifndef WOLFRAM_SESSION_OAUTH_KEYS_H
#define WOLFRAM_SESSION_OAUTH_KEYS_H

/*
 * The platform half of the OAuth client: P-256 keys and random bytes. It has
 * two backends with the same behaviour, keys_openssl.c for hosted builds and
 * keys_mbedtls.c for consoles. Each also implements the key functions of
 * wolfram/oauth/dpop.h.
 */

#include <stddef.h>

#include "wolfram/oauth/dpop.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Fill `out` from the platform CSPRNG. WF_ERR_CRYPTO if it cannot. */
wf_status wf_oauth_random_bytes(unsigned char *out, size_t len);

/** The public point's affine coordinates, big endian. */
wf_status wf_oauth_dpop_coordinates(const wf_oauth_dpop_key *key,
                                    unsigned char x[32], unsigned char y[32]);

/** ECDSA over a SHA-256 digest, as raw low-S r||s. */
wf_status wf_oauth_dpop_sign_hash(const wf_oauth_dpop_key *key,
                                  const unsigned char hash[32],
                                  unsigned char signature[64]);

#ifdef __cplusplus
}
#endif

#endif /* WOLFRAM_SESSION_OAUTH_KEYS_H */
