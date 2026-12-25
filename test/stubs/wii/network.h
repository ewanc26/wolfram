/* libogc's <network.h>, stubbed so wii_tls.c compiles on the host. Every call
 * fails: the test that uses this never opens a connection. */
#ifndef WOLFRAM_TEST_WII_NETWORK_H
#define WOLFRAM_TEST_WII_NETWORK_H

#include <netdb.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>

static inline int net_send(int s, const void *d, int n, unsigned int f) {
    (void)s, (void)d, (void)n, (void)f;
    return -1;
}
static inline int net_recv(int s, void *d, int n, unsigned int f) {
    (void)s, (void)d, (void)n, (void)f;
    return -1;
}
static inline int net_socket(int d, int t, int p) {
    (void)d, (void)t, (void)p;
    return -1;
}
static inline int net_setsockopt(int s, int l, int o, const void *v,
                                 socklen_t n) {
    (void)s, (void)l, (void)o, (void)v, (void)n;
    return -1;
}
static inline int net_connect(int s, struct sockaddr *a, socklen_t n) {
    (void)s, (void)a, (void)n;
    return -1;
}
static inline int net_close(int s) {
    (void)s;
    return -1;
}
static inline int net_select(int n, fd_set *r, fd_set *w, fd_set *e,
                             struct timeval *t) {
    (void)n, (void)r, (void)w, (void)e, (void)t;
    return -1;
}
static inline struct hostent *net_gethostbyname(const char *name) {
    (void)name;
    return 0;
}

#endif
