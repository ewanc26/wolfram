/*
 * Moving a verified download into place where rename() will not replace a
 * file, as on Windows and the consoles. The rename is passed in so that hosts
 * whose own does replace can test this.
 */
#ifndef WOLFRAM_REPO_BLOB_REPLACE_H
#define WOLFRAM_REPO_BLOB_REPLACE_H

#include "wolfram/xrpc.h"

#include <stdio.h>

/*
 * Move `part` to `path` with `move`, removing an existing file first if need
 * be. `keep` is set when `part` then holds the only copy left.
 */
static inline wf_status wf_blob_replace(const char *part, const char *path,
                                        int (*move)(const char *, const char *),
                                        int *keep) {
    if (move(part, path) == 0) return WF_OK;
    /* "r+b" opens only a file, so a directory is never removed. */
    FILE *old = fopen(path, "r+b");
    if (old) {
        fclose(old);
        if (remove(path) == 0) {
            if (move(part, path) == 0) return WF_OK;
            *keep = 1;
        }
    }
    return WF_ERR_STATE;
}

#endif
