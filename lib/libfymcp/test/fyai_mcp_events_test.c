/*
 * fyai_mcp_events_test.c - tests of the event sources of the MCP client
 *
 * Copyright (c) 2026 Pantelis Antoniou
 * SPDX-License-Identifier: MIT
 */

#include "fyai_mcp_wire_test.h"
#include "fyai_test_registry.h"

FYAI_TEST_ENTRY(mcp_events, stream, mcp_events_stream)
FYAI_TEST_ENTRY(mcp_events, stream_end, mcp_events_stream_end)
FYAI_TEST_ENTRY(mcp_events, poll, mcp_events_poll)
FYAI_TEST_ENTRY(mcp_events, window, mcp_events_window)
FYAI_TEST_ENTRY(mcp_events, relist, mcp_events_relist)
FYAI_TEST_ENTRY(mcp_events, actions, mcp_events_actions)
FYAI_TEST_ENTRY(mcp_events, outcome, mcp_events_outcome)
FYAI_TEST_ENTRY(mcp_events, listen, mcp_events_listen)
FYAI_TEST_ENTRY(mcp_events, silent, mcp_events_silent)
FYAI_TEST_ENTRY(mcp_events, legacy, mcp_events_legacy)

#define KIND_MSG "{\"name\":\"msg\",\"delivery\":[\"push\"]}"
#define KIND_TICK "{\"name\":\"tick\",\"delivery\":[\"poll\"]}"
#define EVENT "notifications/events/event"
#define ACTIVE "notifications/events/active"

/* A test with one attached source "src" that is listed. */
static void source_open(struct wt *t, struct wt_wire *w, const char *caps,
			const char *tools, const char *kinds)
{
	wt_open(t);
	t->sources = wt_json(t, "{\"src\":{}}");
	wt_attach(t, w, "src");
	wt_modern_up(w, caps, tools);
	wt_events_list(w, kinds);
}

static void source_close(struct wt *t, struct wt_wire *w)
{
	wt_close(t);
	wt_wire_close(w);
}

static fy_generic params_of(fy_generic req)
{
	return fy_get(req, "params", fy_map_empty);
}

