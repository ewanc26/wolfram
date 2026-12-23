#ifndef WOLFRAM_CRYPTO_P256_LOW_S_H
#define WOLFRAM_CRYPTO_P256_LOW_S_H

/* Shared by the mbedTLS signers, so low-S folding lives in one place. */

/* mbedTLS 3 hides struct members; mbedTLS 2 (the console portlibs) does not. */
#ifndef MBEDTLS_ALLOW_PRIVATE_ACCESS
#define MBEDTLS_ALLOW_PRIVATE_ACCESS
#endif

#include <mbedtls/bignum.h>
#include <mbedtls/ecp.h>

/* An ECDSA signature has a twin: (r, s) and (r, n - s) both verify. atproto
 * accepts only the one whose s is in the lower half of the curve order, and
 * wf_verify() enforces that. mbedtls_ecdsa_sign() returns either twin with
 * equal probability, so fold a high s down before the signature leaves.
 * Returns 0 on success or an mbedTLS error. */
static inline int wii_normalize_low_s(const mbedtls_ecp_group *grp,
                                      mbedtls_mpi *s) {
    mbedtls_mpi half;
    mbedtls_mpi_init(&half);
    int rc = mbedtls_mpi_copy(&half, &grp->N);
    if (rc == 0) rc = mbedtls_mpi_shift_r(&half, 1);
    if (rc == 0 && mbedtls_mpi_cmp_mpi(s, &half) > 0)
        rc = mbedtls_mpi_sub_mpi(s, &grp->N, s);
    mbedtls_mpi_free(&half);
    return rc;
}

#endif /* WOLFRAM_CRYPTO_P256_LOW_S_H */
