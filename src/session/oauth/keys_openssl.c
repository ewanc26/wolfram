/* Hosted backend for keys.h. */

#include "keys.h"

#include "../../crypto/crypto_internal.h"

#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/ec.h>
#include <openssl/evp.h>
#include <openssl/obj_mac.h>
#include <openssl/rand.h>

#include <limits.h>
#include <stdlib.h>
#include <string.h>

struct wf_oauth_dpop_key {
    EVP_PKEY *pkey;
};

static wf_status wf_oauth_dpop_key_wrap(EVP_PKEY *pkey,
                                        wf_oauth_dpop_key **out) {
    wf_oauth_dpop_key *key;
    if (!pkey || !out) return WF_ERR_INVALID_ARG;
    key = calloc(1, sizeof(*key));
    if (!key) {
        EVP_PKEY_free(pkey);
        return WF_ERR_ALLOC;
    }
    key->pkey = pkey;
    *out = key;
    return WF_OK;
}

wf_status wf_oauth_dpop_key_generate(wf_oauth_dpop_key **out) {
    EVP_PKEY *pkey;
    if (!out) return WF_ERR_INVALID_ARG;
    *out = NULL;
    pkey = EVP_PKEY_Q_keygen(NULL, NULL, "EC", "P-256");
    if (!pkey) return WF_ERR_ALLOC;
    return wf_oauth_dpop_key_wrap(pkey, out);
}

wf_status wf_oauth_dpop_key_import(const unsigned char private_key[32],
                                   wf_oauth_dpop_key **out) {
    EC_GROUP *group = NULL;
    BIGNUM *scalar = NULL, *order = NULL;
    EVP_PKEY *pkey = NULL;
    wf_status status = WF_ERR_PARSE;
    if (!private_key || !out) return WF_ERR_INVALID_ARG;
    *out = NULL;
    group = EC_GROUP_new_by_curve_name(NID_X9_62_prime256v1);
    scalar = BN_bin2bn(private_key, 32, NULL);
    order = BN_new();
    if (!group || !scalar || !order) {
        status = WF_ERR_ALLOC;
        goto done;
    }
    /* Reject a scalar outside the valid private-key range before it is ever
     * handed to key construction -- this is the untrusted-input validation
     * EC_KEY_check_key used to perform as part of building the legacy
     * EC_KEY object; wf_p256_pkey_from_private itself does not re-derive
     * or re-validate the scalar, so callers importing external/untrusted
     * bytes must do this check themselves. */
    if (EC_GROUP_get_order(group, order, NULL) != 1 || BN_is_zero(scalar) ||
        BN_is_negative(scalar) || BN_cmp(scalar, order) >= 0) {
        goto done;
    }
    status = wf_p256_pkey_from_private(private_key, &pkey);
    if (status != WF_OK) goto done;
    status = wf_oauth_dpop_key_wrap(pkey, out);
    if (status == WF_OK) pkey = NULL;
done:
    EVP_PKEY_free(pkey);
    BN_clear_free(scalar);
    BN_free(order);
    EC_GROUP_free(group);
    return status;
}

wf_status wf_oauth_dpop_key_export(const wf_oauth_dpop_key *key,
                                   unsigned char private_key_out[32]) {
    BIGNUM *scalar = NULL;
    wf_status status;
    if (!key || !key->pkey || !private_key_out) return WF_ERR_INVALID_ARG;
    if (EVP_PKEY_get_bn_param(key->pkey, OSSL_PKEY_PARAM_PRIV_KEY, &scalar) !=
            1 ||
        !scalar || BN_bn2binpad(scalar, private_key_out, 32) != 32) {
        status = WF_ERR_PARSE;
    } else {
        status = WF_OK;
    }
    BN_free(scalar);
    return status;
}

void wf_oauth_dpop_key_free(wf_oauth_dpop_key *key) {
    if (!key) return;
    EVP_PKEY_free(key->pkey);
    free(key);
}

wf_status wf_oauth_dpop_coordinates(const wf_oauth_dpop_key *key,
                                    unsigned char x[32], unsigned char y[32]) {
    unsigned char point_oct[65];
    size_t point_oct_len = 0;
    if (!key || !key->pkey) return WF_ERR_INVALID_ARG;
    /* The public key as a SEC1 octet string is 0x04 || X(32) || Y(32) for
     * an uncompressed P-256 point -- EVP_PKEY's own encoding, not a
     * hand-rolled one. */
    if (EVP_PKEY_get_octet_string_param(key->pkey, OSSL_PKEY_PARAM_PUB_KEY,
                                        point_oct, sizeof(point_oct),
                                        &point_oct_len) != 1 ||
        point_oct_len != sizeof(point_oct) || point_oct[0] != 0x04) {
        return WF_ERR_PARSE;
    }
    memcpy(x, point_oct + 1, 32);
    memcpy(y, point_oct + 33, 32);
    return WF_OK;
}

wf_status wf_oauth_dpop_sign_hash(const wf_oauth_dpop_key *key,
                                  const unsigned char hash[32],
                                  unsigned char signature[64]) {
    if (!key || !key->pkey || !hash || !signature) return WF_ERR_INVALID_ARG;
    return wf_p256_sign_hash(key->pkey, hash, signature);
}

wf_status wf_oauth_random_bytes(unsigned char *out, size_t len) {
    if (!out || len > (size_t)INT_MAX) return WF_ERR_INVALID_ARG;
    return RAND_bytes(out, (int)len) == 1 ? WF_OK : WF_ERR_CRYPTO;
}
