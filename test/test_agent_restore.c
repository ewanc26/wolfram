/* wf_agent_restore: argument checks. The restore path itself (no refresh unless
 * the access token is refused) is covered by test_session's restore cases. */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include <wolfram/agent.h>
#include <wolfram/session.h>

int main(void) {
    wf_agent *agent = wf_agent_new("https://pds.example.test");
    wf_session_data data;
    memset(&data, 0, sizeof data);

    assert(agent != NULL);
    assert(wf_agent_restore(NULL, &data) == WF_ERR_INVALID_ARG);
    assert(wf_agent_restore(agent, NULL) == WF_ERR_INVALID_ARG);

    wf_agent_free(agent);
    printf("test_agent_restore: ok\n");
    return 0;
}
