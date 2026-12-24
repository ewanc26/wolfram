#ifndef WOLFRAM_OAUTH_NODE_INTERNAL_H
#define WOLFRAM_OAUTH_NODE_INTERNAL_H

#include "wolfram/oauth_node.h"
#include "wolfram/xrpc.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Offline-test seam: install a transport handler on every outbound client the
 * node creates, so tests can drive the full OAuth flow without network I/O.
 * Production code must never install a handler. */
void wf_oauth_node_test_handler(wf_oauth_node *node, wf_xrpc_handler_fn fn,
                                void *userdata);

#ifdef __cplusplus
}
#endif

#endif /* WOLFRAM_OAUTH_NODE_INTERNAL_H */
