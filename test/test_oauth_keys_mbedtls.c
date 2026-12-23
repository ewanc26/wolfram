/*
 * test_oauth_keys_mbedtls.c -- the console OAuth key backend, run on the host.
 *
 * Embedded builds have no test runner, so keys_mbedtls.c is compiled here
 * against the host's mbedTLS and checked with OpenSSL, which shares no code
 * with it. libwolfram is deliberately not linked: it holds the other backend.
 */

#include "test.h"
#include "session/oauth/keys.h"

#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/ec.h>
#include <openssl/ecdsa.h>
#include <openssl/evp.h>
#include <openssl/param_build.h>
#include <openssl/rand.h>

#include <stdlib.h>
#include <string.h>

static int g_rng_broken;

/* Stands in for the console CSPRNG. */
int wii_tls_random(void *p, unsigned char *out, size_t len) {
    (void)p;
    if (g_rng_broken) return -1;
    return RAND_bytes(out, (int)len) == 1 ? 0 : -1;
}

static const unsigned char order[32] = {
    0xff, 0xff, 0xff, 0xff, 0x00, 0x00, 0x00, 0x00, 0xff, 0xff, 0xff,
    0xff, 0xff, 0xff, 0xff, 0xff, 0xbc, 0xe6, 0xfa, 0xad, 0xa7, 0x17,
    0x9e, 0x84, 0xf3, 0xb9, 0xca, 0xc2, 0xfc, 0x63, 0x25, 0x51};

static int openssl_verifies(const unsigned char x[32],
                            const unsigned char y[32],
                            const unsigned char hash[32],
                            const unsigned char sig[64]) {
    unsigned char point[65], *der = NULL;
    OSSL_PARAM params[3];
    EVP_PKEY_CTX *build = EVP_PKEY_CTX_new_from_name(NULL, "EC", NULL);
    EVP_PKEY_CTX *verify = NULL;
    EVP_PKEY *pkey = NULL;
    ECDSA_SIG *parsed = ECDSA_SIG_new();
    int der_len, ok = 0;
    char group[] = "prime256v1";
    point[0] = 0x04;
    memcpy(point + 1, x, 32);
    memcpy(point + 33, y, 32);
    params[0] =
        OSSL_PARAM_construct_utf8_string(OSSL_PKEY_PARAM_GROUP_NAME, group, 0);
    params[1] = OSSL_PARAM_construct_octet_string(OSSL_PKEY_PARAM_PUB_KEY,
                                                  point, sizeof(point));
    params[2] = OSSL_PARAM_construct_end();
    ECDSA_SIG_set0(parsed, BN_bin2bn(sig, 32, NULL),
                   BN_bin2bn(sig + 32, 32, NULL));
    der_len = i2d_ECDSA_SIG(parsed, &der);
    if (build && EVP_PKEY_fromdata_init(build) == 1 &&
        EVP_PKEY_fromdata(build, &pkey, EVP_PKEY_PUBLIC_KEY, params) == 1) {
        verify = EVP_PKEY_CTX_new(pkey, NULL);
        ok = verify && EVP_PKEY_verify_init(verify) == 1 &&
             EVP_PKEY_verify(verify, der, (size_t)der_len, hash, 32) == 1;
    }
    OPENSSL_free(der);
    ECDSA_SIG_free(parsed);
    EVP_PKEY_CTX_free(verify);
    EVP_PKEY_CTX_free(build);
    EVP_PKEY_free(pkey);
    return ok;
}

static void test_sign_and_verify(void) {
    unsigned char half[32], hash[32], sig[64], x[32], y[32];
    unsigned carry = 0;
    for (int i = 0; i < 32; i++) {
        unsigned value = order[i];
        half[i] = (unsigned char)((value >> 1) | (carry << 7));
        carry = value & 1u;
    }
    /* Enough signatures that a high s would certainly have come up. */
    for (int i = 0; i < 32; i++) {
        wf_oauth_dpop_key *key = NULL;
        WF_CHECK(wf_oauth_dpop_key_generate(&key) == WF_OK);
        WF_CHECK(wf_oauth_dpop_coordinates(key, x, y) == WF_OK);
        WF_CHECK(RAND_bytes(hash, sizeof(hash)) == 1);
        WF_CHECK(wf_oauth_dpop_sign_hash(key, hash, sig) == WF_OK);
        WF_CHECK(openssl_verifies(x, y, hash, sig));
        WF_CHECK(memcmp(sig + 32, half, 32) <= 0);
        wf_oauth_dpop_key_free(key);
    }
}

static void test_import_export(void) {
    wf_oauth_dpop_key *key = NULL, *again = NULL;
    unsigned char scalar[32], x[32], y[32], x2[32], y2[32];
    unsigned char zero[32] = {0};
    WF_CHECK(wf_oauth_dpop_key_generate(&key) == WF_OK);
    WF_CHECK(wf_oauth_dpop_key_export(key, scalar) == WF_OK);
    WF_CHECK(wf_oauth_dpop_key_import(scalar, &again) == WF_OK);
    WF_CHECK(wf_oauth_dpop_coordinates(key, x, y) == WF_OK);
    WF_CHECK(wf_oauth_dpop_coordinates(again, x2, y2) == WF_OK);
    WF_CHECK(memcmp(x, x2, 32) == 0 && memcmp(y, y2, 32) == 0);
    wf_oauth_dpop_key_free(again);
    again = NULL;
    WF_CHECK(wf_oauth_dpop_key_import(zero, &again) == WF_ERR_PARSE);
    WF_CHECK(wf_oauth_dpop_key_import(order, &again) == WF_ERR_PARSE);
    WF_CHECK(again == NULL);
    wf_oauth_dpop_key_free(key);
}

static void test_broken_rng_fails_closed(void) {
    wf_oauth_dpop_key *key = NULL, *good = NULL;
    unsigned char out[16], hash[32] = {1}, sig[64];
    WF_CHECK(wf_oauth_dpop_key_generate(&good) == WF_OK);
    g_rng_broken = 1;
    WF_CHECK(wf_oauth_random_bytes(out, sizeof(out)) == WF_ERR_CRYPTO);
    WF_CHECK(wf_oauth_dpop_key_generate(&key) != WF_OK);
    WF_CHECK(key == NULL);
    WF_CHECK(wf_oauth_dpop_sign_hash(good, hash, sig) != WF_OK);
    g_rng_broken = 0;
    wf_oauth_dpop_key_free(good);
}

int main(void) {
    test_sign_and_verify();
    test_import_export();
    test_broken_rng_fails_closed();
    WF_TEST_SUMMARY();
}
