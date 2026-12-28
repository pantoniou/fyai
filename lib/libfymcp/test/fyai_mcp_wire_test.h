/*
 * fyai_mcp_wire_test.h - a host and scripted servers for the MCP client tests
 *
 * The client runs on a host whose feed records what it is told. A server is
 * scripted by the test on a "wire": the frames that the client sends are
 * queued, and the test takes each one and answers it. A wire is a tunnel, an
 * attached source, or a stdio server whose process only relays its pipes to
 * two FIFOs of the test.
 *
 * Copyright (c) 2026 Pantelis Antoniou
 * SPDX-License-Identifier: MIT
 */

#ifndef FYAI_MCP_WIRE_TEST_H
#define FYAI_MCP_WIRE_TEST_H

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <curl/curl.h>

#include "fyai_curl.h"
#include "fyai_event.h"
#include "fyai_json.h"
#include "fyai_jsonrpc.h"
#include "fyai_loop.h"
#include "fyai_mcp.h"
#include "fyai_mcp_host_ops.h"
#include "fyai_mcp_proto.h"
#include "fyai_test.h"
#include "fyai_transient.h"
#include "libfydiag.h"

#define WT_BOUND_MS	10000
#define WT_FEEDS	8
#define WT_RECORDS	8

#define WT_EVENTS_CAP \
	"\"extensions\":{\"" FYMCP_EXT_EVENTS "\":{}}"
#define WT_DELIVERY_CAP \
	"\"extensions\":{\"" FYMCP_EXT_EVENTS "\":{},\"" FYMCP_EXT_DELIVERY "\":{}}"
#define WT_ECHO \
	"{\"name\":\"echo\",\"inputSchema\":{\"type\":\"object\"}}"

struct wt;

/* The feed of one server, as the host of the test keeps it. */
struct fyai_mcp_feed {
	struct wt *t;
	struct fyai_mcp_ctx *server;
	fy_generic kinds;
	bool listed, per_kind, distrusted;
	long long window_set;
	unsigned int window, credits;
	bool consume;		/* receive() refuses when full, as the core */
	unsigned int paused, refills, drops, releases, inherits;
	unsigned long received;
	char cursor[64];
	char kind_cursor[64];
	char cursor_kind[64];
	char *last;		/* the latest event, as JSON */
	unsigned int nrec;
	struct {
		char id[64], kind[64], data[256];
		bool answered;
	} rec[WT_RECORDS];
};

/* One frame that the client sent. */
struct wt_frame {
	struct wt_frame *next;
	char *json;
};

struct wt_wire {
	struct wt *t;
	char name[32];
	struct fyrpc_conn *conn;	/* of a tunnel */
	bool attached;
	int up, down;			/* FIFOs of a stdio server */
	char upath[160], dpath[160];
	char buf[16384];
	size_t len;
	struct wt_frame *head, *tail;
	unsigned int lost;		/* the lost() of an attach ran */
	bool refuse;			/* send() fails */
};

struct wt {
	struct fyai_diag *diag;
	struct fyai_loop *loop;
	struct fyai_curl_pump *pump;
	struct fy_allocator *allocator;
	struct fy_generic_builder *gb;
	struct fyai_transient transient;
	struct fyai_mcp mcp;
	struct fyai_mcp_feed_ops feed_ops;
	struct fyai_mcp_host host_ops;
	struct fyai_mcp_feed *feeds[WT_FEEDS];
	unsigned int feeds_made, feeds_gone;
	/* The settings. */
	fy_generic servers, sources, sources_attach, controller;
	const char *endpoint;
	bool logging, may_ask, policy_fail;
	const char *stored_cursor;	/* what load_cursor() finds */
	const char *executable;
	const char *token;		/* the variable WT_TOKEN */
	/* What the host saw. */
	unsigned int published, applied, ready;
	int holds;
	char ready_name[32];
	char rows[4096];	/* the latest live rows */
	char log[4096];
	char diags[8192];
	char dir[64];
};

/* ---- the feed -------------------------------------------------------------- */

