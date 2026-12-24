#ifndef WOLFRAM_MODERATION_INTERNAL_H
#define WOLFRAM_MODERATION_INTERNAL_H

/* The steps of building a wf_mod_opts, shared by wf_agent_moderate_init_opts
 * (which fetches) and wf_mod_opts_from_json (which does not). */

#include <stddef.h>

#include "wolfram/moderation.h"

/* Append the protocol's global label definitions to `out`. */
wf_status wf_mod_opts_add_global_defs(wf_mod_opts *out);

/* Append the definitions in one labeler's app.bsky.labeler.service record: a
 * getRecord reply or its `value`. A record that cannot be read adds nothing
 * and is not an error. */
wf_status wf_mod_opts_add_labeler_record(wf_mod_opts *out, const char *did,
                                         const char *record, size_t len);

#endif
