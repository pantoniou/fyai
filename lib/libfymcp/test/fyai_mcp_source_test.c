/*
 * fyai_mcp_source_test.c - tests of attached, started and line sources
 *
 * Copyright (c) 2026 Pantelis Antoniou
 * SPDX-License-Identifier: MIT
 */

#include "fyai_mcp_wire_test.h"
#include "fyai_test_registry.h"

FYAI_TEST_ENTRY(mcp_source, claim, mcp_source_claim)
FYAI_TEST_ENTRY(mcp_source, attach, mcp_source_attach)
FYAI_TEST_ENTRY(mcp_source, grace, mcp_source_grace)
FYAI_TEST_ENTRY(mcp_source, expire, mcp_source_expire)
FYAI_TEST_ENTRY(mcp_source, silent, mcp_source_silent)
FYAI_TEST_ENTRY(mcp_source, stop, mcp_source_stop)
FYAI_TEST_ENTRY(mcp_source, restart, mcp_source_restart)
FYAI_TEST_ENTRY(mcp_source, inject, mcp_source_inject)
FYAI_TEST_ENTRY(mcp_source, lines, mcp_source_lines)

#define KIND_MSG "{\"name\":\"msg\"}"

/* Attach, list and subscribe; gives the events/stream request. */
static fy_generic source_up(struct wt *t, struct wt_wire *w, const char *name)
{
	wt_attach(t, w, name);
	wt_modern_up(w, WT_EVENTS_CAP, WT_ECHO);
	wt_events_list(w, KIND_MSG);
	return wt_expect(w, "events/stream");
}

static const char *refused(struct wt *t, const char *name)
{
	const char *why = NULL;
	struct wt_wire w = { .t = t };

	FYAI_TCHECK(fyai_mcp_attach(&t->mcp, name, wt_send, wt_lost, &w,
				    &why) == -1);
	FYAI_TCHECK(why);
	return why;
}

/* Who may take a name, and with what policy. */
int mcp_source_claim(void)
{
	struct wt t;
	struct wt_wire w, old, any;
	char *config;

	FYAI_TCHECK(fyai_mcp_server_name_valid("a_b-1"));
	FYAI_TCHECK(!fyai_mcp_server_name_valid("a b"));
	FYAI_TCHECK(!fyai_mcp_server_name_valid(""));
	FYAI_TCHECK(!fyai_mcp_server_name_valid(NULL));

	wt_open(&t);
	t.sources = wt_json(&t, "{\"src\":{},\"off\":{\"attach\":false},"
			    "\"odd\":7,\"ping\":{\"ping\":1}}");
	t.servers = wt_json(&t, "{\"spawned\":{\"command\":\"x\"},"
			    "\"legacy\":{\"attach\":true}}");
	FYAI_TCHECK(strstr(refused(&t, "a b"), "not valid"));
	FYAI_TCHECK(strstr(refused(&t, "spawned"), "configured server"));
	FYAI_TCHECK(strstr(refused(&t, "off"), "attach: false"));
	FYAI_TCHECK(strstr(refused(&t, "odd"), "attach: false"));
	FYAI_TCHECK(strstr(refused(&t, "ping"), "heartbeat"));
	FYAI_TCHECK(strstr(refused(&t, "stranger"), "not listed"));
	t.policy_fail = true;
	FYAI_TCHECK(strstr(refused(&t, "src"), "cannot be set up"));
	t.policy_fail = false;
	FYAI_TCHECK(!t.mcp.conns && t.feeds_made == t.feeds_gone);
	FYAI_TCHECK(!fyai_mcp_enabled(&t.mcp));

	wt_attach(&t, &w, "src");
	FYAI_TCHECK(fyai_mcp_enabled(&t.mcp));
	FYAI_TCHECK(strstr(refused(&t, "src"), "runs already"));
	/* An entry of the servers marked attach is one too. */
	wt_attach(&t, &old, "legacy");
	t.sources_attach = fy_value(t.gb, "any");
	wt_attach(&t, &any, "stranger");
	FYAI_TCHECK(fyai_mcp_has_server(&t.mcp, "stranger"));
	{
		config = fyai_mcp_source_config(&t.mcp);

		FYAI_TCHECK(config && !strcmp(config, "{\"mcpServers\":{"
			"\"src\":{\"type\":\"sdk\"},\"legacy\":{\"type\":\"sdk\"},"
			"\"stranger\":{\"type\":\"sdk\"}}}"));
		free(config);
	}

	wt_close(&t);
	wt_wire_close(&w);
	wt_wire_close(&old);
	wt_wire_close(&any);
	return 0;
}

