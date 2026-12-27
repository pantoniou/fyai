/*
 * fyai_mcp_channel_test.c - tests of channel servers
 *
 * Copyright (c) 2026 Pantelis Antoniou
 * SPDX-License-Identifier: MIT
 */

#include "fyai_mcp_channel.h"
#include "fyai_mcp_wire_test.h"
#include "fyai_test_registry.h"

FYAI_TEST_ENTRY(mcp_channel, state, mcp_channel_state)
FYAI_TEST_ENTRY(mcp_channel, record, mcp_channel_record)
FYAI_TEST_ENTRY(mcp_channel, backlog, mcp_channel_backlog)
FYAI_TEST_ENTRY(mcp_channel, events, mcp_channel_events)
FYAI_TEST_ENTRY(mcp_channel, offered, mcp_channel_offered)

#define CAP "\"experimental\":{\"" FYMCP_CHANNEL_CAP "\":{}}"

static struct fy_generic_builder *new_gb(void)
{
	struct fy_generic_builder_cfg cfg = {
		.flags = FYGBCF_SCHEMA_AUTO | FYGBCF_SCOPE_LEADER,
	};
	struct fy_generic_builder *gb = fy_generic_builder_create(&cfg);

	FYAI_TCHECK(gb);
	return gb;
}

int mcp_channel_state(void)
{
	struct fymcp_channel *ch = fymcp_channel_create();

	FYAI_TCHECK(ch);
	/* No channel reads as none, and takes nothing. */
	FYAI_TCHECK(fymcp_channel_state_get(NULL) == FYMCP_CHAN_NONE);
	fymcp_channel_state_set(NULL, FYMCP_CHAN_ACTIVE);
	fymcp_channel_set_epoch(NULL, 1);
	fymcp_channel_lose(NULL);
	fymcp_channel_release(NULL);
	fymcp_channel_destroy(NULL);
	FYAI_TCHECK(!fymcp_channel_lost(NULL) && !fymcp_channel_queued(NULL));

	FYAI_TCHECK(!fymcp_channel_configured(ch));
	fymcp_channel_state_set(ch, FYMCP_CHAN_OFFERED);
	FYAI_TCHECK(!fymcp_channel_configured(ch) && !fymcp_channel_active(ch));
	fymcp_channel_state_set(ch, FYMCP_CHAN_WANTED);
	FYAI_TCHECK(fymcp_channel_configured(ch) && !fymcp_channel_active(ch));
	fymcp_channel_state_set(ch, FYMCP_CHAN_ACTIVE);
	FYAI_TCHECK(fymcp_channel_configured(ch) && fymcp_channel_active(ch));
	fymcp_channel_lose(ch);
	fymcp_channel_lose(ch);
	FYAI_TCHECK(fymcp_channel_lost(ch) == 2);
	fymcp_channel_destroy(ch);
	return 0;
}

