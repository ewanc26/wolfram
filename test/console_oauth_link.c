/*
 * console_oauth_link.c -- proves the OAuth client and the streaming blob
 * download link on a console.
 *
 * A static archive hides an undefined symbol until something links against it,
 * and console builds have no test runner. This program is only ever linked:
 * it takes the address of each entry point and is not meant to be run.
 */

#include "wolfram/agent.h"
#include "wolfram/auth_client.h"
#include "wolfram/oauth.h"
#include "wolfram/sync.h"

#ifdef __WIIU__
#include "wolfram/wiiu.h"
#endif

#include <stdio.h>

int main(void) {
    static const void *const volatile entry_points[] = {
#ifdef __WIIU__
        (const void *)&wf_wiiu_apply_xrpc_tls_rng,
#endif
        (const void *)&wf_oauth_signin_begin,
        (const void *)&wf_oauth_scope_allows,
        (const void *)&wf_oauth_signin_complete,
        (const void *)&wf_oauth_signout,
        (const void *)&wf_oauth_match_code,
        (const void *)&wf_oauth_typed_code_check,
        (const void *)&wf_oauth_relay_answer_wipe,
        (const void *)&wf_oauth_relay_answer_params,
        (const void *)&wf_oauth_relay_build_take,
        (const void *)&wf_oauth_relay_parse_take,
        (const void *)&wf_oauth_relay_take,
        (const void *)&wf_oauth_relay_wait,
        (const void *)&wf_auth_client_set_persist,
        (const void *)&wf_oauth_discover,
        (const void *)&wf_oauth_client_metadata_get,
        (const void *)&wf_oauth_authorization_begin,
        (const void *)&wf_oauth_authorization_complete,
        (const void *)&wf_oauth_callback_validate,
        (const void *)&wf_oauth_session_refresh,
        (const void *)&wf_oauth_session_state_serialize,
        (const void *)&wf_oauth_session_state_parse,
        (const void *)&wf_oauth_revoke,
        (const void *)&wf_oauth_dpop_key_generate,
        (const void *)&wf_oauth_dpop_proof_create,
        (const void *)&wf_auth_client_new,
        (const void *)&wf_agent_set_oauth,
        (const void *)&wf_auth_client_query,
        (const void *)&wf_auth_client_procedure,
        (const void *)&wf_blob_download_new,
        (const void *)&wf_blob_download_run,
        (const void *)&wf_blob_download_free,
        (const void *)&wf_sync_get_blob_to_file,
    };
    /* Each entry is read, or the linker drops the table and checks nothing. */
    for (size_t i = 0; i < sizeof(entry_points) / sizeof(entry_points[0]); i++)
        printf("%p\n", entry_points[i]);
    return 0;
}
