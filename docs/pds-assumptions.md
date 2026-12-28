# What Wolfram assumes of a PDS

The [spring 2027 roadmap](https://atproto.com/blog/atproto-roadmap-2027) (23 December 2026) says a baseline PDS interface needs to be specified, and names three things client apps lean on that a specification-compliant PDS may not do: default service proxying, read-after-write for some `app.bsky.*` endpoints, and the `app.bsky.*` preferences API.

There is no baseline yet, so nothing here is marked "baseline" or "optional". That marking waits for upstream ([#454](https://github.com/ewanc26/wolfram/issues/454)). This page lists what already depends on the three named behaviours. It was read from the source on 28 December 2026; nothing was run against a PDS that lacks them.

## Preferences (`app.bsky.actor.getPreferences` and `putPreferences`)

| Wolfram call | If the PDS does not have the API |
| --- | --- |
| `wf_agent_get_preferences`, `wf_agent_get_preferences_typed`, `wf_agent_get_actor_prefs_typed` | returns the error |
| `wf_agent_put_preferences`, `wf_agent_put_preferences_json`, `wf_agent_put_actor_prefs_typed` | returns the error |
| `wf_agent_get_saved_feeds` | returns the error |
| `wf_agent_moderate_init_opts`, `wf_agent_moderate_profile`, `wf_agent_moderate_post` | **carries on with default preferences**: no labelers, no muted words, none of the person's own settings |
| CLI `preferences` and `moderation` | follow the calls above |

The moderation row is documented behaviour (see `agent.h`): a failed fetch is not an error. A client that must tell the person their settings were not applied should fetch the preferences itself and build with `wf_mod_opts_from_json`.

Notification preferences (`app.bsky.notification.*`) and chat preferences are different APIs and are not part of this list.

## Default service proxying

A request with no `atproto-proxy` header leaves the PDS to decide where it goes. Wolfram sets the header itself in two places:

- the agent's `chat.bsky.*` helpers;
- the hosted OAuth node, for `chat.bsky.*`.

Every other call sends none unless you set one (`wf_xrpc_client_set_proxy`, `wf_agent_query_via`, `wf_agent_procedure_via`; see [service proxying](service-proxying.md)). So these rely on the PDS's default:

- the `app.bsky.*` helpers that the PDS does not answer itself: feeds, profiles, search, graph, notifications, video;
- the `tools.ozone.*` helpers;
- `com.atproto.moderation.createReport`, where which moderation service receives the report is the PDS's choice.

## Read-after-write

No Wolfram helper writes a record and then reads it back through an `app.bsky.*` view, and nothing reads the repo revision header. The dependency is in the caller: a client that posts and at once fetches the thread or its own feed may not see the post on a PDS or AppView that does not merge recent writes. Cobalt, Indigo and Murmur were not checked for this.

## When a method is missing

A server that does not implement a method normally answers 501 `MethodNotImplemented`. `wf_failure_classify` calls that `WF_FAIL_NO_ENDPOINT`, which is not retried. After an agent call, pass the status:

```c
wf_status st = wf_agent_get_preferences(agent, &json);
wf_failure_kind k = wf_failure_classify(st,
        wf_xrpc_last_http_status(wf_agent_get_xrpc_client(agent)), NULL);
```

Not every server says so this way. Some answer 400 `InvalidRequest` with "No service configured for …" in the message; that is `other`, because the classifier does not read messages. See [failure kinds](failure.md).