int mcp_channel_record(void)
{
	struct fy_generic_builder *gb = new_gb();
	struct fymcp_channel *ch = fymcp_channel_create();
	fy_generic kind, r, meta;
	bool cut = true;
	char *text;
	const char *content;

	kind = fymcp_channel_kind(gb, fy_invalid, fy_invalid);
	FYAI_TCHECK(wt_is(kind, "name", FYMCP_CHANNEL_KIND));
	FYAI_TCHECK(fy_get(kind, "durable", false));
	FYAI_TCHECK(wt_is(fy_get(kind, "render"), "text", "content"));
	FYAI_TCHECK(fy_is_invalid(fy_get(kind, "principal", fy_invalid)));
	/* The entry gives the sender, the policy the room. */
	kind = fymcp_channel_kind(gb,
		fy_mapping(gb, "principal", "p", "conversation", "c",
			   "actions", "a", "render", "r", "durable", false,
			   "other", 1),
		fy_mapping(gb, "overflow", "drop", "depth", 3, "other", 1));
	FYAI_TCHECK(wt_is(kind, "principal", "p"));
	FYAI_TCHECK(wt_is(kind, "conversation", "c"));
	FYAI_TCHECK(wt_is(kind, "actions", "a"));
	FYAI_TCHECK(wt_is(kind, "render", "r"));
	FYAI_TCHECK(!fy_get(kind, "durable", true));
	FYAI_TCHECK(wt_is(kind, "overflow", "drop"));
	FYAI_TCHECK(fy_get(kind, "depth", 0LL) == 3);
	FYAI_TCHECK(fy_is_invalid(fy_get(kind, "other", fy_invalid)));

	fymcp_channel_set_epoch(ch, 42);
	r = fymcp_channel_record(ch, gb, fy_mapping(gb, "content", "hi",
		"meta", fy_mapping(gb, "chat_id", "7", "bad-key", "x",
				   "", "y", "num", 5)), &cut);
	FYAI_TCHECK(!cut);
	FYAI_TCHECK(wt_is(r, "kind", "channel") && wt_is(r, "id", "ch-42-1"));
	FYAI_TCHECK(wt_is(fy_get(r, "data"), "content", "hi"));
	meta = fy_get(fy_get(r, "data"), "meta");
	FYAI_TCHECK(fy_len(meta) == 1 && wt_is(meta, "chat_id", "7"));
	r = fymcp_channel_record(ch, gb, fy_mapping(gb, "content", "again"),
				 &cut);
	FYAI_TCHECK(wt_is(r, "id", "ch-42-2"));
	FYAI_TCHECK(!fy_len(fy_get(fy_get(r, "data"), "meta")));
	FYAI_TCHECK(fy_is_invalid(fymcp_channel_record(ch, gb,
		fy_mapping(gb, "content", 5), &cut)));
	FYAI_TCHECK(fy_is_invalid(fymcp_channel_record(ch, gb, fy_map_empty,
						       &cut)));

	/* The cut is not within a character: the two bytes of one go. */
	text = malloc(FYMCP_CHANNEL_CONTENT_MAX + 16);
	FYAI_TCHECK(text);
	memset(text, 'a', FYMCP_CHANNEL_CONTENT_MAX - 1);
	strcpy(text + FYMCP_CHANNEL_CONTENT_MAX - 1, "\xc3\xa9zz");
	r = fymcp_channel_record(ch, gb, fy_mapping(gb, "content",
		(const char *)text), &cut);
	FYAI_TCHECK(cut);
	content = fy_get(fy_get(r, "data"), "content", "");
	FYAI_TCHECK(strlen(content) == FYMCP_CHANNEL_CONTENT_MAX - 1);
	FYAI_TCHECK(content[strlen(content) - 1] == 'a');
	free(text);

	fymcp_channel_destroy(ch);
	fy_generic_builder_destroy(gb);
	return 0;
}

int mcp_channel_backlog(void)
{
	struct fy_generic_builder *gb = new_gb();
	struct fymcp_channel *ch = fymcp_channel_create();
	unsigned int i;
	fy_generic r;

	FYAI_TCHECK(fy_is_invalid(fymcp_channel_pop(ch, gb)));
	for (i = 0; i < FYMCP_CHANNEL_BACKLOG_MAX; i++)
		FYAI_TCHECK(!fymcp_channel_push(ch, gb,
			    fy_mapping(gb, "n", (long long)i)));
	FYAI_TCHECK(fymcp_channel_push(ch, gb, fy_map_empty) == 1);
	FYAI_TCHECK(fymcp_channel_queued(ch) == FYMCP_CHANNEL_BACKLOG_MAX);
	r = fymcp_channel_pop(ch, gb);
	FYAI_TCHECK(fy_get(r, "n", -1LL) == 0);
	r = fymcp_channel_pop(ch, gb);
	FYAI_TCHECK(fy_get(r, "n", -1LL) == 1);
	FYAI_TCHECK(fymcp_channel_queued(ch) == FYMCP_CHANNEL_BACKLOG_MAX - 2);
	fymcp_channel_release(ch);
	FYAI_TCHECK(!fymcp_channel_queued(ch));
	FYAI_TCHECK(fy_is_invalid(fymcp_channel_pop(ch, gb)));
	/* It takes messages again. */
	FYAI_TCHECK(!fymcp_channel_push(ch, gb, fy_mapping(gb, "n", 9)));
	FYAI_TCHECK(fy_get(fymcp_channel_pop(ch, gb), "n", -1LL) == 9);
	FYAI_TCHECK(!fymcp_channel_push(ch, gb, fy_map_empty));

	fymcp_channel_destroy(ch);
	fy_generic_builder_destroy(gb);
	return 0;
}

