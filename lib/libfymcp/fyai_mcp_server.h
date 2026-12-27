/*
 * fyai_mcp_server.h - the server side of MCP
 *
 * One transport-free implementation for every MCP server in fyai. It
 * answers a legacy client (initialize) and a modern client (server/discover
 * and the _meta of each request). The caller frames the messages.
 * doc/mcp-modern-plan.md, section 13.1.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef FYAI_MCP_SERVER_H
#define FYAI_MCP_SERVER_H

#include <stdbool.h>
#include <libfyaml.h>
#include <libfyaml/libfyaml-generic.h>
#include <libfyaml/libfyaml-util.h>

struct fyai_mcp_server;

struct fyai_mcp_server_ops {
	/* The tools of the server, a sequence. */
	fy_generic (*tools_list)(void *data, struct fy_generic_builder *gb);
	/*
	 * Run a tools/call. Return the result mapping, or an error mapping
	 * {code, message} with *is_error set. Set *deferred and return
	 * fy_invalid when the caller answers later.
	 */
	fy_generic (*tools_call)(void *data, struct fy_generic_builder *gb,
				 fy_generic id, fy_generic params,
				 bool *is_error, bool *deferred);
	/* Optional: the capabilities, instead of tools alone. */
	fy_generic (*capabilities)(void *data, struct fy_generic_builder *gb);
	/*
	 * Optional: any other method, with the returns of @tools_call. Return
	 * fy_invalid without *deferred for a method that the server does not
	 * have.
	 */
	fy_generic (*request)(void *data, struct fy_generic_builder *gb,
			      fy_generic id, const char *method,
			      fy_generic params, bool *is_error,
			      bool *deferred);
};

/* Create a server. @name, @version and @instructions are copied. */
struct fyai_mcp_server *
fyai_mcp_server_create(const char *name, const char *version,
		       const char *instructions,
		       const struct fyai_mcp_server_ops *ops, void *data)
	FY_EXPORT;
void fyai_mcp_server_destroy(struct fyai_mcp_server *srv)
	FY_EXPORT;

/*
 * Handle one message. Returns the answer, built in @gb, or fy_invalid when
 * there is none: a notification, or a call that the caller answers later.
 */
fy_generic fyai_mcp_server_handle(struct fyai_mcp_server *srv,
				  struct fy_generic_builder *gb,
				  fy_generic message)
	FY_EXPORT;

/* Build the answer to a deferred call; @id is the id of the request. */
fy_generic fyai_mcp_server_result(struct fy_generic_builder *gb,
				  fy_generic id, fy_generic result,
				  bool modern)
	FY_EXPORT;
fy_generic fyai_mcp_server_error(struct fy_generic_builder *gb, fy_generic id,
				 long long code, const char *message)
	FY_EXPORT;

#endif
