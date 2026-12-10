# Vendored lexicon corpus

This tree is the atproto lexicon corpus vendored verbatim from
[bluesky-social/atproto](https://github.com/bluesky-social/atproto) (MIT /
Apache-2.0): the top-level `lexicons/` plus the corpus packages
(`packages/api`, `packages/bsky`, `packages/ozone`, `packages/pds`).
Test-fixture packages (`packages/lex`, `*-example`) are not vendored.

Since the Spaces merge, upstream's package trees hold symlinks into
`lexicons-overrides/`. Vendoring must follow them and copy the target's
contents; the top-level `lexicons/` still wins on duplicate NSIDs.

## Colibri

`social/colibri/` is vendored from [colibri-social/api](https://github.com/colibri-social/api)
at commit `ca427b58fbe3f5c8a806d6b22188d6757b166021` (`packages/lexicons/lexicons`),
under the MIT licence copied alongside it as `social/colibri/LICENSE`. They are
Colibri's `social.colibri.beta.*` lexicons, which Murmur reads and writes through
Wolfram. They are not part of the atproto upstream, so `tools/lexicon-drift.sh`
leaves them out of the comparison. Re-vendor from that repository in a deliberate PR; do not
hand-edit them.

## Staying current

`tools/lexicon-drift.sh` diffs this tree against upstream at the pinned ref
recorded at the top of that script and lists added / removed / changed NSIDs.
The `lexicon drift (advisory)` CI job runs it on every push and is
`continue-on-error`, so drift shows up without blocking merges.

When you vendor new upstream lexicons or bump the pinned ref, do it in a
deliberate PR and say so in the commit message. Do not hand-edit vendored
files; re-vendor from upstream instead.

At runtime, look a document up by NSID with `wf_lexicon_resolve` /
`wf_lexicon_registry_document` (see `docs/validate.md`).
