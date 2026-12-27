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
#include <libfyaml/libfyaml-util.h>

struct fyai_diag;
struct fyai_loop;
struct fyai_mcp_host;
struct fyai_mcp_ctx;
struct fyai_transient;

/*
 * The connections to the MCP servers and what they offer: the head of the
 * list of connections, the tool catalogue folded from them and the names
 * activated from a large catalogue. The component stands on the loop for its
 * sources and on the transient builder for the values of one call; the host
 * gives it the rest.
 */
struct fyai_mcp {
	/* Dependencies. */
	struct fyai_loop *loop;
	struct fyai_transient *transient;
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
	/* Called when an attached source has discovered its tools. */
	void (*source_ready)(void *data, const char *name);
	void *source_ready_data;
};

void fyai_mcp_state_init(struct fyai_mcp *mcp, struct fyai_loop *loop,
			 struct fyai_transient *transient,
			 struct fyai_diag *diag)
	FY_EXPORT;
/* The connections to the servers belong to the parent. */
void fyai_mcp_state_abandon(struct fyai_mcp *mcp)
	FY_EXPORT;

#endif