int mcp_events_stream(void)
{
	const char *kinds =
		"{\"name\":\"msg\",\"payloadSchema\":{\"type\":\"object\"},"
		"\"_meta\":{\"" FYMCP_META_KIND "\":{\"durable\":true,"
		"\"render\":{\"text\":\"x\"}}}},"
		"{\"name\":\"bad name\"},"
		"{\"name\":\"worse\",\"payloadSchema\":5},"
		"{\"name\":\"needs\",\"inputSchema\":{\"type\":\"object\","
		"\"required\":[\"q\"]}},"
		"{\"name\":\"hook\",\"delivery\":[\"webhook\"]}";
	struct wt t;
	struct wt_wire w;
	struct fyai_mcp_feed *f;
	fy_generic req, p, caps;

	wt_open(&t);
	t.stored_cursor = "c0";
	t.sources = wt_json(&t, "{\"src\":{}}");
	t.mcp.source_ready = wt_source_ready;
	wt_attach(&t, &w, "src");
	req = wt_expect(&w, "server/discover");
	/* The client offers the events extension. */
	caps = fy_get(fy_get(params_of(req), "_meta"), FYMCP_META_CAPS);
	FYAI_TCHECK(wt_holds(&t, caps, FYMCP_EXT_EVENTS));
	wt_reply(&w, req, "{\"supportedVersions\":[\"2026-07-28\"],"
		 "\"capabilities\":{" WT_DELIVERY_CAP "}}");
	req = wt_expect(&w, "tools/list");
	wt_reply(&w, req, "{\"tools\":[]}");
	wt_events_list(&w, kinds);

	/* The one kind that needs nothing and can be pushed or polled. */
	req = wt_expect(&w, "events/stream");
	p = params_of(req);
	FYAI_TCHECK(wt_is(p, "name", "msg"));
	FYAI_TCHECK(wt_is(p, "cursor", "c0"));
	FYAI_TCHECK(fy_get(p, "heartbeatMs", 0LL) == 30000);
	wt_quiet(&w, 50);

	f = wt_feed(&t, "src");
	FYAI_TCHECK(f && f->listed && f->refills == 1 && !f->per_kind);
	FYAI_TCHECK(fy_len(f->kinds) == 3);
	FYAI_TCHECK(fy_is_valid(fy_get(f->kinds, "needs", fy_invalid)));
	FYAI_TCHECK(fy_is_invalid(fy_get(f->kinds, "worse", fy_invalid)));
	FYAI_TCHECK(fy_get(fy_get(f->kinds, "msg"), "durable", false));
	FYAI_TCHECK(wt_holds(&t, fy_get(f->kinds, "msg"), "\"object\""));
	FYAI_TCHECK(wt_warned(&t, "event kind 'bad name'"));
	FYAI_TCHECK(wt_warned(&t, "event kind 'worse'"));
	FYAI_TCHECK(t.ready == 1 && !strcmp(t.ready_name, "src"));

	wt_stream(&w, req, ACTIVE, "\"heartbeatMs\":10,\"truncated\":true");
	FYAI_TCHECK(wt_warned(&t, "events of 'msg' were lost before the cursor"));
	wt_stream(&w, req, "notifications/events/error",
		  "\"message\":\"disk full\"");
	FYAI_TCHECK(wt_warned(&t, "events of 'msg': disk full"));
	wt_stream(&w, req, EVENT, "\"name\":\"msg\",\"eventId\":\"e1\","
		  "\"data\":{\"n\":1},\"cursor\":\"c1\","
		  "\"timestamp\":\"2026-01-02T03:04:05Z\"");
	FYAI_TCHECK(f->received == 1);
	p = wt_json(&t, f->last);
	FYAI_TCHECK(wt_is(p, "kind", "msg") && wt_is(p, "id", "e1"));
	FYAI_TCHECK(wt_is(p, "cursor", "c1"));
	FYAI_TCHECK(wt_is(p, "timestamp", "2026-01-02T03:04:05Z"));
	FYAI_TCHECK(fy_get(fy_get(p, "data"), "n", 0LL) == 1);

	/* A decision of the server goes with the record; nothing else does. */
	wt_give(&w, fy_sprintfa("{\"jsonrpc\":\"2.0\",\"method\":\"" EVENT
		"\",\"params\":{\"name\":\"msg\",\"eventId\":\"e2\","
		"\"data\":null,\"_meta\":{\"" FYMCP_META_SUBSCRIPTION "\":%lld,"
		"\"" FYMCP_META_DECISION "\":{\"run\":true}}}}",
		fy_get(req, "id", 0LL)));
	p = wt_json(&t, f->last);
	FYAI_TCHECK(fy_get(fy_get(p, "decision"), "run", false));
	FYAI_TCHECK(fy_is_invalid(fy_get(p, "cursor", fy_invalid)));
	source_close(&t, &w);
	return 0;
}

