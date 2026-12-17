/* The protocol's global label definitions make a subscribed labeler's !hide
 * label act: a filter and a blur in the content list. Without them
 * wf_mod_add_label finds no definition and ignores the label
 * (wf_mod_global_label_defs). The wiring into wf_agent_moderate_init_opts is
 * covered by atmosphere-desktop's notification tests. */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include <wolfram/moderation.h>

int main(void) {
    wf_mod_opts opts;
    wf_mod_labeler_pref lp;
    wf_mod_label label;
    wf_mod_subject_post subj;
    wf_mod_decision d;
    wf_mod_ui ui;

    memset(&opts, 0, sizeof opts);
    assert(wf_mod_global_label_defs(&opts.label_defs, &opts.label_def_count) ==
           WF_OK);
    memset(&lp, 0, sizeof lp);
    lp.did = (char *)"did:plc:lab";
    opts.prefs.labelers = &lp;
    opts.prefs.labeler_count = 1;

    memset(&label, 0, sizeof label);
    label.src = (char *)"did:plc:lab";
    label.uri = (char *)"did:plc:author";
    label.val = (char *)"!hide";
    label.cts = (char *)"2026-12-15T09:00:00Z";

    memset(&subj, 0, sizeof subj);
    subj.uri = "";
    subj.author.did = (char *)"did:plc:author";
    subj.author.handle = (char *)"bob.test";
    subj.author.labels = &label;
    subj.author.label_count = 1;

    memset(&d, 0, sizeof d);
    assert(wf_mod_decide_notification(&d, &subj, &opts) == WF_OK);
    memset(&ui, 0, sizeof ui);
    assert(wf_mod_decision_ui(&d, WF_MOD_CTX_CONTENT_LIST, &ui) == WF_OK);
    assert(ui.filter_count > 0);
    assert(ui.blur_count > 0);
    wf_mod_ui_free(&ui);
    wf_mod_decision_free(&d);
    wf_mod_label_defs_free(opts.label_defs, opts.label_def_count);

    printf("test_moderation_global_defs: ok\n");
    return 0;
}
