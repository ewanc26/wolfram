/*
 * test_wiiu_random_mt.c -- exercise wiiu_random.c's locking on the host.
 *
 * Embedded builds have no test runner, so the Wii U DRBG is compiled here
 * against the host's mbedTLS and driven from several pthreads. This checks the
 * lock and the fail-closed rotation gate; it says nothing about Wii U hardware.
 */

#include "test.h"
#include "wolfram/wiiu.h"
#include "wolfram/agent.h"
#include "wolfram/xrpc.h"

#include <pthread.h>
#include <string.h>

#define THREADS 4
#define DRAWS 200
#define SEED_SIZE WF_WIIU_ENTROPY_SEED_SIZE

/* Every draw in the run, so duplicates across threads are detectable. */
static unsigned char g_bytes[THREADS * DRAWS * 32];
static int g_draw_ok[THREADS];

int wii_tls_random(void *p, unsigned char *out, size_t len);

static void *draw_worker(void *arg) {
    int id = (int)(long)arg;
    unsigned char buf[32];
    int ok = 1;
    for (int i = 0; i < DRAWS; ++i) {
        if (wii_tls_random(NULL, buf, sizeof(buf)) != 0) {
            ok = 0;
            break;
        }
        memcpy(g_bytes + ((size_t)id * DRAWS + (size_t)i) * sizeof(buf), buf,
               sizeof(buf));
        int nonzero = 0;
        for (size_t j = 0; j < sizeof(buf); ++j) nonzero |= buf[j];
        if (!nonzero) ok = 0;
    }
    g_draw_ok[id] = ok;
    return NULL;
}

static int has_duplicate_chunks(void) {
    const size_t n = THREADS * DRAWS;
    for (size_t i = 0; i < n; ++i) {
        for (size_t j = i + 1; j < n; ++j) {
            if (memcmp(g_bytes + i * 32, g_bytes + j * 32, 32) == 0) return 1;
        }
    }
    return 0;
}

int main(void) {
    unsigned char seed[SEED_SIZE];
    for (size_t i = 0; i < sizeof(seed); ++i)
        seed[i] = (unsigned char)(i * 7 + 3);

    unsigned char probe[32];
    WF_CHECK(wii_tls_random(NULL, probe, sizeof(probe)) != 0);
    WF_CHECK(!wf_wiiu_entropy_ready());
    WF_CHECK(wf_wiiu_apply_tls_rng(NULL) == WF_ERR_INVALID_ARG);
    WF_CHECK(wf_wiiu_apply_xrpc_tls_rng(NULL) == WF_ERR_INVALID_ARG);

    WF_CHECK(wf_wiiu_set_entropy_seed(seed, sizeof(seed) - 1) ==
             WF_ERR_INVALID_ARG);
    WF_CHECK(wf_wiiu_set_entropy_seed(seed, sizeof(seed)) == WF_OK);
    WF_CHECK(wf_wiiu_entropy_ready());

    pthread_t threads[THREADS];
    for (int t = 0; t < THREADS; ++t) {
        if (pthread_create(&threads[t], NULL, draw_worker, (void *)(long)t) !=
            0) {
            fprintf(stderr, "FAIL pthread_create %d\n", t);
            return 1;
        }
    }
    for (int t = 0; t < THREADS; ++t) {
        pthread_join(threads[t], NULL);
        WF_CHECK(g_draw_ok[t]);
    }
    WF_CHECK(!has_duplicate_chunks());
    WF_CHECK(wf_wiiu_set_entropy_seed(seed, sizeof(seed)) ==
             WF_ERR_INVALID_ARG);

    unsigned char rotated[SEED_SIZE];
    WF_CHECK(wf_wiiu_rotate_entropy_seed(rotated, sizeof(rotated)) == WF_OK);
    WF_CHECK(!wf_wiiu_entropy_ready());
    WF_CHECK(wii_tls_random(NULL, probe, sizeof(probe)) != 0);
    WF_CHECK(wf_wiiu_commit_entropy_rotation() == WF_OK);
    WF_CHECK(wf_wiiu_entropy_ready());
    WF_CHECK(wii_tls_random(NULL, probe, sizeof(probe)) == 0);

    WF_TEST_SUMMARY();
}