int mcp_events_stream_end(void)
{
	struct wt t;
	struct wt_wire w;
	fy_generic req, again;
	fyai_event_ms_t start;

	source_open(&t, &w, WT_EVENTS_CAP, "", KIND_MSG);
	req = wt_expect(&w, "events/stream");
	wt_stream(&w, req, ACTIVE, "\"heartbeatMs\":30000");
	wt_stream(&w, req, EVENT, "\"name\":\"msg\",\"eventId\":\"e1\","
		  "\"cursor\":\"c7\"");

	/* A terminated stream is ended and asked for again, from the cursor. */
	start = fyai_event_now_ms();
	wt_stream(&w, req, "notifications/events/terminated", "");
	again = wt_expect(&w, "events/stream");
	FYAI_TCHECK(fyai_event_now_ms() - start >= 400);
	FYAI_TCHECK(fy_get(again, "id", 0LL) != fy_get(req, "id", 0LL));
	FYAI_TCHECK(wt_is(params_of(again), "cursor", "c7"));

	/* A refusal is said once, and the wait grows. */
	wt_fail(&w, again);
	FYAI_TCHECK(wt_warned(&t, "refused the stream of its events 'msg'"));
	t.diags[0] = '\0';
	start = fyai_event_now_ms();
	again = wt_expect(&w, "events/stream");
	FYAI_TCHECK(fyai_event_now_ms() - start >= 900);
	wt_fail(&w, again);
	FYAI_TCHECK(!wt_warned(&t, "refused the stream"));
	source_close(&t, &w);
	return 0;
}

int mcp_events_poll(void)
{
	struct wt t;
	struct wt_wire w;
	struct fyai_mcp_feed *f;
	fy_generic req;
	fyai_event_ms_t start;

	source_open(&t, &w, WT_EVENTS_CAP, "", KIND_TICK);
	req = wt_expect(&w, "events/poll");
	f = wt_feed(&t, "src");
	FYAI_TCHECK(wt_is(params_of(req), "name", "tick"));
	FYAI_TCHECK(fy_get(params_of(req), "maxEvents", 0LL) == 8);
	FYAI_TCHECK(fy_is_null(fy_get(params_of(req), "cursor", fy_invalid)));

	start = fyai_event_now_ms();
	wt_reply(&w, req, "{\"events\":[{\"name\":\"tick\",\"eventId\":\"a\"},"
		 "{\"name\":\"tick\",\"eventId\":\"b\"}],\"cursor\":\"p1\","
		 "\"hasMore\":true,\"truncated\":true}");
	FYAI_TCHECK(f->received == 2);
	FYAI_TCHECK(wt_warned(&t, "events of 'tick' were lost"));
	/* More waits: the next poll comes at once, from the new cursor. */
	req = wt_expect(&w, "events/poll");
	/* It asks for what fits beside the two events in flight. */
	FYAI_TCHECK(fy_get(params_of(req), "maxEvents", 0LL) == 6);
	FYAI_TCHECK(fyai_event_now_ms() - start < 900);
	FYAI_TCHECK(wt_is(params_of(req), "cursor", "p1"));

	/* A short interval is not taken as it is. */
	start = fyai_event_now_ms();
	wt_reply(&w, req, "{\"events\":[],\"nextPollMs\":100}");
	req = wt_expect(&w, "events/poll");
	FYAI_TCHECK(fyai_event_now_ms() - start >= 900);
	FYAI_TCHECK(wt_is(params_of(req), "cursor", "p1"));

	/* More than fits: the cursor stays, and the page comes again. */
	f->credits = 1;
	f->consume = true;
	wt_reply(&w, req, "{\"events\":[{\"name\":\"tick\",\"eventId\":\"c\"},"
		 "{\"name\":\"tick\",\"eventId\":\"d\"}],\"cursor\":\"p2\","
		 "\"nextPollMs\":100}");
	wt_quiet(&w, 200);
	FYAI_TCHECK(f->paused == 1 && !f->credits);
	f->consume = false;
	f->credits = 8;
	fyai_mcp_server_room(f->server);
	req = wt_expect(&w, "events/poll");
	FYAI_TCHECK(wt_is(params_of(req), "cursor", "p1"));

	wt_fail(&w, req);
	FYAI_TCHECK(wt_warned(&t, "polling 'tick' failed"));
	wt_quiet(&w, 200);
	source_close(&t, &w);
	return 0;
}