static struct fyai_mcp_feed *wt_feed_create(void *data, struct fyai_mcp *mc,
					    struct fyai_mcp_ctx *server)
{
	struct wt *t = data;
	struct fyai_mcp_feed *f;
	size_t i;

	(void)mc;
	for (i = 0; i < WT_FEEDS && t->feeds[i]; i++)
		;
	FYAI_TCHECK(i < WT_FEEDS);
	f = calloc(1, sizeof(*f));
	FYAI_TCHECK(f);
	f->t = t;
	f->server = server;
	f->kinds = fy_map_empty;
	f->window = 8;
	f->credits = 8;
	t->feeds[i] = f;
	t->feeds_made++;
	return f;
}

static void wt_feed_destroy(struct fyai_mcp_feed *f)
{
	size_t i;

	if (!f)
		return;
	for (i = 0; i < WT_FEEDS; i++)
		if (f->t->feeds[i] == f)
			f->t->feeds[i] = NULL;
	f->t->feeds_gone++;
	free(f->last);
	free(f);
}

static void wt_feed_drop_waiting(struct fyai_mcp_feed *f)
{
	f->drops++;
}

static void wt_feed_release(struct fyai_mcp_feed *f)
{
	f->releases++;
}

static int wt_feed_policy(struct fyai_mcp_feed *f, fy_generic config)
{
	(void)config;
	return f->t->policy_fail ? -1 : 0;
}

static void wt_feed_distrust(struct fyai_mcp_feed *f)
{
	f->distrusted = true;
}

static void wt_feed_set_window(struct fyai_mcp_feed *f, long long window)
{
	f->window_set = window;
}

static unsigned int wt_feed_window(struct fyai_mcp_feed *f)
{
	return f->window;
}

static unsigned int wt_feed_credits(struct fyai_mcp_feed *f)
{
	return f->credits;
}

static void wt_feed_refill(struct fyai_mcp_feed *f)
{
	f->refills++;
}

static void wt_feed_paused(struct fyai_mcp_feed *f)
{
	f->paused++;
}

static void wt_feed_set_per_kind(struct fyai_mcp_feed *f, bool per_kind)
{
	f->per_kind = per_kind;
}

static void wt_feed_set_kinds(struct fyai_mcp_feed *f, fy_generic kinds,
			      bool listed)
{
	f->kinds = fy_gb_internalize(f->t->gb, kinds);
	f->listed = listed;
}

static fy_generic wt_feed_kinds(struct fyai_mcp_feed *f)
{
	return f->kinds;
}

static bool wt_feed_listed(struct fyai_mcp_feed *f)
{
	return f->listed;
}

/* Each event takes a place of the window, and can be answered. */
static void wt_feed_receive(struct fyai_mcp_feed *f,
			    struct fy_generic_builder *gb, fy_generic params)
{
	const char *json = fyut_emit_json_string(gb, params);
	const char *data;
	fy_generic cursor = fy_get(params, "cursor", fy_invalid);

	if (f->consume && !f->credits) {
		(void)fyai_mcp_server_full(f->server);
		return;
	}
	FYAI_TCHECK(json);
	f->received++;
	free(f->last);
	f->last = strdup(json);
	if (f->credits)
		f->credits--;
	if (fy_is_string(cursor)) {
		snprintf(f->kind_cursor, sizeof(f->kind_cursor), "%s",
			 fy_castp(&cursor, ""));
		snprintf(f->cursor, sizeof(f->cursor), "%s", f->kind_cursor);
		snprintf(f->cursor_kind, sizeof(f->cursor_kind), "%s",
			 fy_get(params, "kind", ""));
	}
	if (f->nrec == WT_RECORDS)
		return;
	data = fyut_emit_json_string(gb, fy_get(params, "data", fy_null));
	snprintf(f->rec[f->nrec].id, sizeof(f->rec[0].id), "%s",
		 fy_get(params, "id", ""));
	snprintf(f->rec[f->nrec].kind, sizeof(f->rec[0].kind), "%s",
		 fy_get(params, "kind", ""));
	snprintf(f->rec[f->nrec].data, sizeof(f->rec[0].data), "%s",
		 data ? data : "null");
	f->nrec++;
}

