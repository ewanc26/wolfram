/*
 * fuzz_oauth_scope.c — a granted scope from a token reply against a required
 * one (wf_oauth_scope_allows), split at the first newline.
 */

#include <string.h>

#include "fuzz.h"
#include "wolfram/oauth/scope.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    char *granted = malloc(size + 1), *required;
    int allowed = 0;
    if (!granted) return 0;
    if (size) memcpy(granted, data, size);
    granted[size] = '\0';
    required = strchr(granted, '\n');
    if (required) *required++ = '\0';
    if (wf_oauth_scope_allows(granted, required ? required : granted,
                              "did:plc:alice", &allowed) != WF_OK)
        wf_fuzz_check(!allowed);
    free(granted);
    return 0;
}
