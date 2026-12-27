/*
 * fyai_mcp_server_test.c - tests for the server side of MCP
 *
 * SPDX-License-Identifier: MIT
 */

#include <stdio.h>
#include <string.h>

#include <libfyaml.h>

#include "fyai_mcp_proto.h"
#include "fyai_mcp_server.h"
#include "fyai_test.h"
#include "fyai_test_registry.h"

FYAI_TEST_ENTRY(mcp_server, legacy, mcp_server_legacy)
FYAI_TEST_ENTRY(mcp_server, modern, mcp_server_modern)
FYAI_TEST_ENTRY(mcp_server, deferred, mcp_server_deferred)

static fy_generic srv_tools(void *data, struct fy_generic_builder *gb)
{
	(void)data;
	return fy_sequence(gb, fy_mapping(gb, "name", "echo"));
}

static fy_generic srv_call(void *data, struct fy_generic_builder *gb,
			   fy_generic id, fy_generic params,
			   bool *is_error, bool *deferred)
{
	const char *name = fy_get(params, "name", "");
	fy_generic part, content;

	(void)data;
	(void)id;
	if (!strcmp(name, "later")) {
		*deferred = true;
		return fy_invalid;
	}
	if (strcmp(name, "echo")) {
		*is_error = true;
		return fy_mapping(gb, "code", -32602LL, "message", "no tool");
	}
	part = fy_mapping(gb, "type", "text", "text", "ok");
	content = fy_sequence(gb, part);
	return fy_mapping(gb, "content", content);
}

/* The server copies the operations. */
static struct fyai_mcp_server *create_server(const char *instructions)
{
	const struct fyai_mcp_server_ops ops = {
		.tools_list = srv_tools,
		.tools_call = srv_call,
	};

	return fyai_mcp_server_create("fyai", "1", instructions, &ops, NULL);
}

static struct fy_generic_builder *new_gb(void)
{
	struct fy_generic_builder_cfg cfg = {
		.flags = FYGBCF_SCHEMA_AUTO | FYGBCF_SCOPE_LEADER,
	};

	return fy_generic_builder_create(&cfg);
}

static fy_generic request(struct fy_generic_builder *gb, long long id,
			  const char *method, fy_generic params)
{
	return fy_mapping(gb, "jsonrpc", "2.0", "id", id, "method", method,
			  "params", params);
}

static fy_generic modern_params(struct fy_generic_builder *gb, const char *v,
				fy_generic extra)
{
	fy_generic p = fy_is_valid(extra) ? extra : fy_map_empty;

	return fy_assoc(gb, p, "_meta",
			fy_mapping(gb, FYMCP_META_VERSION, v));
}

int mcp_server_legacy(void)
{
	struct fy_generic_builder *gb = new_gb();
	struct fyai_mcp_server *srv;
	fy_generic r;

	FYAI_TCHECK(gb);
	srv = create_server("be kind");
	FYAI_TCHECK(srv);

	r = fyai_mcp_server_handle(srv, gb, request(gb, 1, "initialize",
		fy_mapping(gb, "protocolVersion", "2025-06-18")));
	FYAI_TCHECK(fy_equal(fy_get(fy_get(r, "result"), "protocolVersion"),
			     fy_value(gb, "2025-06-18")));
	FYAI_TCHECK(!strcmp(fy_get(fy_get(r, "result"), "instructions", ""),
			    "be kind"));
	FYAI_TCHECK(fy_is_invalid(fy_get(fy_get(r, "result"), "resultType",
					 fy_invalid)));

	/* A version that we do not speak gets the newest legacy one. */
	r = fyai_mcp_server_handle(srv, gb, request(gb, 2, "initialize",
		fy_mapping(gb, "protocolVersion", "1999-01-01")));
	FYAI_TCHECK(!strcmp(fy_get(fy_get(r, "result"), "protocolVersion", ""),
			    FYMCP_VERSION_LEGACY));

	r = fyai_mcp_server_handle(srv, gb, fy_mapping(gb, "jsonrpc", "2.0",
		"method", "notifications/initialized"));
	FYAI_TCHECK(fy_is_invalid(r));

	r = fyai_mcp_server_handle(srv, gb, request(gb, 3, "ping", fy_map_empty));
	FYAI_TCHECK(fy_is_mapping(fy_get(r, "result")));
	r = fyai_mcp_server_handle(srv, gb, request(gb, 4, "tools/list",
						    fy_map_empty));
	FYAI_TCHECK(fy_len(fy_get(fy_get(r, "result"), "tools")) == 1);
	r = fyai_mcp_server_handle(srv, gb, request(gb, 5, "tools/call",
		fy_mapping(gb, "name", "echo")));
	FYAI_TCHECK(fy_is_valid(fy_get(fy_get(r, "result"), "content",
				       fy_invalid)));
	r = fyai_mcp_server_handle(srv, gb, request(gb, 6, "tools/call",
		fy_mapping(gb, "name", "nope")));
	FYAI_TCHECK(fy_get(fy_get(r, "error"), "code", 0LL) == -32602);
	r = fyai_mcp_server_handle(srv, gb, request(gb, 7, "resources/list",
						    fy_map_empty));
	FYAI_TCHECK(fy_get(fy_get(r, "error"), "code", 0LL) == -32601);

	fyai_mcp_server_destroy(srv);
	fy_generic_builder_destroy(gb);
	return 0;
}