static int wt_feed_inject(struct fyai_mcp_feed *f, struct fy_generic_builder *gb,
			  const char *kind, const char *id, fy_generic data,
			  const char **idp)
{
	id = id ? id : "made-1";
	wt_feed_receive(f, gb, fy_mapping(gb, "kind", kind, "id", id,
					  "data", data));
	*idp = id;
	return 0;
}

static void wt_feed_load_cursor(struct fyai_mcp_feed *f, const char *name)
{
	(void)name;
	if (f->t->stored_cursor)
		snprintf(f->cursor, sizeof(f->cursor), "%s",
			 f->t->stored_cursor);
}

static const char *wt_feed_cursor(struct fyai_mcp_feed *f)
{
	return f->cursor[0] ? f->cursor : NULL;
}

static const char *wt_feed_kind_cursor(struct fyai_mcp_feed *f,
				       const char *kind)
{
	if (f->per_kind)
		return !strcmp(kind, f->cursor_kind) ? f->kind_cursor : NULL;
	return wt_feed_cursor(f);
}

static void wt_feed_inherit(struct fyai_mcp_feed *f, struct fyai_mcp_feed *old)
{
	f->inherits++;
	f->received = old->received;
	memcpy(f->cursor, old->cursor, sizeof(f->cursor));
}

static void wt_feed_stats(struct fyai_mcp_feed *f,
			  struct fyai_mcp_feed_stats *stats)
{
	memset(stats, 0, sizeof(*stats));
	stats->credits = f->credits;
	stats->received = f->received;
	stats->delivered = f->received;
	stats->paused = f->paused;
	stats->last = f->received ? "the last one" : NULL;
}

static bool wt_feed_record(struct fyai_mcp_feed *f, unsigned int i,
			   struct fyai_mcp_record *r)
{
	if (i >= f->nrec)
		return false;
	r->id = f->rec[i].id;
	r->kind = f->rec[i].kind;
	r->data = f->rec[i].data;
	r->answered = f->rec[i].answered;
	return true;
}

static void wt_feed_answered(struct fyai_mcp_feed *f, const char *id)
{
	unsigned int i;

	for (i = 0; i < f->nrec; i++)
		if (!strcmp(f->rec[i].id, id))
			f->rec[i].answered = true;
}

/* ---- the host -------------------------------------------------------------- */

static void wt_options(void *data, struct fyai_mcp_options *o)
{
	struct wt *t = data;

	o->gb = t->gb;
	o->arena = t->gb;
	o->pump = t->pump;
	o->user_agent = "test";
	o->servers = t->servers;
	o->sources = t->sources;
	o->sources_attach = t->sources_attach;
	o->controller = t->controller;
	o->endpoint = t->endpoint;
	o->protocol = "auto";
	o->protocol_version = "2025-11-25";
	o->timeout = 8;
	o->probe_timeout = 8;
	o->mrtr_rounds = 4;
	o->enabled = false;
	o->logging = t->logging;
}

static struct fyrpc_cfg wt_rpc_cfg(void *data)
{
	struct wt *t = data;
	struct fyrpc_cfg cfg = {
		.diag = t->diag,
		.loop = t->loop,
		.transient = &t->transient,
	};

	return cfg;
}

static __attribute__((format(printf, 3, 4)))
void wt_add(char *buf, size_t size, const char *fmt, ...)
{
	size_t len = strlen(buf);
	va_list ap;

	va_start(ap, fmt);
	vsnprintf(buf + len, size - len, fmt, ap);
	va_end(ap);
}

static void wt_log(void *data, fy_generic record)
{
	struct wt *t = data;

	wt_add(t->log, sizeof(t->log), "%s:%s;", fy_get(record, "event", ""),
	       fy_get(record, "server", ""));
}

static void wt_published(void *data)
{
	struct wt *t = data;

	t->published++;
}

static int wt_apply(void *data)
{
	struct wt *t = data;

	t->applied++;
	return 0;
}

static bool wt_no(void *data)
{
	(void)data;
	return false;
}

static bool wt_may_ask(void *data)
{
	struct wt *t = data;

	return t->may_ask;
}

