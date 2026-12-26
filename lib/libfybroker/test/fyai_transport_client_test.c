/*
 * fyai_transport_client_test.c - tests for the agent side of the transport
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis@konsulko.com>
 * SPDX-License-Identifier: MIT
 *
 * The transport server and the client run in this process on one event loop,
 * joined by a socketpair, and the provider is a forked loopback server.
 * The server has no tap and no program.
 */

#include <stdio.h>
#include <string.h>

#include "fyai_test.h"
#include "fyai_transport_env.h"
#include "fyai_transport_mock.h"
#include "fyai_transport_rig.h"

#include "fyai_test_registry.h"

FYAI_TEST_ENTRY(transport_client, call_streams, transport_client_call_streams)
FYAI_TEST_ENTRY(transport_client, credit_returns, transport_client_credit_returns)
FYAI_TEST_ENTRY(transport_client, cancel_call, transport_client_cancel_call)
FYAI_TEST_ENTRY(transport_client, refusal_is_reported, transport_client_refusal_is_reported)
FYAI_TEST_ENTRY(transport_client, failure_is_transient, transport_client_failure_is_transient)
FYAI_TEST_ENTRY(transport_client, body_callback_aborts, transport_client_body_callback_aborts)
FYAI_TEST_ENTRY(transport_client, lost_transport, transport_client_lost_transport)
FYAI_TEST_ENTRY(transport_client, concurrent_calls, transport_client_concurrent_calls)

/* The run function of a test holds this on its stack. */
struct client_test {
	struct transport_env env;
	struct rig rig;
};

static void rig_open(struct client_test *t, int port)
{
	struct rig *r = &t->rig;
	char url[64];

	transport_env_setup(&t->env);
	rig_prepare(r, fyai_loop_get(t->env.loop));
	r->srv = transport_env_server(&t->env, r->reg, NULL, NULL, NULL, NULL);
	snprintf(url, sizeof(url), "http://127.0.0.1:%d/v1/x", port);
	snprintf(r->name, sizeof(r->name), "model");
	rig_admit(r, url, t->env.diag);
}

static void rig_close(struct client_test *t)
{
	rig_destroy(&t->rig, t->env.pump, t->env.loop);
	transport_env_teardown(&t->env);
}

/* What one call saw. */
struct seen {
	bool ended;
	struct fyai_tcall_result result;
	struct fyai_tcall_start start;
	bool started;
	size_t bytes;
	char head[16];
	size_t stop_after;		/* refuse the body after this many bytes; 0: never */
	bool got_body;
};

static void on_start(struct fyai_tcall *call, const struct fyai_tcall_start *st,
		     void *ud)
{
	struct seen *s = ud;

	(void)call;
	s->started = true;
	s->start = *st;
}

static size_t on_body(const void *data, size_t len, void *ud)
{
	struct seen *s = ud;

	if (s->bytes < sizeof(s->head))
		memcpy(s->head + s->bytes, data,
		       len < sizeof(s->head) - s->bytes ? len : sizeof(s->head) - s->bytes);
	s->bytes += len;
	s->got_body = true;
	if (s->stop_after && s->bytes >= s->stop_after)
		return 0;
	return len;
}

static void on_end(struct fyai_tcall *call, const struct fyai_tcall_result *r,
		   void *ud)
{
	struct seen *s = ud;

	(void)call;
	s->ended = true;
	s->result = *r;
}

static struct fyai_tcall *call_start(struct rig *r, struct seen *s,
				     const char *profile)
{
	struct fyai_transport_request rq = {
		.profile = profile, .method = "POST",
		.content_type = "application/json",
		.body = (const uint8_t *)"{}", .body_len = 2,
	};
	struct fyai_tcall_callbacks cb = {
		.start = on_start, .body = on_body, .end = on_end, .userdata = s,
	};
	struct fyai_tcall *call = fyai_tclient_submit(r->client, &rq, &cb);

	FYAI_TCHECK(call);
	return call;
}

static bool seen_ended(void *ud)
{
	return ((struct seen *)ud)->ended;
}

