#include "wolfram/oauth/clock.h"

#include <limits.h>
#include <stdatomic.h>
#include <time.h>

/* A long, not an int64_t: 64-bit atomics need libatomic on the consoles. */
static _Atomic long g_offset;

void wf_oauth_clock_observe(unsigned long server_date) {
    int64_t difference;
    if (server_date == 0) return;
    difference = (int64_t)server_date - (int64_t)time(NULL);
    if (difference > INT32_MAX || difference < -INT32_MAX) return;
    if (difference >= -5 && difference <= 5) difference = 0;
    atomic_store(&g_offset, (long)difference);
}

long wf_oauth_clock_offset(void) {
    return atomic_load(&g_offset);
}

int64_t wf_oauth_now(void) {
    return (int64_t)time(NULL) + atomic_load(&g_offset);
}

void wf_oauth_clock_reset(void) {
    atomic_store(&g_offset, 0);
}
