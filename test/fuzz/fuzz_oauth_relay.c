/*
 * fuzz_oauth_relay.c — a takeCallback reply (wf_oauth_relay_parse_take), and
 * the same bytes as a typed code (wf_oauth_typed_code_check).
 */

#include <string.h>

#include "fuzz.h"
#include "wolfram/oauth/relay.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    wf_oauth_relay_answer answer;
    char code[WF_OAUTH_RELAY_CODE_MAX];
    char *text;

    if (wf_oauth_relay_parse_take((const char *)data, size, &answer) != WF_OK)
        wf_fuzz_check(!answer.code[0] && !answer.issuer[0] && !answer.error[0]);
    else if (answer.state == WF_OAUTH_RELAY_COMPLETE)
        wf_fuzz_check(answer.issuer[0] && !answer.code[0] != !answer.error[0]);
    else
        wf_fuzz_check(!answer.code[0] && !answer.error[0]);
    wf_fuzz_check(memchr(answer.code, 0, sizeof(answer.code)) != NULL);
    wf_fuzz_check(memchr(answer.issuer, 0, sizeof(answer.issuer)) != NULL);

    text = malloc(size + 1);
    if (!text) return 0;
    if (size) memcpy(text, data, size);
    text[size] = '\0';
    if (wf_oauth_typed_code_check(
            text, "c29tZS1yYW5kb20tc3RhdGUtdmFsdWUtZm9yLXRlc3Rz",
            "https://pds.example.com", code, sizeof(code)) != WF_OK)
        wf_fuzz_check(!code[0]);
    free(text);
    return 0;
}
