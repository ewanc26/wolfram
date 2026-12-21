/* colibri_host.c -- wolfram/colibri_host.h. Pure; builds on every target. */

#include "wolfram/colibri_host.h"

#include <cJSON.h>

#include <stdio.h>
#include <string.h>

wf_colibri_host_mode wf_colibri_parse_host_mode(const char *json, size_t len) {
    if (!json) return WF_COLIBRI_HOST_UNKNOWN;
    cJSON *root = cJSON_ParseWithLength(json, len);
    wf_colibri_host_mode out = WF_COLIBRI_HOST_UNKNOWN;
    if (root && cJSON_IsObject(root)) {
        const cJSON *mode = cJSON_GetObjectItemCaseSensitive(root, "mode");
        if (cJSON_IsString(mode) && mode->valuestring) {
            if (strcmp(mode->valuestring, "native") == 0)
                out = WF_COLIBRI_HOST_NATIVE;
            else if (strcmp(mode->valuestring, "polyfill") == 0)
                out = WF_COLIBRI_HOST_POLYFILL;
            else if (strcmp(mode->valuestring, "migrating") == 0)
                out = WF_COLIBRI_HOST_MIGRATING;
        }
    }
    cJSON_Delete(root);
    return out;
}

bool wf_colibri_write_via_pds(wf_colibri_host_mode mode) {
    return mode != WF_COLIBRI_HOST_POLYFILL &&
           mode != WF_COLIBRI_HOST_MIGRATING;
}

bool wf_colibri_host_mismatch(const char *error, long http_status) {
    if (http_status == 501) return true;
    return error && (strcmp(error, "RepoNotHosted") == 0 ||
                     strcmp(error, "MethodNotImplemented") == 0 ||
                     strcmp(error, "SpacesUnsupported") == 0);
}

bool wf_colibri_space_unserved(const char *error, const char *message) {
    static const char PREFIX[] = "No service configured for com.atproto.space.";
    return error && message && strcmp(error, "InvalidRequest") == 0 &&
           strncmp(message, PREFIX, sizeof(PREFIX) - 1) == 0;
}

#define WF_SPACE_PREFIX "at:space/"
#define WF_LEGACY_PREFIX "at://"

bool wf_colibri_canonical_space(const char *in, char *out, size_t cap) {
    if (!out || cap == 0) return false;
    out[0] = '\0';
    if (!in) return true;

    const size_t lp = strlen(WF_LEGACY_PREFIX);
    if (strncmp(in, WF_LEGACY_PREFIX, lp) == 0) {
        const char *authority = in + lp;
        const char *slash = strchr(authority, '/');
        if (slash && slash > authority && strncmp(slash, "/space/", 7) == 0) {
            const char *rest = slash + 7;
            int segments = 1;
            int empty = (rest[0] == '\0' || rest[0] == '/');
            for (const char *p = rest; *p; p++) {
                if (*p == '/') {
                    segments++;
                    if (p[1] == '\0' || p[1] == '/') empty = 1;
                }
            }
            if (!empty && (segments == 2 || segments == 5)) {
                const int n =
                    snprintf(out, cap, "%s%.*s/%s", WF_SPACE_PREFIX,
                             (int)(slash - authority), authority, rest);
                return n >= 0 && (size_t)n < cap;
            }
        }
    }

    const size_t n = strlen(in);
    if (n >= cap) return false;
    memcpy(out, in, n + 1);
    return true;
}
