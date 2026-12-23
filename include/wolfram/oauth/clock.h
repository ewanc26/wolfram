#ifndef WOLFRAM_OAUTH_CLOCK_H
#define WOLFRAM_OAUTH_CLOCK_H

/*
 * Clock-skew handling. DPoP proofs carry the time they were made and servers
 * refuse stale ones, so a console with a wrong clock cannot sign in. The OAuth
 * client learns how far out this machine is from the Date header of the
 * servers it talks to, and uses the corrected time for proofs, assertions and
 * expiry. The clock belongs to the machine, so the offset is process-wide.
 *
 * The system clock is never changed. A server can only move the offset used
 * for requests made by this library, and the next honest reply moves it back.
 */

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Record a server's Date header as Unix seconds. Zero (no header) is ignored.
 * The library calls this itself; call it only to seed the offset from another
 * trusted source. Differences of five seconds or less count as no skew.
 */
void wf_oauth_clock_observe(unsigned long server_date);

/** Seconds to add to the local clock to get server time. */
long wf_oauth_clock_offset(void);

/**
 * The corrected current time, in Unix seconds. Pass this, not time(), as `now`
 * to every OAuth function that takes it.
 */
int64_t wf_oauth_now(void);

/** Forget the offset. */
void wf_oauth_clock_reset(void);

#ifdef __cplusplus
}
#endif

#endif /* WOLFRAM_OAUTH_CLOCK_H */