static void wt_hold(void *data, bool hold)
{
	struct wt *t = data;

	t->holds += hold ? 1 : -1;
}

static const char *wt_env(void *data, const char *name)
{
	struct wt *t = data;

	return !strcmp(name, "WT_TOKEN") ? t->token : NULL;
}

static struct fy_generic_builder *wt_rows_begin(void *data)
{
	struct wt *t = data;

	return t->gb;
}

static void wt_rows_show(void *data, fy_generic rows)
{
	struct wt *t = data;
	const char *json = fyut_emit_json_string(t->gb, rows);

	snprintf(t->rows, sizeof(t->rows), "%s", json ? json : "");
}

static fy_generic wt_skills(void *data, struct fy_generic_builder *gb,
			    const char *server, fy_generic list,
			    fy_generic skills)
{
	(void)data; (void)gb; (void)server; (void)skills;
	return list;
}

static char *wt_record_load(void *data, const char *name)
{
	(void)data; (void)name;
	return NULL;
}

static int wt_record_save(void *data, const char *name, const char *json)
{
	(void)data; (void)name; (void)json;
	return 0;
}

static fy_generic wt_image(void *data, struct fy_generic_builder *gb,
			   fy_generic item)
{
	(void)data; (void)gb; (void)item;
	return fy_invalid;
}

static ssize_t wt_executable(void *data, char *buf, size_t size)
{
	struct wt *t = data;
	size_t n;

	if (!t->executable)
		return -1;
	n = strlen(t->executable);
	if (n > size)
		n = size;
	memcpy(buf, t->executable, n);
	return (ssize_t)n;
}

static int wt_child_prepare(void *data, int in_fd, int out_fd, const char *cwd,
			    bool confine)
{
	(void)data; (void)confine;
	if (setsid() < 0 || dup2(in_fd, 0) < 0 || dup2(out_fd, 1) < 0)
		return 126;
	if (cwd && *cwd && chdir(cwd))
		return 126;
	return 0;
}

static void wt_source_ready(void *data, const char *name)
{
	struct wt *t = data;

	t->ready++;
	snprintf(t->ready_name, sizeof(t->ready_name), "%s", name);
}

/* ---- the life of a test ---------------------------------------------------- */

static __attribute__((unused)) void wt_open(struct wt *t)
{
	struct fy_auto_allocator_cfg acfg = {
		.scenario = FYAST_PER_TAG_FREE_DEDUP,
	};
	struct fy_generic_builder_cfg gbc = {
		.flags = FYGBCF_SCOPE_LEADER | FYGBCF_DEDUP_ENABLED |
			 FYGBCF_CREATE_TAG,
	};

	memset(t, 0, sizeof(*t));
	t->feed_ops = (struct fyai_mcp_feed_ops) {
		.create = wt_feed_create,
		.destroy = wt_feed_destroy,
		.drop_waiting = wt_feed_drop_waiting,
		.release = wt_feed_release,
		.policy = wt_feed_policy,
		.distrust = wt_feed_distrust,
		.set_window = wt_feed_set_window,
		.window = wt_feed_window,
		.credits = wt_feed_credits,
		.refill = wt_feed_refill,
		.paused = wt_feed_paused,
		.set_per_kind = wt_feed_set_per_kind,
		.set_kinds = wt_feed_set_kinds,
		.kinds = wt_feed_kinds,
		.listed = wt_feed_listed,
		.receive = wt_feed_receive,
		.inject = wt_feed_inject,
		.load_cursor = wt_feed_load_cursor,
		.cursor = wt_feed_cursor,
		.kind_cursor = wt_feed_kind_cursor,
		.inherit = wt_feed_inherit,
		.stats = wt_feed_stats,
		.record = wt_feed_record,
		.answered = wt_feed_answered,
	};
	t->host_ops = (struct fyai_mcp_host) {
		.options = wt_options,
		.record_load = wt_record_load,
		.record_save = wt_record_save,
		.rpc_cfg = wt_rpc_cfg,
		.log = wt_log,
		.tools_published = wt_published,
		.tools_apply = wt_apply,
		.can_elicit = wt_no,
		.may_ask = wt_may_ask,
		.batch = wt_no,
		.hold = wt_hold,
		.env = wt_env,
		.rows_begin = wt_rows_begin,
		.rows_show = wt_rows_show,
		.image = wt_image,
		.skills_collect = wt_skills,
		.executable = wt_executable,
		.child_prepare = wt_child_prepare,
		.feed = &t->feed_ops,
	};
	t->servers = fy_invalid;
	t->sources = fy_invalid;
	t->sources_attach = fy_invalid;
	t->controller = fy_invalid;
	t->may_ask = true;

	FYAI_TCHECK(curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK);
	t->diag = fyai_diag_create();
	t->loop = fyai_loop_create(t->diag);
	FYAI_TCHECK(t->diag && t->loop && fyai_loop_get(t->loop));
	t->pump = fyai_curl_pump_create(t->loop, t->diag);
	FYAI_TCHECK(t->pump);
	fyai_transient_init(&t->transient);
	t->transient.parent_gb = &t->gb;
	t->allocator = fy_allocator_create("auto", &acfg);
	gbc.allocator = t->allocator;
	t->gb = fy_generic_builder_create(&gbc);
	FYAI_TCHECK(t->gb);
	FYAI_TCHECK(!fyai_transient_setup(&t->transient));

	snprintf(t->dir, sizeof(t->dir), "/tmp/fymcp-wire-XXXXXX");
	FYAI_TCHECK(mkdtemp(t->dir));

	fyai_mcp_state_init(&t->mcp, t->loop, &t->transient, t->diag);
	fyai_mcp_set_host(&t->mcp, &t->host_ops, t);
	t->mcp.source_ready = wt_source_ready;
	t->mcp.source_ready_data = t;
}

