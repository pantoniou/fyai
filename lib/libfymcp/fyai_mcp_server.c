/*
 * fyai_mcp_server.c - the server side of MCP
 *
 * SPDX-License-Identifier: MIT
 */

#include <stdlib.h>
#include <string.h>

#include "fyai_mcp_proto.h"
#include "fyai_mcp_server.h"

struct fyai_mcp_server {
	char *name;
	char *version;
	char *instructions;
	struct fyai_mcp_server_ops ops;
	void *data;
};

static const char *const server_modern[] = { FYMCP_VERSION_MODERN };

struct fyai_mcp_server *
fyai_mcp_server_create(const char *name, const char *version,
		       const char *instructions,
		       const struct fyai_mcp_server_ops *ops, void *data)
{
	struct fyai_mcp_server *srv;

	srv = calloc(1, sizeof(*srv));
	if (!srv)
		return NULL;
	srv->name = strdup(name);
	srv->version = strdup(version);
	srv->instructions = instructions ? strdup(instructions) : NULL;
	srv->ops = *ops;
	srv->data = data;
	if (!srv->name || !srv->version || (instructions && !srv->instructions)) {
		fyai_mcp_server_destroy(srv);
		return NULL;
	}
	return srv;
}

void fyai_mcp_server_destroy(struct fyai_mcp_server *srv)
{
	if (!srv)
		return;
	free(srv->name);
	free(srv->version);
	free(srv->instructions);
	free(srv);
}

fy_generic fyai_mcp_server_error(struct fy_generic_builder *gb, fy_generic id,
				 long long code, const char *message)
{
	return fy_mapping(gb, "jsonrpc", "2.0", "id", id,
			  "error", fy_mapping(gb, "code", code,
					      "message", message));
}

static fy_generic server_error_data(struct fy_generic_builder *gb,
				    fy_generic id, long long code,
				    const char *message, fy_generic data)
{
	return fy_mapping(gb, "jsonrpc", "2.0", "id", id,
			  "error", fy_mapping(gb, "code", code,
					      "message", message,
					      "data", data));
}

fy_generic fyai_mcp_server_result(struct fy_generic_builder *gb,
				  fy_generic id, fy_generic result,
				  bool modern)
{
	if (modern)
		result = fy_assoc(gb, result, "resultType", "complete");
	return fy_mapping(gb, "jsonrpc", "2.0", "id", id, "result", result);
}

static fy_generic server_info(struct fyai_mcp_server *srv,
			      struct fy_generic_builder *gb)
{
	return fy_mapping(gb, "name", srv->name, "version", srv->version);
}

static fy_generic server_capabilities(struct fyai_mcp_server *srv,
				      struct fy_generic_builder *gb)
{
	if (srv->ops.capabilities)
		return srv->ops.capabilities(srv->data, gb);
	return fy_mapping(gb, "tools", fy_map_empty);
}

/* The result of server/discover. */
static fy_generic server_discover(struct fyai_mcp_server *srv,
				  struct fy_generic_builder *gb)
{
	fy_generic r, meta;

	r = fy_mapping(gb, "supportedVersions",
		       fy_sequence(gb, server_modern[0]),
		       "capabilities", server_capabilities(srv, gb),
		       "serverInfo", server_info(srv, gb));
	meta = fy_mapping(gb, FYMCP_META_SERVER, server_info(srv, gb));
	r = fy_assoc(gb, r, "_meta", meta);
	if (srv->instructions)
		r = fy_assoc(gb, r, "instructions", srv->instructions);
	return r;
}

/* The result of initialize: the version of the client when we speak it. */
static fy_generic server_initialize(struct fyai_mcp_server *srv,
				    struct fy_generic_builder *gb,
				    fy_generic params)
{
	const char *version = fy_get(params, "protocolVersion", "");
	fy_generic r;

	if (!fymcp_legacy_version_supported(version))
		version = FYMCP_VERSION_LEGACY;
	r = fy_mapping(gb, "protocolVersion", version,
		       "capabilities", server_capabilities(srv, gb),
		       "serverInfo", server_info(srv, gb));
	if (srv->instructions)
		r = fy_assoc(gb, r, "instructions", srv->instructions);
	return r;
}

fy_generic fyai_mcp_server_handle(struct fyai_mcp_server *srv,
				  struct fy_generic_builder *gb,
				  fy_generic message)
{
	fy_generic id = fy_get(message, "id", fy_invalid);
	fy_generic params = fy_get(message, "params", fy_map_empty);
	fy_generic meta = fy_get(params, "_meta", fy_invalid);
	fy_generic version_v, result, tools;
	const char *method = fy_get(message, "method", "");
	const char *version;
	bool modern, is_error = false, deferred = false;

	/* A notification has no answer. */
	if (fy_is_invalid(id))
		return fy_invalid;

	version_v = fy_get(meta, FYMCP_META_VERSION, fy_invalid);
	modern = fy_is_valid(version_v);

	if (!strcmp(method, "server/discover"))
		return fyai_mcp_server_result(gb, id,
					      server_discover(srv, gb), true);
	if (modern) {
		version = fy_is_string(version_v) ? fy_castp(&version_v, "") : "";
		if (!fymcp_modern_version_supported(version))
			return server_error_data(gb, id,
				FYMCP_ERR_UNSUPPORTED_VERSION,
				"unsupported protocol version",
				fy_mapping(gb, "supported",
					   fy_sequence(gb, FYMCP_VERSION_MODERN)));
	}
	if (!strcmp(method, "initialize")) {
		if (modern)
			return fyai_mcp_server_error(gb, id, -32601LL,
				"initialize is not part of this revision");
		return fyai_mcp_server_result(gb, id,
					      server_initialize(srv, gb, params),
					      false);
	}
	if (!strcmp(method, "ping"))
		return fyai_mcp_server_result(gb, id, fy_map_empty, modern);
	if (!strcmp(method, "tools/list") && srv->ops.tools_list) {
		tools = srv->ops.tools_list(srv->data, gb);
		return fyai_mcp_server_result(gb, id,
				fy_mapping(gb, "tools", tools), modern);
	}
	if (!strcmp(method, "tools/call") && srv->ops.tools_call) {
		result = srv->ops.tools_call(srv->data, gb, id, params,
					     &is_error, &deferred);
		if (deferred)
			return fy_invalid;
		if (is_error)
			return fy_mapping(gb, "jsonrpc", "2.0", "id", id,
					  "error", result);
		return fyai_mcp_server_result(gb, id, result, modern);
	}
	if (srv->ops.request) {
		result = srv->ops.request(srv->data, gb, id, method, params,
					  &is_error, &deferred);
		if (deferred)
			return fy_invalid;
		if (is_error)
			return fy_mapping(gb, "jsonrpc", "2.0", "id", id,
					  "error", result);
		if (fy_is_valid(result))
			return fyai_mcp_server_result(gb, id, result, modern);
	}
	return fyai_mcp_server_error(gb, id, -32601LL,
		fy_sprintfa("unknown method '%s'", method));
}
