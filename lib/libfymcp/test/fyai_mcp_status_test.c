/*
 * fyai_mcp_status_test.c - tests of the rows, the lists and the tool catalogue
 *
 * Copyright (c) 2026 Pantelis Antoniou
 * SPDX-License-Identifier: MIT
 */

#include "fyai_mcp_wire_test.h"
#include "fyai_test_registry.h"

FYAI_TEST_ENTRY(mcp_status, rows, mcp_status_rows)
FYAI_TEST_ENTRY(mcp_status, failed, mcp_status_failed)
FYAI_TEST_ENTRY(mcp_status, auth, mcp_status_auth)
FYAI_TEST_ENTRY(mcp_status, tools_data, mcp_status_tools_data)
FYAI_TEST_ENTRY(mcp_status, start, mcp_status_start)
FYAI_TEST_ENTRY(mcp_catalog, activate, mcp_catalog_activate)
FYAI_TEST_ENTRY(mcp_catalog, relist, mcp_catalog_relist)
FYAI_TEST_ENTRY(mcp_catalog, add, mcp_catalog_add)

#define TOOL(n) "{\"name\":\"t" #n "\",\"inputSchema\":{\"type\":\"object\"}}"

int mcp_status_rows(void)
{
	struct wt t;
	struct wt_wire w;
	fy_generic row, rows;

	wt_open(&t);
	FYAI_TCHECK(!fy_len(fyai_mcp_status_data(&t.mcp, t.gb)));
	FYAI_TCHECK(!fy_len(fyai_mcp_sources_rows(&t.mcp, t.gb)));
	FYAI_TCHECK(!fy_len(fyai_mcp_sources_rows(NULL, t.gb)));
	FYAI_TCHECK(!fy_len(fyai_mcp_live_rows(NULL, t.gb, true)));
	FYAI_TCHECK(!fyai_mcp_source_known(NULL, "x"));
	FYAI_TCHECK(!fyai_mcp_source_up(NULL, "x"));
	FYAI_TCHECK(fyai_mcp_settled(&t.mcp));

	wt_tunnel(&t, &w, "one");
	FYAI_TCHECK(!fyai_mcp_settled(&t.mcp));
	row = wt_row(fyai_mcp_status_data(&t.mcp, t.gb), "one");
	FYAI_TCHECK(wt_is(row, "state", "connecting"));
	rows = fyai_mcp_live_rows(&t.mcp, t.gb, false);
	FYAI_TCHECK(fy_len(rows) == 1);
	row = fy_get_at(rows, 0);
	FYAI_TCHECK(wt_is(row, "title", "**mcp** `one`"));
	FYAI_TCHECK(wt_is(row, "mark", "running"));
	FYAI_TCHECK(wt_is(row, "last", "starting"));
	FYAI_TCHECK(!fy_get(row, "quiet", true));

	wt_legacy_up(&w, "", WT_ECHO);
	FYAI_TCHECK(fyai_mcp_settled(&t.mcp));
	row = wt_row(fyai_mcp_status_data(&t.mcp, t.gb), "one");
	FYAI_TCHECK(wt_is(row, "state", "ready"));
	FYAI_TCHECK(wt_is(row, "transport", "tunnel"));
	FYAI_TCHECK(wt_is(row, "auth", "none"));
	FYAI_TCHECK(fy_get(row, "tools", 0LL) == 1);
	FYAI_TCHECK(fy_is_invalid(fy_get(row, "error", fy_invalid)));
	FYAI_TCHECK(fy_is_invalid(fy_get(row, "channel", fy_invalid)));
	FYAI_TCHECK(fy_is_invalid(fy_get(row, "endpoint", fy_invalid)));
	/* A server that is up has no line. */
	FYAI_TCHECK(!fy_len(fyai_mcp_live_rows(&t.mcp, t.gb, true)));
	/* It is no source. */
	FYAI_TCHECK(!fyai_mcp_has_sources(&t.mcp));
	FYAI_TCHECK(!fy_len(fyai_mcp_sources_rows(&t.mcp, t.gb)));

	wt_close(&t);
	wt_wire_close(&w);
	return 0;
}