static void wt_wire_close(struct wt_wire *w)
{
	struct wt_frame *f;

	while ((f = w->head)) {
		w->head = f->next;
		free(f->json);
		free(f);
	}
	w->tail = NULL;
	if (w->up > 0) {
		close(w->up);
		close(w->down);
		unlink(w->upath);
		unlink(w->dpath);
		w->up = w->down = 0;
	}
}

/* Each feed of a server is destroyed with the client. */
static __attribute__((unused)) void wt_close(struct wt *t)
{
	fyai_mcp_cleanup(&t->mcp);
	FYAI_TCHECK(!t->mcp.conns);
	FYAI_TCHECK(t->feeds_made == t->feeds_gone);
	fyai_diag_reset(t->diag);
	fyai_curl_pump_destroy(t->pump);
	fyai_loop_destroy(t->loop);
	fyai_diag_destroy(t->diag);
	fyai_transient_cleanup(&t->transient);
	fy_generic_builder_destroy(t->gb);
	fy_allocator_destroy(t->allocator);
	curl_global_cleanup();
	rmdir(t->dir);
}

static __attribute__((unused)) void wt_step(struct wt *t, int ms)
{
	FYAI_TCHECK(fyai_event_loop_step(fyai_loop_get(t->loop), ms) >= 0);
}

/* Run the loop for @ms. */
static __attribute__((unused)) void wt_run(struct wt *t, int ms)
{
	fyai_event_ms_t end = fyai_event_now_ms() + ms;

	while (fyai_event_now_ms() < end)
		wt_step(t, 10);
}

/* Whether a diagnostic so far holds @text. */
static __attribute__((unused)) bool wt_warned(struct wt *t, const char *text)
{
	fy_generic list, item;

	list = fyai_diag_take_generic(t->diag, t->gb);
	if (fy_is_sequence(list))
		fy_foreach(item, list)
			wt_add(t->diags, sizeof(t->diags), "%s\n",
			       fy_get(item, "msg", ""));
	return strstr(t->diags, text) != NULL;
}

static __attribute__((unused))
struct fyai_mcp_feed *wt_feed(struct wt *t, const char *name)
{
	size_t i;

	for (i = 0; i < WT_FEEDS; i++)
		if (t->feeds[i] && fyai_mcp_server_name(t->feeds[i]->server) &&
		    !strcmp(fyai_mcp_server_name(t->feeds[i]->server), name))
			return t->feeds[i];
	return NULL;
}

