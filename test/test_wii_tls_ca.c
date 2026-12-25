/*
 * test_wii_tls_ca.c -- wii_tls_add_ca_pem must not rewrite the trust store a
 * handshake may be reading.
 *
 * wii_tls.c is compiled here against the host's mbedTLS, with the two calls
 * below renamed so the test can see which chain is live and which one gets
 * parsed into. mbedtls_x509_crt_parse() links a certificate into its chain
 * before filling it in, and unlinks and frees it if it cannot, so it may only
 * ever be given a chain nothing else can see. This says nothing about Wii
 * hardware.
 */
#include "test.h"
#include "wolfram/wii.h"
#include "wii_tls.h"

#include <string.h>

#include <mbedtls/ssl.h>
#include <mbedtls/x509_crt.h>

static const char GOOD[] =
    "-----BEGIN CERTIFICATE-----\n"
    "MIIBKTCB0AIJAL0QAHC0o8r7MAoGCCqGSM49BAMCMBwxGjAYBgNVBAMMEXdvbGZy\n"
    "YW0gdGVzdCByb290MCAXDTI2MTIyNTA0MTcwNFoYDzIxMjYxMjAxMDQxNzA0WjAc\n"
    "MRowGAYDVQQDDBF3b2xmcmFtIHRlc3Qgcm9vdDBZMBMGByqGSM49AgEGCCqGSM49\n"
    "AwEHA0IABKuJKWRYVww+aq6yuO6bksCjemhBclBVWy00UBL1Z5Okm6yCgY0wst4w\n"
    "JIOMmiLwnvxYArglAyPhTONmP0NCEtMwCgYIKoZIzj0EAwIDSAAwRQIgJpgWe5ak\n"
    "KBHv7Z9180bGOgDf/qzR7Nzx2fu6uKCnfFECIQCVkQGM3BAhK8MRK3ZzGYjQTuXh\n"
    "UhKB8i9pC7tfQ7pXlg==\n"
    "-----END CERTIFICATE-----\n";
static const char BAD[] = "-----BEGIN CERTIFICATE-----\n"
                          "AAAA\n"
                          "-----END CERTIFICATE-----\n";

static mbedtls_x509_crt *g_live; /* the chain handshakes verify against */
static int g_parsed_live;        /* how often the parser was handed it */

void wf_test_conf_ca_chain(mbedtls_ssl_config *conf, mbedtls_x509_crt *chain,
                           mbedtls_x509_crl *crl) {
    g_live = chain;
    mbedtls_ssl_conf_ca_chain(conf, chain, crl);
}

int wf_test_crt_parse(mbedtls_x509_crt *chain, const unsigned char *buf,
                      size_t len) {
    for (const mbedtls_x509_crt *c = g_live; c; c = c->next)
        if (c == chain) g_parsed_live++;
    return mbedtls_x509_crt_parse(chain, buf, len);
}

static size_t live_count(void) {
    size_t n = 0;
    for (const mbedtls_x509_crt *c = g_live; c; c = c->next) n++;
    return n;
}

int main(void) {
    unsigned char seed[64];
    for (size_t i = 0; i < sizeof(seed); i++) seed[i] = (unsigned char)i;
    WF_CHECK(wf_wii_set_entropy_seed(seed, sizeof(seed)) == WF_OK);
    WF_CHECK(wii_tls_global_init() == WF_OK);
    size_t roots = live_count();
    WF_CHECK(roots > 0);

    WF_CHECK(wii_tls_add_ca_pem(NULL) == WF_ERR_INVALID_ARG);
    WF_CHECK(wii_tls_add_ca_pem(BAD) == WF_ERR_PARSE);
    WF_CHECK(live_count() == roots);

    WF_CHECK(wii_tls_add_ca_pem(GOOD) == WF_OK);
    WF_CHECK(live_count() == roots + 1);

    /* Two at once, then a good one beside a bad one: the good one is kept. */
    static char pair[2 * sizeof(GOOD)];
    snprintf(pair, sizeof(pair), "%s%s", GOOD, GOOD);
    WF_CHECK(wii_tls_add_ca_pem(pair) == WF_OK);
    WF_CHECK(live_count() == roots + 3);
    static char mixed[sizeof(GOOD) + sizeof(BAD)];
    snprintf(mixed, sizeof(mixed), "%s%s", BAD, GOOD);
    WF_CHECK(wii_tls_add_ca_pem(mixed) == WF_ERR_PARSE);
    WF_CHECK(live_count() == roots + 4);

    WF_CHECK(g_parsed_live == 0);
    WF_TEST_SUMMARY();
}
