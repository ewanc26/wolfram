/*
 * fuzz_mod_opts.c — cached moderation replies: the preferences, a NUL, then
 * one labeler's record, which is offered for every labeler the input names.
 */

#include <stdlib.h>
#include <string.h>

#include "fuzz.h"
#include "wolfram/moderation.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    char *copy = malloc(size + 2);
    if (!copy) return 0;
    if (size) memcpy(copy, data, size);
    copy[size] = copy[size + 1] = '\0';
    const char *record = copy + strlen(copy) + 1;

    /* A failed parse leaves prefs zeroed, so the free below is always right. */
    wf_mod_prefs prefs = {0};
    const char *did = NULL;
    if (wf_mod_prefs_from_json(&prefs, copy) == WF_OK && prefs.labeler_count)
        did = prefs.labelers[0].did;

    wf_mod_labeler_record records[] = {{did, record}};
    wf_mod_opts opts;
    if (wf_mod_opts_from_json(&opts, NULL, copy, records, 1) == WF_OK)
        wf_mod_opts_free(&opts);

    wf_mod_prefs_free(&prefs);
    free(copy);
    return 0;
}