/* ---- the wire -------------------------------------------------------------- */

static void wt_queue(struct wt_wire *w, const char *json, size_t n)
{
	struct wt_frame *f = calloc(1, sizeof(*f));

	FYAI_TCHECK(f);
	f->json = strndup(json, n);
	FYAI_TCHECK(f->json);
	if (w->tail)
		w->tail->next = f;
	else
		w->head = f;
	w->tail = f;
}

static int wt_send(void *userdata, fy_generic frame)
{
	struct wt_wire *w = userdata;
	const char *json;

	if (w->refuse)
		return -1;
	json = fyut_emit_json_string(w->t->gb, frame);
	FYAI_TCHECK(json);
	wt_queue(w, json, strlen(json));
	return 0;
}

static __attribute__((unused)) void wt_lost(void *userdata)
{
	struct wt_wire *w = userdata;

	w->lost++;
}

/* Read the lines that a stdio server got. */
static void wt_wire_pull(struct wt_wire *w)
{
	char *nl;
	ssize_t n;

	if (w->up <= 0)
		return;
	n = read(w->up, w->buf + w->len, sizeof(w->buf) - w->len);
	if (n <= 0)
		return;
	w->len += (size_t)n;
	while ((nl = memchr(w->buf, '\n', w->len))) {
		wt_queue(w, w->buf, (size_t)(nl - w->buf));
		w->len -= (size_t)(nl - w->buf) + 1;
		memmove(w->buf, nl + 1, w->len);
	}
}

/* The next frame of the client, or fy_invalid when none comes in @ms. */
static __attribute__((unused))
fy_generic wt_take(struct wt_wire *w, int ms)
{
	fyai_event_ms_t end = fyai_event_now_ms() + ms;
	struct wt_frame *f;
	fy_generic v;

	for (;;) {
		wt_wire_pull(w);
		if (w->head || fyai_event_now_ms() >= end)
			break;
		wt_step(w->t, 5);
	}
	f = w->head;
	if (!f)
		return fy_invalid;
	w->head = f->next;
	if (!w->head)
		w->tail = NULL;
	v = fyut_parse_json_string(w->t->gb, f->json);
	FYAI_TCHECK(fy_is_mapping(v));
	free(f->json);
	free(f);
	return v;
}

/* The next frame must be @method. */
static __attribute__((unused))
fy_generic wt_expect(struct wt_wire *w, const char *method)
{
	fy_generic v = wt_take(w, WT_BOUND_MS);

	if (!fy_is_valid(v) || strcmp(fy_get(v, "method", ""), method))
		fprintf(stderr, "expected %s, got %s\n", method,
			fy_is_valid(v) ? fyut_emit_json_string(w->t->gb, v) :
			"nothing");
	FYAI_TCHECK(fy_is_valid(v));
	FYAI_TCHECK(!strcmp(fy_get(v, "method", ""), method));
	return v;
}

/* The client sends nothing for @ms. */
static __attribute__((unused)) void wt_quiet(struct wt_wire *w, int ms)
{
	fy_generic v = wt_take(w, ms);

	if (fy_is_valid(v))
		fprintf(stderr, "unexpected %s\n",
			fyut_emit_json_string(w->t->gb, v));
	FYAI_TCHECK(!fy_is_valid(v));
}

/* Give the client one frame of the server. */
static __attribute__((unused))
void wt_give(struct wt_wire *w, const char *json)
{
	fy_generic frame;

	if (w->down > 0) {
		FYAI_TCHECK(dprintf(w->down, "%s\n", json) > 0);
		wt_run(w->t, 50);
		return;
	}
	frame = fyut_parse_json_string(w->t->gb, json);
	FYAI_TCHECK(fy_is_mapping(frame));
	if (w->attached)
		fyai_mcp_attach_receive(&w->t->mcp, w->name, frame);
	else
		fyrpc_conn_tunnel_receive(w->conn, frame);
	wt_step(w->t, 0);
}