int mcp_source_attach(void)
{
	struct wt t;
	struct wt_wire w;
	fy_generic req, rows, row, tools;
	char *cursor, *config;

	wt_open(&t);
	t.sources = wt_json(&t, "{\"src\":{}}");
	FYAI_TCHECK(!fyai_mcp_has_sources(&t.mcp));
	FYAI_TCHECK(!fyai_mcp_source_config(&t.mcp));
	FYAI_TCHECK(!fyai_mcp_source_known(&t.mcp, "src"));
	FYAI_TCHECK(!fyai_mcp_source_up(&t.mcp, "src"));
	FYAI_TCHECK(!fyai_mcp_is_source(&t.mcp, "src"));
	FYAI_TCHECK(!fyai_mcp_attach_cursor(&t.mcp, "src"));
	/* Nothing to begin or to take. */
	fyai_mcp_attach_begin(&t.mcp, "src");
	fyai_mcp_attach_receive(&t.mcp, "src", fy_map_empty);
	fyai_mcp_detach(&t.mcp, "src");

	wt_attach(&t, &w, "src");
	/* It starts: a source that can still send. */
	fyai_mcp_attach_begin(&t.mcp, "src");
	FYAI_TCHECK(fyai_mcp_has_sources(&t.mcp));
	FYAI_TCHECK(fyai_mcp_source_known(&t.mcp, "src"));
	FYAI_TCHECK(fyai_mcp_source_up(&t.mcp, "src"));
	FYAI_TCHECK(fyai_mcp_is_source(&t.mcp, "src"));
	row = wt_row(fyai_mcp_sources_rows(&t.mcp, t.gb), "src");
	FYAI_TCHECK(wt_is(row, "state", "starting"));

	wt_modern_up(&w, WT_EVENTS_CAP, WT_ECHO);
	wt_events_list(&w, KIND_MSG);
	req = wt_expect(&w, "events/stream");
	wt_quiet(&w, 50);	/* a second begin did nothing */
	FYAI_TCHECK(t.ready == 1 && !strcmp(t.ready_name, "src"));
	FYAI_TCHECK(t.applied >= 1);
	FYAI_TCHECK(wt_holds(&t, fyai_mcp_tools(&t.mcp), "mcp__src__echo"));
	tools = fyai_mcp_server_tools(&t.mcp, t.gb, "src");
	FYAI_TCHECK(fy_len(tools) == 1);
	FYAI_TCHECK(wt_is(fy_get_at(tools, 0), "name", "echo"));
	FYAI_TCHECK(fyai_mcp_source_up(&t.mcp, "src"));

	config = fyai_mcp_source_config(&t.mcp);
	FYAI_TCHECK(config && !strcmp(config,
		    "{\"mcpServers\":{\"src\":{\"type\":\"sdk\"}}}"));
	free(config);

	FYAI_TCHECK(!fyai_mcp_attach_cursor(&t.mcp, "src"));
	wt_stream(&w, req, "notifications/events/event",
		  "\"name\":\"msg\",\"eventId\":\"e1\",\"cursor\":\"c5\"");
	cursor = fyai_mcp_attach_cursor(&t.mcp, "src");
	FYAI_TCHECK(cursor && !strcmp(cursor, "c5"));
	free(cursor);

	rows = fyai_mcp_sources_rows(&t.mcp, t.gb);
	row = wt_row(rows, "src");
	FYAI_TCHECK(wt_is(row, "state", "up"));
	FYAI_TCHECK(fy_get(row, "received", 0LL) == 1);
	FYAI_TCHECK(fy_get(row, "kinds", 0LL) == 1);
	FYAI_TCHECK(wt_is(row, "last", "the last one"));
	FYAI_TCHECK(fy_is_invalid(fy_get(row, "by", fy_invalid)));
	fyai_mcp_server_changed(&t.mcp);
	FYAI_TCHECK(strstr(t.rows, "**source** `src`"));
	FYAI_TCHECK(strstr(t.rows, "1 in, 1 done, 0 rejected"));
	FYAI_TCHECK(!fy_len(fyai_mcp_live_rows(&t.mcp, t.gb, false)));

	wt_close(&t);
	wt_wire_close(&w);
	return 0;
}