static bool seen_body(void *ud)
{
	return ((struct seen *)ud)->got_body;
}

int transport_client_call_streams(void)
{
	struct tmock m;
	struct client_test t;
	struct seen s = { 0 };
	struct fyai_tcall *call;
	struct fyai_transport_ratelimit rl;

	tmock_start(&m, TMOCK_SMALL);
	rig_open(&t, m.port);
	FYAI_TCHECK(!fyai_tclient_ratelimit(t.rig.client, &rl));
	call = call_start(&t.rig, &s, t.rig.name);
	FYAI_TCHECK(wait_for(&t.rig, seen_ended, &s));
	FYAI_TCHECK(s.result.end == FYAI_TC_OK);
	FYAI_TCHECK(s.started && s.start.status == 200 && s.start.retry_after_s == 7);
	FYAI_TCHECK(s.bytes == 5 && !memcmp(s.head, "hello", 5));

	/* The rate-limit report is recorded for the caller and acts on nothing. */
	FYAI_TCHECK(fyai_tclient_ratelimit(t.rig.client, &rl) && rl.count == 2);
	FYAI_TCHECK(s.start.rate_limit.count == 2);
	fyai_tcall_destroy(call);
	rig_close(&t);
	tmock_stop(&m);
	return 0;
}

/* A response far larger than the credit window arrives whole. */
int transport_client_credit_returns(void)
{
	struct tmock m;
	struct client_test t;
	struct seen s = { 0 };
	struct fyai_tcall *call;

	tmock_start(&m, TMOCK_BIG);
	rig_open(&t, m.port);
	call = call_start(&t.rig, &s, t.rig.name);
	FYAI_TCHECK(wait_for(&t.rig, seen_ended, &s));
	FYAI_TCHECK(s.result.end == FYAI_TC_OK && s.bytes == BIG_BODY);
	fyai_tcall_destroy(call);
	rig_close(&t);
	tmock_stop(&m);
	return 0;
}

int transport_client_cancel_call(void)
{
	struct tmock m;
	struct client_test t;
	struct seen s = { 0 };
	struct fyai_tcall *call;

	tmock_start(&m, TMOCK_STALL);
	rig_open(&t, m.port);
	call = call_start(&t.rig, &s, t.rig.name);
	FYAI_TCHECK(wait_for(&t.rig, seen_body, &s));
	fyai_tcall_cancel(call);
	fyai_tcall_cancel(call);	/* a second cancel sends nothing more */
	FYAI_TCHECK(wait_for(&t.rig, seen_ended, &s));
	FYAI_TCHECK(s.result.end == FYAI_TC_CANCELLED);
	FYAI_TCHECK(!fyai_transport_server_active(t.rig.srv));
	fyai_tcall_destroy(call);
	rig_close(&t);
	tmock_stop(&m);
	return 0;
}

int transport_client_refusal_is_reported(void)
{
	struct tmock m;
	struct client_test t;
	struct seen s = { 0 };
	struct fyai_tcall *call;

	tmock_start(&m, TMOCK_SMALL);
	rig_open(&t, m.port);
	call = call_start(&t.rig, &s, "other");
	FYAI_TCHECK(wait_for(&t.rig, seen_ended, &s));
	FYAI_TCHECK(s.result.end == FYAI_TC_REFUSED && !s.started);
	FYAI_TCHECK(strstr(s.result.message, "not granted"));
	fyai_tcall_destroy(call);
	rig_close(&t);
	tmock_stop(&m);
	return 0;
}

int transport_client_failure_is_transient(void)
{
	struct tmock m;
	struct client_test t;
	struct seen s = { 0 };
	struct fyai_tcall *call;

	tmock_start(&m, TMOCK_SMALL);
	tmock_stop(&m);		/* nothing listens on the port now */
	rig_open(&t, m.port);
	call = call_start(&t.rig, &s, t.rig.name);
	FYAI_TCHECK(wait_for(&t.rig, seen_ended, &s));
	FYAI_TCHECK(s.result.end == FYAI_TC_FAILED);
	FYAI_TCHECK(s.result.code == CURLE_COULDNT_CONNECT && s.result.transient);
	fyai_tcall_destroy(call);
	rig_close(&t);
	return 0;
}