static __attribute__((unused))
void wt_reply(struct wt_wire *w, fy_generic req, const char *result)
{
	char json[8192];

	snprintf(json, sizeof(json),
		 "{\"jsonrpc\":\"2.0\",\"id\":%lld,\"result\":%s}",
		 fy_get(req, "id", -1LL), result);
	wt_give(w, json);
}

static __attribute__((unused))
void wt_fail(struct wt_wire *w, fy_generic req)
{
	char json[256];

	snprintf(json, sizeof(json),
		 "{\"jsonrpc\":\"2.0\",\"id\":%lld,\"error\":"
		 "{\"code\":-32000,\"message\":\"broken\"}}",
		 fy_get(req, "id", -1LL));
	wt_give(w, json);
}

static __attribute__((unused))
void wt_notify(struct wt_wire *w, const char *method, const char *params)
{
	char json[4096];

	snprintf(json, sizeof(json),
		 "{\"jsonrpc\":\"2.0\",\"method\":\"%s\",\"params\":%s}",
		 method, params);
	wt_give(w, json);
}

/* A notification of the stream @req; @members is what params holds. */
static __attribute__((unused))
void wt_stream(struct wt_wire *w, fy_generic req, const char *method,
	       const char *members)
{
	char params[2048];

	snprintf(params, sizeof(params),
		 "{\"_meta\":{\"" FYMCP_META_SUBSCRIPTION "\":%lld}%s%s}",
		 fy_get(req, "id", -1LL), *members ? "," : "", members);
	wt_notify(w, method, params);
}

/* ---- the kinds of server --------------------------------------------------- */

/* A tunnel: a legacy server that the test carries. */
static __attribute__((unused))
void wt_tunnel(struct wt *t, struct wt_wire *w, const char *name)
{
	memset(w, 0, sizeof(*w));
	w->t = t;
	snprintf(w->name, sizeof(w->name), "%s", name);
	FYAI_TCHECK(!fyai_mcp_add_tunnel(&t->mcp, name, wt_send, w, &w->conn));
	FYAI_TCHECK(w->conn);
}

/* Answer initialize and tools/list of a legacy server. */
static __attribute__((unused))
void wt_legacy_up(struct wt_wire *w, const char *caps, const char *tools)
{
	char result[4096];
	fy_generic req;

	req = wt_expect(w, "initialize");
	snprintf(result, sizeof(result),
		 "{\"protocolVersion\":\"2025-11-25\",\"capabilities\":{%s},"
		 "\"serverInfo\":{\"name\":\"s\",\"version\":\"1\"}}", caps);
	wt_reply(w, req, result);
	wt_expect(w, "notifications/initialized");
	req = wt_expect(w, "tools/list");
	snprintf(result, sizeof(result), "{\"tools\":[%s]}", tools);
	wt_reply(w, req, result);
}

/* Attach a source and start its handshake; the entry is in t->sources. */
static __attribute__((unused))
void wt_attach(struct wt *t, struct wt_wire *w, const char *name)
{
	const char *why = NULL;

	memset(w, 0, sizeof(*w));
	w->t = t;
	w->attached = true;
	snprintf(w->name, sizeof(w->name), "%s", name);
	FYAI_TCHECK(!fyai_mcp_attach(&t->mcp, name, wt_send, wt_lost, w, &why));
	FYAI_TCHECK(!why);
	fyai_mcp_attach_begin(&t->mcp, name);
}

/* server/discover and tools/list of a modern server. */
static __attribute__((unused))
void wt_modern_up(struct wt_wire *w, const char *caps, const char *tools)
{
	char result[4096];
	fy_generic req;

	req = wt_expect(w, "server/discover");
	snprintf(result, sizeof(result),
		 "{\"resultType\":\"complete\",\"supportedVersions\":"
		 "[\"2026-07-28\"],\"capabilities\":{%s}}", caps);
	wt_reply(w, req, result);
	req = wt_expect(w, "tools/list");
	snprintf(result, sizeof(result),
		 "{\"resultType\":\"complete\",\"tools\":[%s]}", tools);
	wt_reply(w, req, result);
}

