/*
 * Console backend for keys.h.
 *
 * A key is held as its raw scalar and public coordinates; mbedTLS objects live
 * only for one operation. Randomness comes from wii_tls_random(), the platform
 * CSPRNG each console build supplies, which fails rather than fall back to
 * anything weaker (see docs/oauth.md, "Randomness").
 */

#include "keys.h"

/* Before any mbedTLS header: it opens the struct members used below. */
#include "../../crypto/p256_low_s.h"

#include <mbedtls/ecdsa.h>

#include <stdlib.h>
#include <string.h>

extern int wii_tls_random(void *p, unsigned char *out, size_t len);

struct wf_oauth_dpop_key {
    unsigned char d[32];
    unsigned char x[32];
    unsigned char y[32];
};

static void wipe(void *ptr, size_t len) {
    volatile unsigned char *p = ptr;
    while (len--) *p++ = 0;
}

wf_status wf_oauth_random_bytes(unsigned char *out, size_t len) {
    if (!out) return WF_ERR_INVALID_ARG;
    return wii_tls_random(NULL, out, len) == 0 ? WF_OK : WF_ERR_CRYPTO;
}

/* Check the scalar is in [1, n) and derive the public point. */
wf_status wf_oauth_dpop_key_import(const unsigned char private_key[32],
                                   wf_oauth_dpop_key **out) {
    mbedtls_ecp_group grp;
    mbedtls_ecp_point q;
    mbedtls_mpi d;
    unsigned char point[65];
    size_t point_len = 0;
    wf_oauth_dpop_key *key = NULL;
    wf_status status = WF_ERR_CRYPTO;
    if (!private_key || !out) return WF_ERR_INVALID_ARG;
    *out = NULL;
    mbedtls_ecp_group_init(&grp);
    mbedtls_ecp_point_init(&q);
    mbedtls_mpi_init(&d);
    if (mbedtls_ecp_group_load(&grp, MBEDTLS_ECP_DP_SECP256R1) != 0 ||
        mbedtls_mpi_read_binary(&d, private_key, 32) != 0)
        goto done;
    if (mbedtls_mpi_cmp_int(&d, 1) < 0 ||
        mbedtls_mpi_cmp_mpi(&d, &grp.N) >= 0) {
        status = WF_ERR_PARSE;
        goto done;
    }
    if (mbedtls_ecp_mul(&grp, &q, &d, &grp.G, wii_tls_random, NULL) != 0 ||
        mbedtls_ecp_point_write_binary(&grp, &q, MBEDTLS_ECP_PF_UNCOMPRESSED,
                                       &point_len, point, sizeof(point)) != 0 ||
        point_len != sizeof(point))
        goto done;
    key = calloc(1, sizeof(*key));
    if (!key) {
        status = WF_ERR_ALLOC;
        goto done;
    }
    memcpy(key->d, private_key, 32);
    memcpy(key->x, point + 1, 32);
    memcpy(key->y, point + 33, 32);
    *out = key;
    status = WF_OK;
done:
    mbedtls_mpi_free(&d);
    mbedtls_ecp_point_free(&q);
    mbedtls_ecp_group_free(&grp);
    return status;
}

wf_status wf_oauth_dpop_key_generate(wf_oauth_dpop_key **out) {
    unsigned char scalar[32];
    wf_status status = WF_ERR_CRYPTO;
    if (!out) return WF_ERR_INVALID_ARG;
    *out = NULL;
    /* Rejection sampling: a draw outside [1, n) has probability about 2^-32,
     * so more than a few in a row means the generator is broken. */
    for (int attempt = 0; attempt < 8; attempt++) {
        status = wf_oauth_random_bytes(scalar, sizeof(scalar));
        if (status != WF_OK) break;
        status = wf_oauth_dpop_key_import(scalar, out);
        if (status != WF_ERR_PARSE) break;
    }
    wipe(scalar, sizeof(scalar));
    return status == WF_ERR_PARSE ? WF_ERR_CRYPTO : status;
}

wf_status wf_oauth_dpop_key_export(const wf_oauth_dpop_key *key,
                                   unsigned char private_key_out[32]) {
    if (!key || !private_key_out) return WF_ERR_INVALID_ARG;
    memcpy(private_key_out, key->d, 32);
    return WF_OK;
}

void wf_oauth_dpop_key_free(wf_oauth_dpop_key *key) {
    if (!key) return;
    wipe(key, sizeof(*key));
    free(key);
}

wf_status wf_oauth_dpop_coordinates(const wf_oauth_dpop_key *key,
                                    unsigned char x[32], unsigned char y[32]) {
    if (!key || !x || !y) return WF_ERR_INVALID_ARG;
    memcpy(x, key->x, 32);
    memcpy(y, key->y, 32);
    return WF_OK;
}

wf_status wf_oauth_dpop_sign_hash(const wf_oauth_dpop_key *key,
                                  const unsigned char hash[32],
                                  unsigned char signature[64]) {
    mbedtls_ecp_group grp;
    mbedtls_mpi d, r, s;
    wf_status status = WF_ERR_CRYPTO;
    if (!key || !hash || !signature) return WF_ERR_INVALID_ARG;
    mbedtls_ecp_group_init(&grp);
    mbedtls_mpi_init(&d);
    mbedtls_mpi_init(&r);
    mbedtls_mpi_init(&s);
    if (mbedtls_ecp_group_load(&grp, MBEDTLS_ECP_DP_SECP256R1) == 0 &&
        mbedtls_mpi_read_binary(&d, key->d, 32) == 0 &&
        mbedtls_ecdsa_sign(&grp, &r, &s, &d, hash, 32, wii_tls_random, NULL) ==
            0 &&
        wii_normalize_low_s(&grp, &s) == 0 &&
        mbedtls_mpi_write_binary(&r, signature, 32) == 0 &&
        mbedtls_mpi_write_binary(&s, signature + 32, 32) == 0)
        status = WF_OK;
    mbedtls_mpi_free(&s);
    mbedtls_mpi_free(&r);
    mbedtls_mpi_free(&d);
    mbedtls_ecp_group_free(&grp);
    return status;
}