int mcp_events_window(void)
{
	struct wt t;
	struct wt_wire w;
	struct fyai_mcp_feed *f;
	fy_generic req, again;

	source_open(&t, &w, WT_EVENTS_CAP, "", KIND_MSG);
	req = wt_expect(&w, "events/stream");
	wt_stream(&w, req, EVENT, "\"name\":\"msg\",\"eventId\":\"e1\","
		  "\"cursor\":\"c1\"");
	f = wt_feed(&t, "src");

	f->credits = 0;
	FYAI_TCHECK(fyai_mcp_server_full(f->server));
	FYAI_TCHECK(f->paused == 1);
	/* A second time changes nothing. */
	FYAI_TCHECK(fyai_mcp_server_full(f->server));
	FYAI_TCHECK(f->paused == 1);
	/* What the old stream still sends is not taken. */
	wt_stream(&w, req, EVENT, "\"name\":\"msg\",\"eventId\":\"e2\"");
	FYAI_TCHECK(f->received == 1);
	wt_take(&w, 50);	/* a cancel may be told */
	wt_quiet(&w, 700);

	/* Fewer than half of the places are free: the streams wait. */
	f->credits = 3;
	fyai_mcp_server_room(f->server);
	wt_quiet(&w, 200);
	f->credits = 4;
	fyai_mcp_server_room(f->server);
	again = wt_expect(&w, "events/stream");
	FYAI_TCHECK(wt_is(params_of(again), "cursor", "c1"));
	wt_stream(&w, again, EVENT, "\"name\":\"msg\",\"eventId\":\"e2\"");
	FYAI_TCHECK(f->received == 2);

	/* A kind that appears while the window is full starts with the rest. */
	f->credits = 0;
	FYAI_TCHECK(fyai_mcp_server_full(f->server));
	wt_take(&w, 50);	/* a cancel may be told */
	wt_notify(&w, "notifications/events/list_changed", "{}");
	req = wt_expect(&w, "events/list");
	wt_reply(&w, req, "{\"events\":[" KIND_MSG "," KIND_TICK "]}");
	wt_quiet(&w, 200);
	f->credits = 8;
	fyai_mcp_server_room(f->server);
	req = wt_take(&w, WT_BOUND_MS);
	again = wt_take(&w, WT_BOUND_MS);
	FYAI_TCHECK(wt_is(req, "method", "events/poll") ||
		    wt_is(again, "method", "events/poll"));
	FYAI_TCHECK(wt_is(req, "method", "events/stream") ||
		    wt_is(again, "method", "events/stream"));
	source_close(&t, &w);
	return 0;
}

