/* The TLS protocol floor for every libcurl handle that opens a connection.
 *
 * Without a floor, libcurl and the TLS library choose the lowest version
 * they support, which on the console builds includes TLS 1.1. Every handle
 * that can reach a server sets its floor through this one function, so the
 * floor is in one place. TLS 1.3 is not forced: libcurl negotiates it when
 * the TLS library supports it. */
#ifndef WOLFRAM_TRANSPORT_TLS_FLOOR_H
#define WOLFRAM_TRANSPORT_TLS_FLOOR_H

#include <curl/curl.h>

static inline void wf_curl_set_tls_floor(CURL *curl) {
    /* CURL_SSLVERSION_TLSv1_2 is a minimum, not an exact version. */
    curl_easy_setopt(curl, CURLOPT_SSLVERSION, CURL_SSLVERSION_TLSv1_2);
}

#endif