static __attribute__((unused))
void wt_events_list(struct wt_wire *w, const char *kinds)
{
	char result[4096];
	fy_generic req = wt_expect(w, "events/list");

	snprintf(result, sizeof(result),
		 "{\"resultType\":\"complete\",\"events\":[%s]}", kinds);
	wt_reply(w, req, result);
}

/*
 * The entry of a stdio server that relays to the wire @w. A tool call whose
 * arguments hold "die-now" ends the process.
 */
static __attribute__((unused))
fy_generic wt_stdio_entry(struct wt *t, struct wt_wire *w, const char *name)
{
	const char *script;

	memset(w, 0, sizeof(*w));
	w->t = t;
	snprintf(w->name, sizeof(w->name), "%s", name);
	fyai_test_path(w->upath, sizeof(w->upath), "%s/%s.up", t->dir, name);
	fyai_test_path(w->dpath, sizeof(w->dpath), "%s/%s.down", t->dir, name);
	FYAI_TCHECK(!mkfifo(w->upath, 0600) && !mkfifo(w->dpath, 0600));
	w->up = open(w->upath, O_RDWR | O_NONBLOCK | O_CLOEXEC);
	w->down = open(w->dpath, O_RDWR | O_CLOEXEC);
	FYAI_TCHECK(w->up > 0 && w->down > 0);
	script = fy_sprintfa("cat < '%s' & c=$!; sed -u '/die-now/q' > '%s'; "
			     "kill $c 2>/dev/null", w->dpath, w->upath);
	return fy_mapping(t->gb, "command", "/bin/sh",
			  "args", fy_sequence(t->gb, "-c", script),
			  "protocol", "legacy");
}

/* @entry with the members of the JSON mapping @json. */
static __attribute__((unused))
fy_generic wt_with(struct wt *t, fy_generic entry, const char *json)
{
	fy_generic more = fyut_parse_json_string(t->gb, json), key, value;

	FYAI_TCHECK(fy_is_mapping(more));
	fy_foreach_key_value(key, value, more)
		entry = fy_assoc(t->gb, entry, key, value);
	return entry;
}

static __attribute__((unused))
fy_generic wt_json(struct wt *t, const char *json)
{
	fy_generic v = fyut_parse_json_string(t->gb, json);

	FYAI_TCHECK(fy_is_valid(v));
	return v;
}

static __attribute__((unused))
bool wt_holds(struct wt *t, fy_generic v, const char *text)
{
	const char *json = fyut_emit_json_string(t->gb, v);

	return json && strstr(json, text);
}

/* The row whose "name" or "server" is @name, or fy_invalid. */
static __attribute__((unused))
fy_generic wt_row(fy_generic rows, const char *name)
{
	fy_generic row;

	fy_foreach(row, rows)
		if (!strcmp(fy_get(row, "name", ""), name) ||
		    !strcmp(fy_get(row, "server", ""), name))
			return row;
	return fy_invalid;
}

/* Whether the member @key of @map is the string @value. */
static __attribute__((unused))
bool wt_is(fy_generic map, const char *key, const char *value)
{
	return !strcmp(fy_get(map, key, ""), value);
}

/* Call @name with @args; the frames of the call go to the wire. */
static __attribute__((unused))
struct fyai_mcp_call_request *wt_call(struct wt *t, const char *name,
				      const char *args)
{
	struct fyai_mcp_call_request *r;

	r = fyai_mcp_call_submit(&t->mcp, name, wt_json(t, args), NULL, NULL);
	FYAI_TCHECK(r);
	return r;
}

/* Wait for the end of @r, give its result, and destroy it. */
static __attribute__((unused))
fy_generic wt_collect(struct wt *t, struct fyai_mcp_call_request *r, bool *okp)
{
	fyai_event_ms_t end = fyai_event_now_ms() + WT_BOUND_MS;
	fy_generic v;

	while (!fyai_mcp_call_done(r) && fyai_event_now_ms() < end)
		wt_step(t, 10);
	FYAI_TCHECK(fyai_mcp_call_done(r));
	v = fy_gb_internalize(t->gb, fyai_mcp_call_collect(r, okp));
	fyai_mcp_call_destroy(r);
	return v;
}

#endif