int mcp_status_failed(void)
{
	struct wt t;
	struct wt_wire w;
	fy_generic row, req;

	wt_open(&t);
	wt_tunnel(&t, &w, "one");
	req = wt_expect(&w, "initialize");
	wt_fail(&w, req);
	row = wt_row(fyai_mcp_status_data(&t.mcp, t.gb), "one");
	FYAI_TCHECK(wt_is(row, "state", "failed"));
	FYAI_TCHECK(strstr(fy_get(row, "error", ""), "failed"));
	row = fy_get_at(fyai_mcp_live_rows(&t.mcp, t.gb, false), 0);
	FYAI_TCHECK(wt_is(row, "mark", "failed"));
	FYAI_TCHECK(strstr(fy_get(row, "last", ""), "failed: "));
	FYAI_TCHECK(!fy_get(row, "quiet", true));
	FYAI_TCHECK(wt_warned(&t, "is unavailable"));

	wt_close(&t);
	wt_wire_close(&w);
	return 0;
}

/* What the status says of the credential of an HTTP server. */
int mcp_status_auth(void)
{
	struct wt t;
	fy_generic rows, row;

	wt_open(&t);
	t.token = "secret";
	FYAI_TCHECK(!fyai_mcp_add(&t.mcp, "tok", wt_json(&t,
		"{\"endpoint\":\"http://127.0.0.1:1/\","
		"\"auth_token\":{\"type\":\"env\",\"value\":\"WT_TOKEN\"}}")));
	FYAI_TCHECK(!fyai_mcp_add(&t.mcp, "oa", wt_json(&t,
		"{\"endpoint\":\"http://127.0.0.1:1/\","
		"\"auth\":{\"type\":\"oauth\"}}")));
	rows = fyai_mcp_status_data(&t.mcp, t.gb);
	row = wt_row(rows, "tok");
	FYAI_TCHECK(wt_is(row, "auth", "bearer"));
	FYAI_TCHECK(wt_is(row, "transport", "http"));
	FYAI_TCHECK(wt_is(row, "endpoint", "http://127.0.0.1:1/"));
	FYAI_TCHECK(!wt_holds(&t, rows, "secret"));
	row = wt_row(rows, "oa");
	FYAI_TCHECK(wt_is(row, "auth", "logged-out"));
	FYAI_TCHECK(fy_is_invalid(fy_get(row, "expires", fy_invalid)));

	wt_close(&t);
	return 0;
}

int mcp_status_tools_data(void)
{
	const char *tools =
		"{\"name\":\"rm\",\"title\":\"Remove\","
		"\"description\":\"First line.\\nSecond line.\","
		"\"annotations\":{\"destructiveHint\":true,"
		"\"openWorldHint\":true}},"
		"{\"name\":\"ls\",\"annotations\":{\"title\":\"List\","
		"\"destructiveHint\":true,\"readOnlyHint\":true,"
		"\"idempotentHint\":true,\"openWorldHint\":true}},"
		"{\"name\":\"id\",\"annotations\":{\"idempotentHint\":true}},"
		"{\"name\":\"net\",\"annotations\":{\"openWorldHint\":true}},"
		"{\"name\":\"\"}";
	struct wt t;
	struct wt_wire a, b;
	fy_generic rows, row;

	wt_open(&t);
	wt_tunnel(&t, &a, "a");
	wt_tunnel(&t, &b, "b");
	wt_legacy_up(&a, "", tools);
	wt_legacy_up(&b, "", WT_ECHO);

	rows = fyai_mcp_tools_data(&t.mcp, t.gb, "a");
	FYAI_TCHECK(fy_len(rows) == 4);
	row = fy_get_at(rows, 0);
	FYAI_TCHECK(wt_is(row, "server", "a") && wt_is(row, "tool", "rm"));
	FYAI_TCHECK(wt_is(row, "title", "Remove"));
	FYAI_TCHECK(wt_is(row, "hints", "! open"));
	FYAI_TCHECK(wt_is(row, "description", "First line."));
	row = fy_get_at(rows, 1);
	FYAI_TCHECK(wt_is(row, "title", "List"));
	FYAI_TCHECK(wt_is(row, "hints", "ro idem open"));
	row = fy_get_at(rows, 2);
	FYAI_TCHECK(wt_is(row, "hints", "idem"));
	FYAI_TCHECK(fy_is_invalid(fy_get(row, "title", fy_invalid)));
	FYAI_TCHECK(wt_is(fy_get_at(rows, 3), "hints", "open"));
	rows = fyai_mcp_tools_data(&t.mcp, t.gb, NULL);
	FYAI_TCHECK(fy_len(rows) == 5);
	FYAI_TCHECK(wt_is(fy_get_at(rows, 4), "server", "b"));
	FYAI_TCHECK(!fy_len(fyai_mcp_tools_data(&t.mcp, t.gb, "c")));

	wt_close(&t);
	wt_wire_close(&a);
	wt_wire_close(&b);
	return 0;
}