int mcp_server_modern(void)
{
	struct fy_generic_builder *gb = new_gb();
	struct fyai_mcp_server *srv;
	fy_generic r, err;

	FYAI_TCHECK(gb);
	srv = create_server(NULL);
	FYAI_TCHECK(srv);

	/* server/discover needs no meta. */
	r = fyai_mcp_server_handle(srv, gb, request(gb, 1, "server/discover",
						    fy_map_empty));
	FYAI_TCHECK(!strcmp(fy_get(fy_get(r, "result"), "resultType", ""),
			    "complete"));
	FYAI_TCHECK(fy_len(fy_get(fy_get(r, "result"), "supportedVersions")) == 1);
	FYAI_TCHECK(fy_is_invalid(fy_get(fy_get(r, "result"), "instructions",
					 fy_invalid)));

	r = fyai_mcp_server_handle(srv, gb, request(gb, 2, "tools/list",
		modern_params(gb, FYMCP_VERSION_MODERN, fy_invalid)));
	FYAI_TCHECK(!strcmp(fy_get(fy_get(r, "result"), "resultType", ""),
			    "complete"));
	FYAI_TCHECK(fy_len(fy_get(fy_get(r, "result"), "tools")) == 1);

	r = fyai_mcp_server_handle(srv, gb, request(gb, 3, "tools/call",
		modern_params(gb, FYMCP_VERSION_MODERN,
			      fy_mapping(gb, "name", "echo"))));
	FYAI_TCHECK(!strcmp(fy_get(fy_get(r, "result"), "resultType", ""),
			    "complete"));

	/* An unknown version gets -32022 and the versions that we speak. */
	r = fyai_mcp_server_handle(srv, gb, request(gb, 4, "tools/list",
		modern_params(gb, "2099-01-01", fy_invalid)));
	err = fy_get(r, "error");
	FYAI_TCHECK(fy_get(err, "code", 0LL) == FYMCP_ERR_UNSUPPORTED_VERSION);
	FYAI_TCHECK(fy_len(fy_get(fy_get(err, "data"), "supported")) == 1);

	/* initialize does not exist in the modern era. */
	r = fyai_mcp_server_handle(srv, gb, request(gb, 5, "initialize",
		modern_params(gb, FYMCP_VERSION_MODERN, fy_invalid)));
	FYAI_TCHECK(fy_get(fy_get(r, "error"), "code", 0LL) == -32601);

	fyai_mcp_server_destroy(srv);
	fy_generic_builder_destroy(gb);
	return 0;
}

int mcp_server_deferred(void)
{
	struct fy_generic_builder *gb = new_gb();
	struct fyai_mcp_server *srv;
	fy_generic r;

	FYAI_TCHECK(gb);
	srv = create_server(NULL);
	FYAI_TCHECK(srv);

	/* A deferred call has no answer yet; the caller builds it later. */
	r = fyai_mcp_server_handle(srv, gb, request(gb, 9, "tools/call",
		fy_mapping(gb, "name", "later")));
	FYAI_TCHECK(fy_is_invalid(r));
	r = fyai_mcp_server_result(gb, fy_value(gb, 9LL),
				   fy_mapping(gb, "content", fy_sequence(gb)),
				   true);
	FYAI_TCHECK(fy_get(r, "id", 0LL) == 9);
	FYAI_TCHECK(!strcmp(fy_get(fy_get(r, "result"), "resultType", ""),
			    "complete"));

	fyai_mcp_server_destroy(srv);
	fy_generic_builder_destroy(gb);
	return 0;
}