int mcp_events_relist(void)
{
	struct wt t;
	struct wt_wire w;
	struct fyai_mcp_feed *f;
	fy_generic msg, poll, list, req;
	unsigned int published;

	source_open(&t, &w, WT_EVENTS_CAP, "", KIND_MSG "," KIND_TICK);
	/* The newest kind is subscribed first or last: take both. */
	msg = wt_take(&w, WT_BOUND_MS);
	poll = wt_take(&w, WT_BOUND_MS);
	if (!wt_is(msg, "method", "events/stream")) {
		req = msg;
		msg = poll;
		poll = req;
	}
	FYAI_TCHECK(wt_is(msg, "method", "events/stream"));
	FYAI_TCHECK(wt_is(poll, "method", "events/poll"));
	wt_reply(&w, poll, "{\"events\":[],\"nextPollMs\":300000}");
	f = wt_feed(&t, "src");

	/* Two pages: "msg" is polled now, "tick" is gone, "new" is pushed. */
	published = t.published;
	wt_notify(&w, "notifications/events/list_changed", "{}");
	list = wt_expect(&w, "events/list");
	FYAI_TCHECK(fy_is_invalid(fy_get(params_of(list), "cursor",
					 fy_invalid)));
	wt_reply(&w, list, "{\"events\":[{\"name\":\"msg\","
		 "\"delivery\":[\"poll\"]}],\"nextCursor\":\"2\"}");
	list = wt_expect(&w, "events/list");
	FYAI_TCHECK(wt_is(params_of(list), "cursor", "2"));
	/* The old list stays until the last page. */
	FYAI_TCHECK(fy_is_valid(fy_get(f->kinds, "tick", fy_invalid)));
	wt_reply(&w, list, "{\"events\":[{\"name\":\"new\"}]}");
	FYAI_TCHECK(fy_is_invalid(fy_get(f->kinds, "tick", fy_invalid)));
	FYAI_TCHECK(fy_is_valid(fy_get(f->kinds, "new", fy_invalid)));
	FYAI_TCHECK(t.published > published);
	msg = wt_take(&w, WT_BOUND_MS);
	poll = wt_take(&w, WT_BOUND_MS);
	if (!wt_is(msg, "method", "events/stream")) {
		req = msg;
		msg = poll;
		poll = req;
	}
	FYAI_TCHECK(wt_is(params_of(msg), "name", "new"));
	FYAI_TCHECK(wt_is(params_of(poll), "name", "msg"));
	wt_reply(&w, poll, "{\"events\":[],\"nextPollMs\":300000}");

	/* A change while a list is in flight lists once more. */
	wt_notify(&w, "notifications/events/list_changed", "{}");
	list = wt_expect(&w, "events/list");
	wt_notify(&w, "notifications/events/list_changed", "{}");
	wt_quiet(&w, 50);
	wt_reply(&w, list, "{\"events\":[{\"name\":\"new\"}]}");
	list = wt_expect(&w, "events/list");
	FYAI_TCHECK(fy_is_invalid(fy_get(f->kinds, "msg", fy_invalid)));

	/* A list that fails leaves the old kinds. */
	wt_fail(&w, list);
	FYAI_TCHECK(wt_warned(&t, "could not be listed; the old ones stay"));
	FYAI_TCHECK(fy_len(f->kinds) == 1);
	wt_quiet(&w, 100);
	source_close(&t, &w);
	return 0;
}

#define TOOL_REPLY \
	"{\"name\":\"reply\",\"description\":\"Say something.\"," \
	"\"inputSchema\":{\"type\":\"object\",\"properties\":{" \
	"\"channel\":{\"type\":\"string\"},\"text\":{\"type\":\"string\"}}," \
	"\"required\":[\"channel\",\"text\"]}}"

#define KIND_ACT \
	"{\"name\":\"msg\",\"_meta\":{\"" FYMCP_META_KIND "\":{\"actions\":{" \
	"\"reply\":{\"bind\":{\"channel\":\"/channel\"}}," \
	"\"ghost\":{\"bind\":{\"x\":\"nope\"}}}}}}"

/* Call mcp__src__reply and give the frame that the server gets. */
static fy_generic answer(struct wt *t, struct wt_wire *w, const char *args,
			 bool *okp)
{
	struct fyai_mcp_call_request *r = wt_call(t, "mcp__src__reply", args);
	fy_generic req = wt_take(w, 100), result;

	if (fy_is_valid(req)) {
		FYAI_TCHECK(wt_is(req, "method", "tools/call"));
		wt_reply(w, req, "{\"content\":[{\"type\":\"text\","
			 "\"text\":\"sent\"}]}");
	}
	result = wt_collect(t, r, okp);
	return fy_is_valid(req) ? params_of(req) : result;
}