/* A source that comes back within its grace keeps what it had. */
int mcp_source_grace(void)
{
	struct wt t;
	struct wt_wire w, w2;
	struct fyai_mcp_feed *old;
	fy_generic req, row;
	char *cursor;
	unsigned int gone;

	wt_open(&t);
	t.sources = wt_json(&t, "{\"src\":{\"grace\":60}}");
	req = source_up(&t, &w, "src");
	wt_stream(&w, req, "notifications/events/event",
		  "\"name\":\"msg\",\"eventId\":\"e1\",\"cursor\":\"c5\"");
	old = wt_feed(&t, "src");

	fyai_mcp_detach(&t.mcp, "src");
	FYAI_TCHECK(!fyai_mcp_has_server(&t.mcp, "src"));
	FYAI_TCHECK(!fy_len(fyai_mcp_tools(&t.mcp)));
	FYAI_TCHECK(old->drops == 1 && !old->releases);
	/* A late acknowledgement still reaches it. */
	FYAI_TCHECK(fyai_mcp_server_feed(&t.mcp, "src") == old);
	row = wt_row(fyai_mcp_sources_rows(&t.mcp, t.gb), "src");
	FYAI_TCHECK(wt_is(row, "state", "detached"));
	row = wt_row(fyai_mcp_status_data(&t.mcp, t.gb), "src");
	FYAI_TCHECK(wt_is(row, "state", "detached"));
	/* It is told nothing now. */
	fyai_mcp_server_outcome(old->server, t.gb, "e1", "done", NULL, NULL,
				NULL);
	FYAI_TCHECK(!fyai_mcp_source_config(&t.mcp));
	/* What the closed connection still gets is dropped. */
	fyai_mcp_attach_receive(&t.mcp, "src", fy_map_empty);
	while (fy_is_valid(wt_take(&w, 20)))
		;

	gone = t.feeds_gone;
	source_up(&t, &w2, "src");
	FYAI_TCHECK(t.feeds_gone == gone);
	FYAI_TCHECK(wt_feed(&t, "src") != NULL);
	cursor = fyai_mcp_attach_cursor(&t.mcp, "src");
	FYAI_TCHECK(cursor && !strcmp(cursor, "c5"));
	free(cursor);
	row = wt_row(fyai_mcp_sources_rows(&t.mcp, t.gb), "src");
	FYAI_TCHECK(wt_is(row, "state", "up"));
	FYAI_TCHECK(fy_get(row, "received", 0LL) == 1);
	FYAI_TCHECK(fy_len(fyai_mcp_sources_rows(&t.mcp, t.gb)) == 1);

	wt_close(&t);
	wt_wire_close(&w);
	wt_wire_close(&w2);
	return 0;
}