/* Without a list of servers the one endpoint is the server "default". */
int mcp_status_start(void)
{
	struct wt t;
	fy_generic row;

	wt_open(&t);
	/* Nothing configured. */
	FYAI_TCHECK(fyai_mcp_start(&t.mcp) == -1);
	FYAI_TCHECK(wt_warned(&t, "no servers are configured"));
	fyai_diag_reset(t.diag);
	t.logging = true;
	t.endpoint = "http://127.0.0.1:1/";
	FYAI_TCHECK(!fyai_mcp_refresh(&t.mcp));
	FYAI_TCHECK(fyai_mcp_settled(&t.mcp));
	row = wt_row(fyai_mcp_status_data(&t.mcp, t.gb), "default");
	FYAI_TCHECK(wt_is(row, "state", "failed"));
	FYAI_TCHECK(wt_is(row, "endpoint", "http://127.0.0.1:1/"));
	/* A live catalogue is used again. */
	FYAI_TCHECK(!fyai_mcp_refresh(&t.mcp));
	FYAI_TCHECK(strstr(t.log, "reuse:;"));

	wt_close(&t);
	return 0;
}

int mcp_catalog_activate(void)
{
	const char *tools = TOOL(1) "," TOOL(2) "," TOOL(3) "," TOOL(4) ","
		TOOL(5) "," TOOL(6) "," TOOL(7) "," TOOL(8);
	struct wt t;
	struct wt_wire a, b;
	fy_generic tool;

	FYAI_TCHECK(fyai_mcp_tool_name("mcp__a__t1"));
	FYAI_TCHECK(!fyai_mcp_tool_name("mcp__a"));
	FYAI_TCHECK(!fyai_mcp_tool_name("shell__a"));
	FYAI_TCHECK(!fyai_mcp_tool_name(NULL));

	wt_open(&t);
	FYAI_TCHECK(!fy_len(fyai_mcp_tools(&t.mcp)));
	FYAI_TCHECK(!fyai_mcp_deferred(&t.mcp));
	FYAI_TCHECK(!fyai_mcp_has_resources(&t.mcp));
	wt_tunnel(&t, &a, "a");
	wt_legacy_up(&a, "", tools);
	/* Eight tools are sent whole; a ninth defers them. */
	FYAI_TCHECK(fy_len(fyai_mcp_tools(&t.mcp)) == 8);
	FYAI_TCHECK(!fyai_mcp_deferred(&t.mcp));
	FYAI_TCHECK(!fyai_mcp_has_resources(&t.mcp));
	wt_tunnel(&t, &b, "b");
	wt_legacy_up(&b, "\"resources\":{}", WT_ECHO);
	FYAI_TCHECK(fy_len(fyai_mcp_tools(&t.mcp)) == 9);
	FYAI_TCHECK(fyai_mcp_deferred(&t.mcp));
	FYAI_TCHECK(fyai_mcp_has_resources(&t.mcp));
	/* The order of the servers is kept. */
	tool = fy_get(fy_get_at(fyai_mcp_tools(&t.mcp), 8), "function");
	FYAI_TCHECK(wt_is(tool, "name", "mcp__b__echo"));

	FYAI_TCHECK(!fyai_mcp_tool_active(&t.mcp, "mcp__a__t1"));
	fyai_mcp_tool_activate(&t.mcp, "mcp__a__t1");
	fyai_mcp_tool_activate(&t.mcp, "mcp__a__t1");
	fyai_mcp_tool_activate(&t.mcp, "mcp__b__echo");
	FYAI_TCHECK(fyai_mcp_tool_active(&t.mcp, "mcp__a__t1"));
	FYAI_TCHECK(fyai_mcp_tool_active(&t.mcp, "mcp__b__echo"));
	FYAI_TCHECK(!fyai_mcp_tool_active(&t.mcp, "mcp__a__t2"));
	FYAI_TCHECK(fy_len(t.mcp.active_tools) == 2);

	wt_close(&t);
	wt_wire_close(&a);
	wt_wire_close(&b);
	return 0;
}

