/* test_sha384.c -- wolfram/sha384.h against the FIPS 180-4 vectors. */

#include "wolfram/sha384.h"

#include "test.h"

#include <string.h>

static void to_hex(const unsigned char *d, size_t n, char *out) {
    static const char hex[] = "0123456789abcdef";
    size_t i;
    for (i = 0; i < n; i++) {
        out[2 * i] = hex[d[i] >> 4];
        out[2 * i + 1] = hex[d[i] & 15];
    }
    out[2 * n] = '\0';
}

static void check(const char *msg, size_t len, const char *want) {
    unsigned char d[WF_SHA384_DIGEST_LEN];
    char hex[2 * WF_SHA384_DIGEST_LEN + 1];
    wf_sha384_buffer(msg, len, d);
    to_hex(d, sizeof d, hex);
    WF_CHECK(strcmp(hex, want) == 0);
}

int main(void) {
    const char *empty_want =
        "38b060a751ac96384cd9327eb1b1e36a21fdb71114be07434c0cc7bf63f6e1da"
        "274edebfe76f65fbd51ad2f14898b95b";
    const char *abc_want =
        "cb00753f45a35e8bb5a03d699ac65007272c32ab0eded1631a8b605a43ff5bed"
        "8086072ba1e7cc2358baeca134c825a7";
    const char *two_block_want =
        "09330c33f71147e83d192fc782cd1b4753111b173b3b05d22fa08086e3b0f712"
        "fcc7c71a557e2db966c3e9fa91746039";
    unsigned char million[1000];
    unsigned char d[WF_SHA384_DIGEST_LEN];
    wf_sha384 ctx;
    size_t i;

    check("", 0, empty_want);
    check("abc", 3, abc_want);
    /* 112 bytes: the padding spills into a second block. */
    check("abcdefghbcdefghicdefghijdefghijkefghijklfghijklmghijklmnhijklmnoijkl"
          "mnopjklmnopqklmnopqrlmnopqrsmnopqrstnopqrstu",
          112, two_block_want);

    /* Streaming in uneven pieces gives the same digest as one shot. */
    memset(million, 'a', sizeof million);
    wf_sha384_init(&ctx);
    for (i = 0; i < sizeof million; i += 7) {
        size_t n = sizeof million - i < 7 ? sizeof million - i : 7;
        wf_sha384_update(&ctx, million + i, n);
    }
    wf_sha384_final(&ctx, d);
    {
        unsigned char one[WF_SHA384_DIGEST_LEN];
        wf_sha384_buffer(million, sizeof million, one);
        WF_CHECK(memcmp(d, one, sizeof d) == 0);
    }
    WF_TEST_SUMMARY();
}