int mcp_source_expire(void)
{
	struct wt t;
	struct wt_wire w, z, early;
	struct fyai_mcp_feed *f, *zf;

	wt_open(&t);
	t.sources = wt_json(&t, "{\"src\":{\"grace\":1},\"now\":{\"grace\":-1}}");
	source_up(&t, &w, "src");
	f = wt_feed(&t, "src");
	fyai_mcp_detach(&t.mcp, "src");
	FYAI_TCHECK(fy_len(fyai_mcp_sources_rows(&t.mcp, t.gb)) == 1);
	wt_run(&t, 1300);
	FYAI_TCHECK(f->releases == 1);
	FYAI_TCHECK(!fy_len(fyai_mcp_sources_rows(&t.mcp, t.gb)));
	FYAI_TCHECK(!fyai_mcp_server_feed(&t.mcp, "src"));

	/* Without a grace it is gone at once. */
	source_up(&t, &z, "now");
	zf = wt_feed(&t, "now");
	fyai_mcp_detach(&t.mcp, "now");
	FYAI_TCHECK(zf->releases == 1);
	FYAI_TCHECK(!fy_len(fyai_mcp_sources_rows(&t.mcp, t.gb)));
	FYAI_TCHECK(!fyai_mcp_server_feed(&t.mcp, "now"));

	/* One that goes within its handshake asks nothing more. */
	wt_attach(&t, &early, "now");
	wt_expect(&early, "server/discover");
	fyai_mcp_detach(&t.mcp, "now");
	FYAI_TCHECK(!fyai_mcp_has_server(&t.mcp, "now"));
	wt_quiet(&early, 100);

	wt_close(&t);
	wt_wire_close(&w);
	wt_wire_close(&z);
	wt_wire_close(&early);
	return 0;
}

/* Three heartbeats without a message detach an attached source. */
int mcp_source_silent(void)
{
	struct wt t;
	struct wt_wire w;
	fyai_event_ms_t start, end;
	fy_generic req;

	wt_open(&t);
	t.sources = wt_json(&t, "{\"src\":{\"heartbeat\":1,\"grace\":0}}");
	req = source_up(&t, &w, "src");
	FYAI_TCHECK(fy_get(fy_get(req, "params"), "heartbeatMs", 0LL) == 1000);
	start = fyai_event_now_ms();
	end = start + WT_BOUND_MS;
	while (!w.lost && fyai_event_now_ms() < end)
		wt_step(&t, 20);
	FYAI_TCHECK(w.lost == 1);
	FYAI_TCHECK(fyai_event_now_ms() - start >= 2500);
	FYAI_TCHECK(!fyai_mcp_has_server(&t.mcp, "src"));
	FYAI_TCHECK(wt_warned(&t, "sent nothing for three heartbeats"));

	wt_close(&t);
	wt_wire_close(&w);
	return 0;
}

/* The model stops what it started, and nothing else. */
int mcp_source_stop(void)
{
	struct wt t;
	struct wt_wire w, cfg, tool;
	const char *why = NULL;
	fy_generic row;

	wt_open(&t);
	FYAI_TCHECK(!fyai_mcp_source_stop(&t.mcp, "mine", &why) && !why);
	FYAI_TCHECK(!fyai_mcp_source_stop(NULL, "mine", &why) && !why);
	FYAI_TCHECK(!fyai_mcp_add(&t.mcp, "mine",
		wt_with(&t, wt_stdio_entry(&t, &w, "mine"),
			"{\"events\":true,\"protocol\":\"legacy\","
			"\"_fyai_by_model\":true}")));
	FYAI_TCHECK(!fyai_mcp_add(&t.mcp, "conf",
		wt_with(&t, wt_stdio_entry(&t, &cfg, "conf"),
			"{\"events\":true,\"protocol\":\"legacy\"}")));
	FYAI_TCHECK(!fyai_mcp_add(&t.mcp, "tool",
		wt_stdio_entry(&t, &tool, "tool")));
	wt_legacy_up(&w, "", WT_ECHO);
	wt_legacy_up(&cfg, "", "");
	wt_legacy_up(&tool, "", "");
	row = wt_row(fyai_mcp_sources_rows(&t.mcp, t.gb), "mine");
	FYAI_TCHECK(wt_is(row, "by", "model"));
	FYAI_TCHECK(wt_is(row, "state", "no-events"));
	FYAI_TCHECK(!fyai_mcp_source_up(&t.mcp, "mine"));

	fyai_mcp_source_hold(&t.mcp, "mine");
	fyai_mcp_source_hold(&t.mcp, "mine");
	fyai_mcp_source_hold(&t.mcp, "nobody");
	FYAI_TCHECK(t.holds == 1);

	FYAI_TCHECK(!fyai_mcp_source_stop(&t.mcp, "conf", &why));
	FYAI_TCHECK(why && strstr(why, "configured"));
	FYAI_TCHECK(!fyai_mcp_source_stop(&t.mcp, "tool", &why) && !why);
	FYAI_TCHECK(fyai_mcp_source_stop(&t.mcp, "mine", &why) && !why);
	FYAI_TCHECK(t.holds == 0);
	FYAI_TCHECK(!fyai_mcp_has_server(&t.mcp, "mine"));
	FYAI_TCHECK(fyai_mcp_has_server(&t.mcp, "conf"));
	FYAI_TCHECK(!wt_holds(&t, fyai_mcp_tools(&t.mcp), "mcp__mine__echo"));
	FYAI_TCHECK(fy_len(fyai_mcp_sources_rows(&t.mcp, t.gb)) == 1);
	FYAI_TCHECK(!fyai_mcp_source_stop(&t.mcp, "mine", &why) && !why);

	wt_close(&t);
	wt_wire_close(&w);
	wt_wire_close(&cfg);
	wt_wire_close(&tool);
	return 0;
}