int mcp_catalog_relist(void)
{
	struct wt t;
	struct wt_wire w;
	fy_generic req, fn;
	unsigned int applied;

	wt_open(&t);
	t.logging = true;
	FYAI_TCHECK(!fyai_mcp_add(&t.mcp, "a",
				  wt_stdio_entry(&t, &w, "a")));
	/* A change before the server is ready lists nothing more. */
	wt_notify(&w, "notifications/tools/list_changed", "{}");
	req = wt_expect(&w, "initialize");
	wt_reply(&w, req, "{\"protocolVersion\":\"2025-11-25\","
		 "\"capabilities\":{},\"instructions\":\"Be nice.\"}");
	wt_expect(&w, "notifications/initialized");
	req = wt_expect(&w, "tools/list");
	wt_reply(&w, req, "{\"tools\":[" WT_ECHO "]}");
	wt_quiet(&w, 50);
	fyai_mcp_publish_tools(&t.mcp);

	applied = t.applied;
	wt_notify(&w, "notifications/tools/list_changed", "{}");
	req = wt_expect(&w, "tools/list");
	wt_reply(&w, req, "{\"tools\":[" TOOL(1) "],\"nextCursor\":\"p2\"}");
	req = wt_expect(&w, "tools/list");
	FYAI_TCHECK(wt_is(fy_get(req, "params"), "cursor", "p2"));
	/* The list in use is whole until the last page. */
	FYAI_TCHECK(wt_holds(&t, fyai_mcp_tools(&t.mcp), "mcp__a__echo"));
	FYAI_TCHECK(!wt_holds(&t, fyai_mcp_tools(&t.mcp), "mcp__a__t1"));
	wt_reply(&w, req, "{\"tools\":[" TOOL(2) "]}");
	FYAI_TCHECK(!wt_holds(&t, fyai_mcp_tools(&t.mcp), "mcp__a__echo"));
	FYAI_TCHECK(fy_len(fyai_mcp_tools(&t.mcp)) == 2);
	FYAI_TCHECK(t.applied == applied + 1);
	FYAI_TCHECK(strstr(t.log, "tools_changed:a;"));
	/* The instructions of the server stay with its first tool. */
	fn = fy_get(fy_get_at(fyai_mcp_tools(&t.mcp), 0), "function");
	FYAI_TCHECK(strstr(fy_get(fn, "description", ""), "Be nice."));

	/* A change while the list is in flight lists once more. */
	wt_notify(&w, "notifications/tools/list_changed", "{}");
	req = wt_expect(&w, "tools/list");
	wt_notify(&w, "notifications/tools/list_changed", "{}");
	wt_quiet(&w, 50);
	wt_reply(&w, req, "{\"tools\":[" TOOL(3) "]}");
	req = wt_expect(&w, "tools/list");
	wt_fail(&w, req);
	FYAI_TCHECK(wt_warned(&t, "could not be listed; the old ones stay"));
	FYAI_TCHECK(wt_holds(&t, fyai_mcp_tools(&t.mcp), "mcp__a__t3"));
	FYAI_TCHECK(fy_len(fyai_mcp_tools(&t.mcp)) == 1);
	wt_quiet(&w, 50);

	wt_close(&t);
	FYAI_TCHECK(strstr(t.log, "disconnect:a;"));
	wt_wire_close(&w);
	return 0;
}

/* Which names and entries a server can be added with. */
int mcp_catalog_add(void)
{
	struct wt t;
	struct wt_wire w;
	struct fyrpc_conn *conn = NULL;

	wt_open(&t);
	wt_tunnel(&t, &w, "a");
	FYAI_TCHECK(fyai_mcp_add_tunnel(&t.mcp, "a", wt_send, &w, &conn) == -1);
	FYAI_TCHECK(!conn && wt_warned(&t, "exists already"));
	fyai_diag_reset(t.diag);
	FYAI_TCHECK(fyai_mcp_add_tunnel(&t.mcp, "a b", wt_send, &w, &conn) == -1);
	FYAI_TCHECK(wt_warned(&t, "invalid MCP server name 'a b'"));
	fyai_diag_reset(t.diag);
	FYAI_TCHECK(fyai_mcp_add(&t.mcp, "a", wt_json(&t,
		    "{\"command\":\"true\"}")) == -1);
	fyai_diag_reset(t.diag);
	/* A disabled entry makes no server. */
	FYAI_TCHECK(fyai_mcp_add(&t.mcp, "off", wt_json(&t,
		    "{\"command\":\"true\",\"enabled\":false}")) == -1);
	FYAI_TCHECK(!fyai_mcp_has_server(&t.mcp, "off"));
	FYAI_TCHECK(fy_len(fyai_mcp_status_data(&t.mcp, t.gb)) == 1);

	wt_close(&t);
	wt_wire_close(&w);
	return 0;
}