int mcp_events_actions(void)
{
	struct wt t;
	struct wt_wire w;
	struct fyai_mcp_feed *f;
	fy_generic stream, fn, p, schema;
	char *line = NULL, *tool;
	size_t len = 0;
	bool ok;
	FILE *fp;

	source_open(&t, &w, WT_EVENTS_CAP, TOOL_REPLY "," WT_ECHO, KIND_ACT);
	stream = wt_expect(&w, "events/stream");
	f = wt_feed(&t, "src");
	FYAI_TCHECK(wt_warned(&t, "binds the tool 'ghost', which it does not"));
	FYAI_TCHECK(wt_warned(&t, "binds 'x' to a value that is not a JSON"));

	/* The bound argument is not the model's; `event` is. */
	fn = fy_get(fy_get_at(fyai_mcp_tools(&t.mcp), 0), "function");
	FYAI_TCHECK(wt_is(fn, "name", "mcp__src__reply"));
	schema = fy_get(fn, "parameters");
	FYAI_TCHECK(fy_is_invalid(fy_get(fy_get(schema, "properties"),
					 "channel", fy_invalid)));
	FYAI_TCHECK(fy_is_valid(fy_get(fy_get(schema, "properties"),
				       "event", fy_invalid)));
	FYAI_TCHECK(fy_len(fy_get(schema, "required")) == 1);
	FYAI_TCHECK(strstr(fy_get(fn, "description", ""),
			   "answers an event of msg"));
	fn = fy_get(fy_get_at(fyai_mcp_tools(&t.mcp), 1), "function");
	FYAI_TCHECK(!wt_holds(&t, fn, "\"event\""));

	tool = fyai_mcp_server_action_tool(f->server, "msg", "reply");
	FYAI_TCHECK(tool && !strcmp(tool, "mcp__src__reply"));
	free(tool);
	FYAI_TCHECK(!fyai_mcp_server_action_tool(f->server, "msg", "echo"));
	fp = open_memstream(&line, &len);
	FYAI_TCHECK(fp);
	fyai_mcp_server_answer_line(f->server, fp, "msg", "e9");
	fyai_mcp_server_answer_line(f->server, fp, "none", "e9");
	fclose(fp);
	FYAI_TCHECK(!strcmp(line, "\nAnswer with mcp__src__reply, "
		"mcp__src__ghost and event \"e9\"; the event fills where it "
		"goes."));
	free(line);

	/* No event is open. */
	p = answer(&t, &w, "{\"text\":\"hi\"}", &ok);
	FYAI_TCHECK(!ok && wt_holds(&t, p, "no event that reply answers"));

	wt_stream(&w, stream, EVENT, "\"name\":\"msg\",\"eventId\":\"e1\","
		  "\"data\":{\"channel\":\"C1\"}");
	p = answer(&t, &w, "{\"text\":\"hi\",\"channel\":\"X\"}", &ok);
	FYAI_TCHECK(ok && wt_is(fy_get(p, "arguments"), "channel", "C1"));
	FYAI_TCHECK(wt_is(fy_get(p, "arguments"), "text", "hi"));
	FYAI_TCHECK(wt_is(p, "name", "reply"));
	FYAI_TCHECK(f->rec[0].answered);

	/* Two open events need a name. */
	wt_stream(&w, stream, EVENT, "\"name\":\"msg\",\"eventId\":\"e2\","
		  "\"data\":{\"channel\":\"C2\"}");
	wt_stream(&w, stream, EVENT, "\"name\":\"msg\",\"eventId\":\"e3\","
		  "\"data\":{}");
	p = answer(&t, &w, "{\"text\":\"hi\"}", &ok);
	FYAI_TCHECK(!ok && wt_holds(&t, p, "e2, e3 are open"));
	p = answer(&t, &w, "{\"text\":\"hi\",\"event\":\"zz\"}", &ok);
	FYAI_TCHECK(!ok && wt_holds(&t, p, "no event 'zz'"));
	p = answer(&t, &w, "{\"text\":\"hi\",\"event\":\"e3\"}", &ok);
	FYAI_TCHECK(!ok && wt_holds(&t, p, "has no value for channel"));
	p = answer(&t, &w, "{\"text\":\"yo\",\"event\":\"e2\"}", &ok);
	FYAI_TCHECK(ok && wt_is(fy_get(p, "arguments"), "channel", "C2"));
	FYAI_TCHECK(fy_is_invalid(fy_get(fy_get(p, "arguments"), "event",
					 fy_invalid)));
	FYAI_TCHECK(f->rec[1].answered && !f->rec[2].answered);
	source_close(&t, &w);
	return 0;
}