/* A stdio server @name of the entry members @extra, up to its tools. */
static void channel_up(struct wt *t, struct wt_wire *w, const char *name,
		       const char *extra, const char *caps)
{
	FYAI_TCHECK(!fyai_mcp_add(&t->mcp, name,
		wt_with(t, wt_stdio_entry(t, w, name), extra)));
	wt_legacy_up(w, caps, WT_ECHO);
	fyai_mcp_publish_tools(&t->mcp);
}

static void message(struct wt_wire *w, const char *text)
{
	char params[128];

	snprintf(params, sizeof(params), "{\"content\":\"%s\"}", text);
	wt_notify(w, FYMCP_CHANNEL_NOTIFY, params);
}

static bool last_says(struct wt *t, struct fyai_mcp_feed *f, const char *text)
{
	fy_generic data = fy_get(wt_json(t, f->last), "data");

	return wt_is(data, "content", text);
}

int mcp_channel_events(void)
{
	struct wt t;
	struct wt_wire w;
	struct fyai_mcp_feed *f;
	fy_generic row, fn;
	char text[32];
	unsigned int i;

	wt_open(&t);
	channel_up(&t, &w, "chat", "{\"channel\":true,"
		"\"event_policy\":{\"channel\":{\"depth\":2}}}", CAP);
	f = wt_feed(&t, "chat");
	FYAI_TCHECK(f->listed && f->refills == 1 && f->distrusted);
	FYAI_TCHECK(fy_get(fy_get(f->kinds, "channel"), "depth", 0LL) == 2);
	FYAI_TCHECK(fyai_mcp_is_source(&t.mcp, "chat"));
	FYAI_TCHECK(fyai_mcp_source_up(&t.mcp, "chat"));
	row = wt_row(fyai_mcp_status_data(&t.mcp, t.gb), "chat");
	FYAI_TCHECK(wt_is(row, "channel", "on"));
	/* The model is told what a message of the channel looks like. */
	fn = fy_get(fy_get_at(fyai_mcp_tools(&t.mcp), 0), "function");
	FYAI_TCHECK(strstr(fy_get(fn, "description", ""), "`chat/channel`"));

	message(&w, "m0");
	FYAI_TCHECK(f->received == 1 && last_says(&t, f, "m0"));
	wt_notify(&w, FYMCP_CHANNEL_NOTIFY, "{}");
	FYAI_TCHECK(wt_warned(&t, "channel message with no text content"));
	row = wt_row(fyai_mcp_sources_rows(&t.mcp, t.gb), "chat");
	FYAI_TCHECK(fy_get(row, "lost", 0LL) == 1);
	FYAI_TCHECK(fy_is_invalid(fy_get(row, "waiting", fy_invalid)));
	/* A channel holds its messages: it is not paused. */
	FYAI_TCHECK(!fyai_mcp_server_full(f->server));
	/* It has no events/ methods, whatever it sends. */
	wt_notify(&w, "notifications/events/list_changed", "{}");
	wt_quiet(&w, 50);

	/* With no room the messages wait, and go in their order. */
	f->credits = 0;
	message(&w, "m1");
	message(&w, "m2");
	row = wt_row(fyai_mcp_sources_rows(&t.mcp, t.gb), "chat");
	FYAI_TCHECK(fy_get(row, "waiting", 0LL) == 2);
	FYAI_TCHECK(f->received == 1);
	f->credits = 1;
	fyai_mcp_server_room(f->server);
	fyai_mcp_server_room(f->server);
	wt_run(&t, 50);
	FYAI_TCHECK(f->received == 2 && last_says(&t, f, "m1"));
	/* One that comes now is behind the one that waits. */
	f->credits = 1;
	message(&w, "m3");
	wt_run(&t, 50);
	FYAI_TCHECK(f->received == 3 && last_says(&t, f, "m2"));
	f->credits = 5;
	fyai_mcp_server_room(f->server);
	wt_run(&t, 50);
	FYAI_TCHECK(f->received == 4 && last_says(&t, f, "m3"));

	/* A full backlog loses what comes. */
	f->credits = 0;
	for (i = 0; i < 256; i++) {
		snprintf(text, sizeof(text), "n%u", i);
		dprintf(w.down, "{\"jsonrpc\":\"2.0\",\"method\":\""
			FYMCP_CHANNEL_NOTIFY "\",\"params\":"
			"{\"content\":\"%s\"}}\n", text);
	}
	message(&w, "over");
	wt_run(&t, 300);
	row = wt_row(fyai_mcp_sources_rows(&t.mcp, t.gb), "chat");
	FYAI_TCHECK(fy_get(row, "waiting", 0LL) == 256);
	FYAI_TCHECK(fy_get(row, "lost", 0LL) == 2);
	FYAI_TCHECK(wt_warned(&t, "too many wait for a turn"));

	wt_close(&t);
	wt_wire_close(&w);
	return 0;
}