/* The rows of a configured source whose process ends. */
int mcp_source_restart(void)
{
	struct wt t;
	struct wt_wire w;
	struct fyai_mcp_call_request *r;
	fy_generic row;
	fyai_event_ms_t end;
	bool ok = true;

	wt_open(&t);
	FYAI_TCHECK(!fyai_mcp_add(&t.mcp, "conf",
		wt_with(&t, wt_stdio_entry(&t, &w, "conf"),
			"{\"events\":true,\"protocol\":\"legacy\"}")));
	wt_legacy_up(&w, "", WT_ECHO);
	r = wt_call(&t, "mcp__conf__echo", "{\"x\":\"die-now\"}");
	end = fyai_event_now_ms() + WT_BOUND_MS;
	do {
		wt_step(&t, 10);
		row = wt_row(fyai_mcp_sources_rows(&t.mcp, t.gb), "conf");
	} while (!wt_is(row, "state", "restarting") &&
		 fyai_event_now_ms() < end);
	FYAI_TCHECK(wt_is(row, "state", "restarting"));
	/* What waits for its events goes on waiting. */
	FYAI_TCHECK(fyai_mcp_source_up(&t.mcp, "conf"));
	FYAI_TCHECK(strstr(t.rows, "restarting in "));
	FYAI_TCHECK(wt_warned(&t, "went down; it starts again"));
	(void)wt_collect(&t, r, &ok);
	FYAI_TCHECK(!ok);

	wt_close(&t);
	wt_wire_close(&w);
	return 0;
}

int mcp_source_inject(void)
{
	struct wt t;
	struct wt_wire w;
	struct fyai_mcp_feed *f;
	const char *id = NULL;

	wt_open(&t);
	t.sources = wt_json(&t, "{\"src\":{}}");
	FYAI_TCHECK(fyai_mcp_event_inject(&t.mcp, "src", "msg", NULL, fy_null,
					  &id) == -1);
	FYAI_TCHECK(wt_warned(&t, "'src' is no event source that runs"));
	fyai_diag_reset(t.diag);
	source_up(&t, &w, "src");
	f = wt_feed(&t, "src");
	FYAI_TCHECK(!fyai_mcp_event_inject(&t.mcp, "src", "msg", "u1",
					   wt_json(&t, "{\"k\":1}"), &id));
	FYAI_TCHECK(id && !strcmp(id, "u1") && f->received == 1);
	FYAI_TCHECK(wt_holds(&t, wt_json(&t, f->last), "\"k\""));
	/* The server is not told. */
	wt_quiet(&w, 50);

	wt_close(&t);
	wt_wire_close(&w);
	return 0;
}

