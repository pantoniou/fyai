/*
 * fyai_mcp_state.h - the MCP client component
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef FYAI_MCP_STATE_H
#define FYAI_MCP_STATE_H

#include <stdbool.h>

#include <libfyaml.h>
#include <libfyaml/libfyaml-generic.h>

struct fyai_arena;
struct fyai_cfg;
struct fyai_cred;
struct fyai_diag;
struct fyai_link;
struct fyai_loop;
struct fyai_mcp_ctx;
struct fyai_transient;

/*
 * The connections to the MCP servers and what they offer: the head of the
 * list of connections, the tool catalogue folded from them and the names
 * activated from a large catalogue. The component stands on the loop for its
 * sources, on the credential component for the login of a server and on the
 * transient builder for the values of one call. The owner is struct
 * fyai_app.
 */
/*
 * Where a session hands an event that a route sends to a
 * conversation: the source, the id of the event, the branch of the
 * conversation, the branch that a new conversation starts from (NULL: the
 * current one), the text for the model and its acknowledgement. It returns
 * 0 when it took @text and @ackdata. On failure it calls @ack(@ackdata,
 * false), so the source sends the event again, and returns -1. It returns 1,
 * and takes neither, when no project server runs the conversation: the
 * session wakes with the event.
 */
typedef int (*fyai_mcp_conv_sink_fn)(void *data, const char *source,
				     const char *id, const char *branch,
				     const char *from,
				     char *text, void (*ack)(void *, bool),
				     void *ackdata);

struct fyai_mcp {
	/* Dependencies. */
	struct fyai_loop *loop;
	struct fyai_cred *cred;
	struct fyai_transient *transient;
	struct fyai_cfg *cfg;
	struct fyai_arena *arena;
	struct fyai_link *link;
	struct fyai_diag *diag;

	struct fyai_mcp_ctx *conns;	/* the connections, newest first */
	fy_generic tools;
	/* Names activated from a large MCP catalogue for this invocation. */
	fy_generic active_tools;
	bool stopping;
	/* The invocation added servers: MCP is on whatever the configuration says. */
	bool invocation;
	/*
	 * The `servers` of the configuration as the last start read them, in the
	 * arena: the configuration of a worker is derived again after it
	 * started, and the entries of attached sources must outlive that.
	 */
	fy_generic servers;
	/* Takes the events of a conversation route; NULL wakes the session. */
	fyai_mcp_conv_sink_fn conv_sink;
	void *conv_sink_data;
};

void fyai_mcp_state_init(struct fyai_mcp *mcp, struct fyai_loop *loop,
			 struct fyai_cred *cred, struct fyai_transient *transient,
			 struct fyai_cfg *cfg, struct fyai_arena *arena,
			 struct fyai_link *link, struct fyai_diag *diag);
/* The connections to the servers belong to the parent. */
void fyai_mcp_state_abandon(struct fyai_mcp *mcp);

#endif