int mcp_channel_offered(void)
{
	struct wt t;
	struct wt_wire off, none, lack, who;
	struct fyrpc_conn *conn = NULL;
	struct wt_wire tun = { .t = &t };
	fy_generic rows, row, servers;

	wt_open(&t);
	channel_up(&t, &off, "off", "{}", CAP);
	channel_up(&t, &none, "none", "{}", "");
	channel_up(&t, &lack, "lack", "{\"channel\":{\"principal\":\"p\"}}", "");
	rows = fyai_mcp_status_data(&t.mcp, t.gb);
	row = wt_row(rows, "off");
	FYAI_TCHECK(wt_is(row, "channel", "not enabled"));
	FYAI_TCHECK(!fyai_mcp_is_source(&t.mcp, "off"));
	row = wt_row(rows, "none");
	FYAI_TCHECK(fy_is_invalid(fy_get(row, "channel", fy_invalid)));
	row = wt_row(rows, "lack");
	FYAI_TCHECK(wt_is(row, "channel", "not offered"));
	FYAI_TCHECK(wt_warned(&t, "declares no claude/channel capability"));

	/* What was not asked for is counted, not taken. */
	message(&off, "x");
	message(&none, "x");
	FYAI_TCHECK(!wt_feed(&t, "off")->received);
	FYAI_TCHECK(!wt_feed(&t, "none")->received);

	/* A channel is a stdio server. */
	FYAI_TCHECK(!fyai_mcp_add(&t.mcp, "web", wt_json(&t,
		"{\"endpoint\":\"http://127.0.0.1:1/\",\"channel\":true}")));
	FYAI_TCHECK(wt_warned(&t, "a channel is a stdio server"));
	/* It speaks the legacy protocol without the extension. */
	FYAI_TCHECK(!fyai_mcp_add(&t.mcp, "who",
		wt_with(&t, wt_stdio_entry(&t, &who, "who"),
			"{\"channel\":true,\"events\":true,\"trust\":{}}")));
	FYAI_TCHECK(wt_warned(&t, "without the Events extension"));
	wt_expect(&who, "initialize");
	FYAI_TCHECK(!wt_feed(&t, "who")->distrusted);
	wt_close(&t);
	wt_wire_close(&off);
	wt_wire_close(&none);
	wt_wire_close(&lack);
	wt_wire_close(&who);

	/*
	 * Who may not ask a user starts no channel server, and none that the
	 * controller gave.
	 */
	wt_open(&t);
	t.may_ask = false;
	servers = fy_mapping(t.gb,
		"chat", wt_json(&t, "{\"command\":\"true\",\"channel\":true}"),
		"ctl", wt_json(&t, "{\"command\":\"true\"}"),
		"att", wt_json(&t, "{\"attach\":true}"),
		"odd", 5);
	t.servers = servers;
	t.controller = wt_json(&t, "{\"ctl\":{}}");
	FYAI_TCHECK(!fyai_mcp_start(&t.mcp));
	FYAI_TCHECK(!t.mcp.conns);
	FYAI_TCHECK(wt_warned(&t, "'odd' configuration is not a mapping"));
	FYAI_TCHECK(!fyai_mcp_add_tunnel(&t.mcp, "tun", wt_send, &tun, &conn));
	wt_close(&t);
	wt_wire_close(&tun);
	return 0;
}