/* A body callback that refuses the data ends the call, and the server's
 * transfer with it. */
int transport_client_body_callback_aborts(void)
{
	struct tmock m;
	struct client_test t;
	struct seen s = { .stop_after = 1 };
	struct fyai_tcall *call;
	struct fyai_event_loop *el;
	fyai_event_ms_t end;

	tmock_start(&m, TMOCK_BIG);
	rig_open(&t, m.port);
	call = call_start(&t.rig, &s, t.rig.name);
	FYAI_TCHECK(wait_for(&t.rig, seen_ended, &s));
	FYAI_TCHECK(s.result.end == FYAI_TC_ABORTED && s.started);
	fyai_tcall_destroy(call);
	/* The server saw the cancel and dropped the transfer. */
	end = fyai_event_now_ms() + tmock_bound_ms();
	el = t.rig.el;
	while (fyai_transport_server_active(t.rig.srv) && fyai_event_now_ms() < end)
		FYAI_TCHECK(fyai_event_loop_step(el, 20) >= 0);
	FYAI_TCHECK(!fyai_transport_server_active(t.rig.srv));
	rig_close(&t);
	tmock_stop(&m);
	return 0;
}

/* A transport that goes away ends every call, and no retry follows. */
int transport_client_lost_transport(void)
{
	struct tmock m;
	struct client_test t;
	struct seen s = { 0 }, s2 = { 0 };
	struct fyai_tcall *call, *call2;
	struct fyai_transport_request rq = {
		.profile = t.rig.name, .method = "POST", .body = (const uint8_t *)"{}",
		.body_len = 2, .content_type = "application/json",
	};
	struct fyai_tcall_callbacks cb = {
		.body = on_body, .end = on_end, .userdata = &s2,
	};

	tmock_start(&m, TMOCK_STALL);
	rig_open(&t, m.port);
	call = call_start(&t.rig, &s, t.rig.name);
	FYAI_TCHECK(wait_for(&t.rig, seen_body, &s));
	/* Retire the execution: the server closes its end of the channel. */
	FYAI_TCHECK(!fyai_transport_server_retire(t.rig.srv, 7));
	FYAI_TCHECK(wait_for(&t.rig, seen_ended, &s));
	FYAI_TCHECK(s.result.end == FYAI_TC_LOST);
	FYAI_TCHECK(!s.result.transient);
	fyai_tcall_destroy(call);

	/* A new call has nowhere to go. */
	call2 = fyai_tclient_submit(t.rig.client, &rq, &cb);
	FYAI_TCHECK(!call2);
	rig_close(&t);
	tmock_stop(&m);
	return 0;
}

struct pair {
	struct seen a, b;
};

static bool pair_ended(void *ud)
{
	struct pair *p = ud;

	return p->a.ended && p->b.ended;
}

/* Two calls at once do not mix their bytes. */
int transport_client_concurrent_calls(void)
{
	struct tmock m;
	struct client_test t;
	struct pair p;
	struct fyai_tcall *ca, *cb;

	memset(&p, 0, sizeof(p));
	tmock_start_many(&m, TMOCK_SMALL);
	rig_open(&t, m.port);
	ca = call_start(&t.rig, &p.a, t.rig.name);
	cb = call_start(&t.rig, &p.b, t.rig.name);
	FYAI_TCHECK(wait_for(&t.rig, pair_ended, &p));
	FYAI_TCHECK(p.a.result.end == FYAI_TC_OK && p.b.result.end == FYAI_TC_OK);
	FYAI_TCHECK(p.a.bytes == 5 && p.b.bytes == 5);
	FYAI_TCHECK(!memcmp(p.a.head, "hello", 5) && !memcmp(p.b.head, "hello", 5));
	fyai_tcall_destroy(ca);
	fyai_tcall_destroy(cb);
	rig_close(&t);
	tmock_stop(&m);
	return 0;
}