int mcp_events_outcome(void)
{
	struct wt t;
	struct wt_wire w;
	struct fyai_mcp_feed *f;
	fy_generic p;

	source_open(&t, &w, WT_DELIVERY_CAP, "", KIND_MSG);
	wt_expect(&w, "events/stream");
	f = wt_feed(&t, "src");
	FYAI_TCHECK(fyai_mcp_server_connected(f->server));
	FYAI_TCHECK(fyai_mcp_server_feed(&t.mcp, "src") == f);
	FYAI_TCHECK(!fyai_mcp_server_feed(&t.mcp, "nobody"));

	fyai_mcp_server_outcome(f->server, t.gb, "e1", "done", "c1", "b1",
				"why");
	p = params_of(wt_expect(&w, FYMCP_NOTIFY_OUTCOME));
	FYAI_TCHECK(wt_is(p, "eventId", "e1") && wt_is(p, "outcome", "done"));
	FYAI_TCHECK(wt_is(p, "cursor", "c1") && wt_is(p, "branch", "b1"));
	FYAI_TCHECK(wt_is(p, "reason", "why"));
	fyai_mcp_server_rejected(f->server, t.gb, "e2",
				 wt_json(&t, "[\"bad\"]"));
	p = params_of(wt_expect(&w, FYMCP_NOTIFY_OUTCOME));
	FYAI_TCHECK(wt_is(p, "outcome", "rejected"));
	FYAI_TCHECK(fy_len(fy_get(p, "problems")) == 1);
	/* Without an id there is nothing to say. */
	fyai_mcp_server_outcome(f->server, t.gb, NULL, "done", NULL, NULL,
				NULL);
	fyai_mcp_server_rejected(f->server, t.gb, NULL, fy_seq_empty);
	wt_quiet(&w, 50);
	source_close(&t, &w);

	/* A server without the delivery extension is told nothing. */
	source_open(&t, &w, WT_EVENTS_CAP, "", KIND_MSG);
	wt_expect(&w, "events/stream");
	f = wt_feed(&t, "src");
	fyai_mcp_server_outcome(f->server, t.gb, "e1", "done", NULL, NULL, NULL);
	fyai_mcp_server_rejected(f->server, t.gb, "e1", fy_seq_empty);
	wt_quiet(&w, 50);
	source_close(&t, &w);
	return 0;
}

int mcp_events_listen(void)
{
	struct wt t;
	struct wt_wire w;
	fy_generic listen, req;
	fyai_event_ms_t start;
	unsigned int published;

	source_open(&t, &w, "\"tools\":{\"listChanged\":true}," WT_EVENTS_CAP,
		    WT_ECHO, KIND_MSG);
	wt_expect(&w, "events/stream");
	listen = wt_expect(&w, "subscriptions/listen");
	FYAI_TCHECK(fy_get(fy_get(params_of(listen), "notifications"),
			   "toolsListChanged", false));
	wt_stream(&w, listen, "notifications/subscriptions/acknowledged", "");
	wt_quiet(&w, 50);

	published = t.published;
	wt_stream(&w, listen, "notifications/tools/list_changed", "");
	req = wt_expect(&w, "tools/list");
	wt_reply(&w, req, "{\"tools\":[" WT_ECHO ",{\"name\":\"more\"}]}");
	FYAI_TCHECK(t.published > published);
	FYAI_TCHECK(wt_holds(&t, fyai_mcp_tools(&t.mcp), "mcp__src__more"));

	/* The server ends the listen: it is asked for again, a bit later. */
	start = fyai_event_now_ms();
	wt_reply(&w, listen, "{}");
	listen = wt_expect(&w, "subscriptions/listen");
	FYAI_TCHECK(fyai_event_now_ms() - start >= 400);
	/* What changed while none listened is listed on the new one. */
	wt_stream(&w, listen, "notifications/subscriptions/acknowledged", "");
	req = wt_expect(&w, "tools/list");
	wt_reply(&w, req, "{\"tools\":[]}");
	FYAI_TCHECK(!fy_len(fyai_mcp_tools(&t.mcp)));
	source_close(&t, &w);
	return 0;
}

