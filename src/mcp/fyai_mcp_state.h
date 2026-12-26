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
struct fyai_event_age;
struct fyai_link;
struct fyai_loop;
struct fyai_mcp_host;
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
 * Conversation event sink callback. Delivers an event routed to conversation
 * @branch (forked from @from, or the current branch if NULL) with model prompt
 * @text, acknowledgement callback @ack(@ackdata, ok), and age limits @age (-1
 * fields defer to configuration).
 *
 * Returns 0 on acceptance (takes ownership of @text and @ackdata), -1 on
 * failure (invokes @ack(@ackdata, false) so the source retries), or 1 if no
 * project server backs the conversation (takes neither; caller wakes the
 * session).
 */
typedef int (*fyai_mcp_conv_sink_fn)(void *data, const char *source,
				     const char *id, const char *branch,
				     const char *from,
				     char *text, void (*ack)(void *, bool),
				     void *ackdata,
				     const struct fyai_event_age *age);

struct fyai_mcp {
	/* Dependencies. */
	struct fyai_loop *loop;
	struct fyai_cred *cred;
	struct fyai_transient *transient;
	struct fyai_cfg *cfg;
	struct fyai_arena *arena;
	struct fyai_link *link;
	struct fyai_diag *diag;
	/* What the host does for the client; see fyai_mcp_host_ops.h. */
	const struct fyai_mcp_host *host;
	void *host_data;

	struct fyai_mcp_ctx *conns;	/* the connections, newest first */
	fy_generic tools;
	/* Names activated from a large MCP catalogue for this invocation. */
	fy_generic active_tools;
	bool stopping;
	/* The invocation added servers: MCP is on whatever the configuration says. */
	bool invocation;
	/* Conversation route sink; NULL wakes the session directly. */
	fyai_mcp_conv_sink_fn conv_sink;
	void *conv_sink_data;
	/* Called when an attached source has discovered its tools. */
	void (*source_ready)(void *data, const char *name);
	void *source_ready_data;
};

void fyai_mcp_state_init(struct fyai_mcp *mcp, struct fyai_loop *loop,
			 struct fyai_cred *cred, struct fyai_transient *transient,
			 struct fyai_cfg *cfg, struct fyai_arena *arena,
			 struct fyai_link *link, struct fyai_diag *diag);
/* The connections to the servers belong to the parent. */
void fyai_mcp_state_abandon(struct fyai_mcp *mcp);

#endif
