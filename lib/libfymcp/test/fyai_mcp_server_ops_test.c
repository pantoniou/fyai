/*
 * fyai_mcp_server_ops_test.c - tests of the optional operations of a server
 *
 * Copyright (c) 2026 Pantelis Antoniou
 * SPDX-License-Identifier: MIT
 */

#include <stdio.h>
#include <string.h>

#include <libfyaml.h>

#include "fyai_mcp_proto.h"
#include "fyai_mcp_server.h"
#include "fyai_test.h"
#include "fyai_test_registry.h"

FYAI_TEST_ENTRY(mcp_server_ops, request, mcp_server_ops_request)
FYAI_TEST_ENTRY(mcp_server_ops, bare, mcp_server_ops_bare)

static fy_generic ops_capabilities(void *data, struct fy_generic_builder *gb)
{
	int *asked = data;

	(*asked)++;
	return fy_mapping(gb, "prompts", fy_map_empty);
}

static fy_generic ops_request(void *data, struct fy_generic_builder *gb,
			      fy_generic id, const char *method,
			      fy_generic params, bool *is_error, bool *deferred)
{
	(void)data; (void)id;
	if (!strcmp(method, "x/later")) {
		*deferred = true;
		return fy_invalid;
	}
	if (!strcmp(method, "x/bad")) {
		*is_error = true;
		return fy_mapping(gb, "code", -5LL, "message", "bad");
	}
	if (!strcmp(method, "x/echo"))
		return fy_mapping(gb, "got", fy_get(params, "v", ""));
	return fy_invalid;
}

static struct fy_generic_builder *new_gb(void)
{
	struct fy_generic_builder_cfg cfg = {
		.flags = FYGBCF_SCHEMA_AUTO | FYGBCF_SCOPE_LEADER,
	};
	struct fy_generic_builder *gb = fy_generic_builder_create(&cfg);

	FYAI_TCHECK(gb);
	return gb;
}

static fy_generic handle(struct fyai_mcp_server *srv,
			 struct fy_generic_builder *gb, const char *method,
			 fy_generic params)
{
	return fyai_mcp_server_handle(srv, gb, fy_mapping(gb, "jsonrpc", "2.0",
		"id", 1, "method", method, "params", params));
}

static long long code_of(fy_generic answer)
{
	return fy_get(fy_get(answer, "error"), "code", 0LL);
}

int mcp_server_ops_request(void)
{
	struct fy_generic_builder *gb = new_gb();
	int asked = 0;
	const struct fyai_mcp_server_ops ops = {
		.capabilities = ops_capabilities,
		.request = ops_request,
	};
	struct fyai_mcp_server *srv;
	fy_generic r, meta, result;

	srv = fyai_mcp_server_create("n", "2", "read me", &ops, &asked);
	FYAI_TCHECK(srv);
	r = handle(srv, gb, "server/discover", fy_map_empty);
	result = fy_get(r, "result");
	FYAI_TCHECK(fy_is_valid(fy_get(fy_get(result, "capabilities"),
				       "prompts", fy_invalid)));
	FYAI_TCHECK(!strcmp(fy_get(result, "instructions", ""), "read me"));
	FYAI_TCHECK(!strcmp(fy_get(fy_get(result, "serverInfo"), "name", ""),
			    "n"));
	meta = fy_get(fy_get(result, "_meta"), FYMCP_META_SERVER);
	FYAI_TCHECK(!strcmp(fy_get(meta, "version", ""), "2"));
	r = handle(srv, gb, "initialize", fy_map_empty);
	FYAI_TCHECK(asked == 2);

	r = handle(srv, gb, "x/echo", fy_mapping(gb, "v", "a"));
	FYAI_TCHECK(!strcmp(fy_get(fy_get(r, "result"), "got", ""), "a"));
	r = handle(srv, gb, "x/bad", fy_map_empty);
	FYAI_TCHECK(code_of(r) == -5 && fy_get(r, "id", 0LL) == 1);
	r = handle(srv, gb, "x/later", fy_map_empty);
	FYAI_TCHECK(fy_is_invalid(r));
	r = handle(srv, gb, "x/none", fy_map_empty);
	FYAI_TCHECK(code_of(r) == -32601);
	FYAI_TCHECK(strstr(fy_get(fy_get(r, "error"), "message", ""),
			   "x/none"));
	/* A server with no tools operations has no tools methods. */
	FYAI_TCHECK(code_of(handle(srv, gb, "tools/list", fy_map_empty)) ==
		    -32601);
	FYAI_TCHECK(code_of(handle(srv, gb, "tools/call", fy_map_empty)) ==
		    -32601);

	/* A version that is no string is not one that is spoken. */
	r = handle(srv, gb, "ping", fy_mapping(gb, "_meta",
		fy_mapping(gb, FYMCP_META_VERSION, 3)));
	FYAI_TCHECK(code_of(r) == FYMCP_ERR_UNSUPPORTED_VERSION);
	r = fyai_mcp_server_error(gb, fy_value(gb, "s"), -1, "m");
	FYAI_TCHECK(!strcmp(fy_get(r, "id", ""), "s") && code_of(r) == -1);

	fyai_mcp_server_destroy(srv);
	fy_generic_builder_destroy(gb);
	return 0;
}

/* With no operations a server still answers discover and ping. */
int mcp_server_ops_bare(void)
{
	struct fy_generic_builder *gb = new_gb();
	const struct fyai_mcp_server_ops ops = { 0 };
	struct fyai_mcp_server *srv;
	fy_generic r;

	srv = fyai_mcp_server_create("n", "1", NULL, &ops, NULL);
	FYAI_TCHECK(srv);
	r = handle(srv, gb, "server/discover", fy_map_empty);
	FYAI_TCHECK(fy_is_valid(fy_get(fy_get(fy_get(r, "result"),
		"capabilities"), "tools", fy_invalid)));
	r = handle(srv, gb, "ping", fy_map_empty);
	FYAI_TCHECK(fy_is_mapping(fy_get(r, "result")));
	FYAI_TCHECK(code_of(handle(srv, gb, "x/echo", fy_map_empty)) == -32601);
	fyai_mcp_server_destroy(srv);
	fyai_mcp_server_destroy(NULL);
	fy_generic_builder_destroy(gb);
	return 0;
}