/* The arguments that @path got, one a line. */
static void read_argv(struct wt *t, const char *path, char *buf, size_t size)
{
	fyai_event_ms_t end = fyai_event_now_ms() + WT_BOUND_MS;
	size_t n;
	FILE *fp;

	while (!(fp = fopen(path, "r")) && fyai_event_now_ms() < end)
		wt_step(t, 10);
	FYAI_TCHECK(fp);
	n = fread(buf, 1, size - 1, fp);
	buf[n] = '\0';
	fclose(fp);
}

int mcp_source_lines(void)
{
	struct wt t;
	char exe[128], out[128], tmp[128], argv[1024];
	FILE *fp;

	wt_open(&t);
	fyai_test_path(exe, sizeof(exe), "%s/fyai", t.dir);
	fyai_test_path(out, sizeof(out), "%s/argv", t.dir);
	fyai_test_path(tmp, sizeof(tmp), "%s/argv.tmp", t.dir);
	fp = fopen(exe, "w");
	FYAI_TCHECK(fp);
	fprintf(fp, "#!/bin/sh\nprintf '%%s\\n' \"$@\" > '%s'\n"
		"mv '%s' '%s'\nexec cat >/dev/null\n", tmp, tmp, out);
	FYAI_TCHECK(!fclose(fp) && !chmod(exe, 0700));

	/* Nothing names the executable. */
	FYAI_TCHECK(fyai_mcp_add(&t.mcp, "l", wt_json(&t,
		    "{\"lines\":\"true\"}")) == -1);
	FYAI_TCHECK(wt_warned(&t, "cannot name the fyai executable"));
	fyai_diag_reset(t.diag);
	t.executable = exe;
	FYAI_TCHECK(fyai_mcp_add(&t.mcp, "l", wt_json(&t,
		    "{\"lines\":\"true\",\"command\":\"x\"}")) == -1);
	FYAI_TCHECK(wt_warned(&t, "takes the place of command"));
	fyai_diag_reset(t.diag);
	FYAI_TCHECK(fyai_mcp_add(&t.mcp, "l", wt_json(&t,
		    "{\"lines\":5}")) == -1);
	fyai_diag_reset(t.diag);
	FYAI_TCHECK(fyai_mcp_add(&t.mcp, "l", wt_json(&t,
		    "{\"lines\":\"true\",\"schema\":5}")) == -1);
	FYAI_TCHECK(wt_warned(&t, "schema is a schema or a file"));
	fyai_diag_reset(t.diag);
	FYAI_TCHECK(fyai_mcp_add(&t.mcp, "l", wt_json(&t,
		    "{\"lines\":\"true\",\"cursor_file\":\"f\"}")) == -1);
	FYAI_TCHECK(wt_warned(&t, "cursor_file is gone"));
	fyai_diag_reset(t.diag);
	FYAI_TCHECK(!t.mcp.conns);

	FYAI_TCHECK(!fyai_mcp_add(&t.mcp, "l", wt_json(&t,
		"{\"lines\":\"echo hi\",\"kind\":\"k\",\"json\":true,"
		"\"schema\":{\"type\":\"object\"},\"conversation\":\"/a\"}")));
	read_argv(&t, out, argv, sizeof(argv));
	FYAI_TCHECK(!strcmp(argv, "source\nlines\n--kind\nk\n--json\n"
		"--schema-json\n{\"type\": \"object\"}\n--conversation\n/a\n--\n"
		"/bin/sh\n-c\necho hi\n"));
	FYAI_TCHECK(fyai_mcp_is_source(&t.mcp, "l"));
	FYAI_TCHECK(!unlink(out));

	FYAI_TCHECK(!fyai_mcp_add(&t.mcp, "l2", wt_json(&t,
		"{\"lines\":\"true\",\"schema\":\"s.json\","
		"\"conversation\":[\"/a\",\"/b\"]}")));
	read_argv(&t, out, argv, sizeof(argv));
	FYAI_TCHECK(!strcmp(argv, "source\nlines\n--schema\ns.json\n"
		"--conversation\n/a\n--conversation\n/b\n--\n/bin/sh\n-c\n"
		"true\n"));

	wt_close(&t);
	unlink(out);
	unlink(exe);
	rmdir(t.dir);
	return 0;
}