/* A configured stdio source whose stream goes silent is subscribed again. */
int mcp_events_silent(void)
{
	struct wt t;
	struct wt_wire w;
	fy_generic entry, req, cancel, again;
	fyai_event_ms_t start;

	wt_open(&t);
	entry = wt_stdio_entry(&t, &w, "std");
	entry = wt_with(&t, entry, "{\"events\":true,\"heartbeat\":1,"
			"\"protocol\":\"modern\",\"event_window\":5,"
			"\"event_policy\":{\"msg\":{\"principal\":\"me\"}}}");
	FYAI_TCHECK(!fyai_mcp_add(&t.mcp, "std", entry));
	wt_modern_up(&w, WT_EVENTS_CAP, "");
	wt_events_list(&w, "{\"name\":\"msg\",\"_meta\":{\""
		       FYMCP_META_KIND "\":{\"principal\":\"them\"}}}");
	req = wt_expect(&w, "events/stream");
	/* What the user set for the kind wins over the server. */
	FYAI_TCHECK(wt_is(fy_get(wt_feed(&t, "std")->kinds, "msg"),
			  "principal", "me"));
	FYAI_TCHECK(fy_get(params_of(req), "heartbeatMs", 0LL) == 1000);
	FYAI_TCHECK(wt_feed(&t, "std")->window_set == 5);
	FYAI_TCHECK(wt_feed(&t, "std")->per_kind);
	start = fyai_event_now_ms();
	cancel = wt_expect(&w, "notifications/cancelled");
	FYAI_TCHECK(fyai_event_now_ms() - start >= 2500);
	FYAI_TCHECK(fy_get(params_of(cancel), "requestId", 0LL) ==
		    fy_get(req, "id", -1LL));
	FYAI_TCHECK(wt_warned(&t, "events of 'msg' went silent"));
	again = wt_expect(&w, "events/stream");
	FYAI_TCHECK(fy_get(again, "id", 0LL) != fy_get(req, "id", 0LL));
	source_close(&t, &w);
	return 0;
}

/* The Events extension is not of the legacy protocol, nor taken unasked. */
int mcp_events_legacy(void)
{
	struct wt t;
	struct wt_wire w;
	struct fyai_mcp_feed *f;

	wt_open(&t);
	FYAI_TCHECK(!fyai_mcp_add(&t.mcp, "old",
		wt_with(&t, wt_stdio_entry(&t, &w, "old"),
			"{\"events\":true,\"protocol\":\"legacy\"}")));
	wt_legacy_up(&w, "", WT_ECHO);
	f = wt_feed(&t, "old");
	FYAI_TCHECK(wt_warned(&t, "speaks only the legacy protocol"));
	FYAI_TCHECK(!f->listed);
	FYAI_TCHECK(!fyai_mcp_server_feed(&t.mcp, "old"));
	FYAI_TCHECK(!fyai_mcp_server_full(f->server));
	wt_notify(&w, "notifications/events/list_changed", "{}");
	wt_quiet(&w, 100);
	source_close(&t, &w);

	/* A modern server without the extension. */
	wt_open(&t);
	t.sources = wt_json(&t, "{\"src\":{}}");
	wt_attach(&t, &w, "src");
	wt_modern_up(&w, "", WT_ECHO);
	FYAI_TCHECK(wt_warned(&t, "does not declare the events extension"));
	wt_quiet(&w, 100);
	source_close(&t, &w);
	return 0;
}
