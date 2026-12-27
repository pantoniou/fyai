/*
 * fyai_jsonrpc_test.c - unit tests for the async JSON-RPC transport
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 *
 * These drive the stdio transport end to end over a pipe pair on one event
 * loop: the client half is the module under test, the "server" half is the
 * test writing framed responses. The HTTP transport runs against the mock
 * server of libfynet.
 */

#define FYAI_MODULE FYAIEM_UNKNOWN

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include <curl/curl.h>

#include "fyai_curl.h"
#include "fyai_event.h"
#include "fyai_http_mock.h"
#include "fyai_jsonrpc.h"
#include "fyai_test.h"

#include "libfydiag.h"
#include "fyai_loop.h"
#include "fyai_transient.h"
#include "fyai_test_registry.h"

FYAI_TEST_ENTRY(jsonrpc, request_response, jsonrpc_request_response)
FYAI_TEST_ENTRY(jsonrpc, ignores_other_ids, jsonrpc_ignores_other_ids)
FYAI_TEST_ENTRY(jsonrpc, error_response, jsonrpc_error_response)
FYAI_TEST_ENTRY(jsonrpc, notification, jsonrpc_notification)
FYAI_TEST_ENTRY(jsonrpc, cancel, jsonrpc_cancel)
FYAI_TEST_ENTRY(jsonrpc, cancel_notifies, jsonrpc_cancel_notifies)
FYAI_TEST_ENTRY(jsonrpc, stream_routes, jsonrpc_stream_routes)
FYAI_TEST_ENTRY(jsonrpc, stream_cancel, jsonrpc_stream_cancel)
FYAI_TEST_ENTRY(jsonrpc, cancel_resume, jsonrpc_cancel_resume)
FYAI_TEST_ENTRY(jsonrpc, http_response, jsonrpc_http_response)
FYAI_TEST_ENTRY(jsonrpc, http_status, jsonrpc_http_status)
FYAI_TEST_ENTRY(jsonrpc, http_stream, jsonrpc_http_stream)
FYAI_TEST_ENTRY(jsonrpc, http_resume, jsonrpc_http_resume)
FYAI_TEST_ENTRY(jsonrpc, http_cancel, jsonrpc_http_cancel)
FYAI_TEST_ENTRY(jsonrpc, http_retry, jsonrpc_http_retry)
FYAI_TEST_ENTRY(jsonrpc, batches, jsonrpc_batches)
FYAI_TEST_ENTRY(jsonrpc, encoded_frames, jsonrpc_encoded_frames)
FYAI_TEST_ENTRY(jsonrpc, peer_left, jsonrpc_peer_left)
FYAI_TEST_ENTRY(jsonrpc, stdio_timeout, jsonrpc_stdio_timeout)
FYAI_TEST_ENTRY(jsonrpc, http_sse_body, jsonrpc_http_sse_body)
FYAI_TEST_ENTRY(jsonrpc, http_listen, jsonrpc_http_listen)
FYAI_TEST_ENTRY(jsonrpc, http_listen_refused, jsonrpc_http_listen_refused)
FYAI_TEST_ENTRY(jsonrpc, http_resume_timeout, jsonrpc_http_resume_timeout)
FYAI_TEST_ENTRY(jsonrpc, serve_request, jsonrpc_serve_request)
FYAI_TEST_ENTRY(jsonrpc, serve_notification, jsonrpc_serve_notification)
FYAI_TEST_ENTRY(jsonrpc, serve_error, jsonrpc_serve_error)
FYAI_TEST_ENTRY(jsonrpc, unserved_request_is_answered, jsonrpc_unserved_request_is_answered)
FYAI_TEST_ENTRY(jsonrpc, notification_during_request, jsonrpc_notification_during_request)
FYAI_TEST_ENTRY(jsonrpc, skips_non_frames, jsonrpc_skips_non_frames)
FYAI_TEST_ENTRY(jsonrpc, read_yields, jsonrpc_read_yields)
FYAI_TEST_ENTRY(jsonrpc, malformed_frame_fails_pending, jsonrpc_malformed_frame_fails_pending)
FYAI_TEST_ENTRY(jsonrpc, destroy_settles_pending, jsonrpc_destroy_settles_pending)
FYAI_TEST_ENTRY(jsonrpc, closed_peer_is_no_error, jsonrpc_closed_peer_is_no_error)
FYAI_TEST_ENTRY(jsonrpc, frames, jsonrpc_frames)
FYAI_TEST_ENTRY(jsonrpc, socket_frames, jsonrpc_socket_frames)
FYAI_TEST_ENTRY(jsonrpc, image_frames, jsonrpc_image_frames)
FYAI_TEST_ENTRY(jsonrpc, image_damaged, jsonrpc_image_damaged)
FYAI_TEST_ENTRY(jsonrpc, tunnel_request, jsonrpc_tunnel_request)
FYAI_TEST_ENTRY(jsonrpc, tunnel_notification, jsonrpc_tunnel_notification)
FYAI_TEST_ENTRY(jsonrpc, tunnel_close_settles, jsonrpc_tunnel_close_settles)
FYAI_TEST_ENTRY(jsonrpc, values_outlive_transient, jsonrpc_values_outlive_transient)
FYAI_TEST_ENTRY(jsonrpc, completion_has_turn_builder, jsonrpc_completion_has_turn_builder)

#define TEST_BOUND_MS 5000

/* The state of one test, which the run function makes and tears down. */
struct fyrpc_test {
	struct fyai_diag *diag;
	struct fyai_loop *loop;
	struct fyai_curl_pump *pump;
	/* The working builder, and the builder of a turn that stacks on it. */
	struct fy_allocator *work_allocator;
	struct fy_generic_builder *work_gb;
	struct fyai_transient transient;
};

static struct fyrpc_cfg test_jsonrpc_cfg(struct fyrpc_test *t)
{
	struct fyrpc_cfg cfg = {
		.diag = t->diag,
		.loop = t->loop,
		.transient = &t->transient,
	};

	return cfg;
}

struct call_result {
	struct fyrpc_test *t;	/* for on_complete_builder */
	volatile bool done;
	bool ok;
	fy_generic result;
};

static void on_complete(struct fyrpc_request *req, void *userdata)
{
	struct call_result *cr = userdata;

	FYAI_TCHECK(fyrpc_request_done(req));
	cr->ok = fyrpc_request_ok(req);
	cr->result = fyrpc_request_result(req);
	cr->done = true;
}

/* A client connection whose peer is two pipes the test drives directly. */
struct peer {
	struct fyrpc_conn *conn;
	int to_client;		/* test writes responses here (client stdout) */
	int from_client;	/* test reads requests here (client stdin) */
};

static void peer_open(struct fyrpc_test *t, struct peer *p)
{
	int reqpipe[2], resppipe[2];

	FYAI_TCHECK(!pipe(reqpipe));
	FYAI_TCHECK(!pipe(resppipe));
	/* client writes requests to reqpipe[1], reads responses from resppipe[0]. */
	p->from_client = reqpipe[0];
	p->to_client = resppipe[1];
	p->conn = fyrpc_conn_stdio(test_jsonrpc_cfg(t), reqpipe[1],
				   resppipe[0], 1, "peer", NULL);
	FYAI_TCHECK(p->conn);
}

static void peer_close(struct peer *p)
{
	fyrpc_conn_destroy(p->conn);
	close(p->from_client);
	close(p->to_client);
}

static void peer_send(struct peer *p, const char *line)
{
	size_t len = strlen(line);

	FYAI_TCHECK(write(p->to_client, line, len) == (ssize_t)len);
	FYAI_TCHECK(write(p->to_client, "\n", 1) == 1);
}

static void setup_transient(struct fyrpc_test *t)
{
	struct fy_auto_allocator_cfg acfg;
	struct fy_generic_builder_cfg gbc;

	memset(&acfg, 0, sizeof(acfg));
	acfg.scenario = FYAST_PER_TAG_FREE_DEDUP;
	t->transient.allocator = fy_allocator_create("auto", &acfg);
	memset(&gbc, 0, sizeof(gbc));
	gbc.flags = FYGBCF_SCOPE_LEADER | FYGBCF_DEDUP_ENABLED | FYGBCF_CREATE_TAG;
	gbc.allocator = t->transient.allocator;
	gbc.parent = t->work_gb;
	t->transient.gb = fy_generic_builder_create(&gbc);
	FYAI_TCHECK(t->transient.gb);
}

static void setup_builders(struct fyrpc_test *t)
{
	struct fy_auto_allocator_cfg acfg;

	memset(&acfg, 0, sizeof(acfg));
	acfg.scenario = FYAST_PER_TAG_FREE_DEDUP;
	fyai_transient_init(&t->transient);
	t->transient.parent_gb = &t->work_gb;
	t->work_allocator = fy_allocator_create("auto", &acfg);
	t->work_gb = fy_generic_builder_create(&(struct fy_generic_builder_cfg){
		.flags = FYGBCF_SCOPE_LEADER | FYGBCF_DEDUP_ENABLED |
			 FYGBCF_CREATE_TAG,
		.allocator = t->work_allocator,
	});
	FYAI_TCHECK(t->work_gb);

	setup_transient(t);
}

/* Release the builder of the turn, so that a value left in it is gone. */
static void renew_transient(struct fyrpc_test *t)
{
	fy_generic_builder_destroy(t->transient.gb);
	fy_allocator_destroy(t->transient.allocator);
	setup_transient(t);
}

static struct fyai_event_loop *loop(struct fyrpc_test *t)
{
	struct fyai_event_loop *el = fyai_loop_get(t->loop);

	FYAI_TCHECK(el);
	return el;
}

static void test_request_response(struct fyrpc_test *t)
{
	struct call_result cr = {};
	struct fyrpc_request *req;
	struct peer p;

	peer_open(t, &p);
	req = fyrpc_request_submit(p.conn, "ping", fy_map_empty, 1, false,
				    on_complete, &cr);
	FYAI_TCHECK(req);
	peer_send(&p, "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{\"value\":42}}");
	FYAI_TCHECK(!fyai_event_loop_run_until(loop(t), &cr.done, TEST_BOUND_MS));

	FYAI_TCHECK(cr.ok);
	FYAI_TCHECK(fy_get(cr.result, "value", 0LL) == 42);
	fyrpc_request_destroy(req);
	peer_close(&p);
	printf("ok - request completes with its matching response\n");
}

static void test_ignores_other_ids(struct fyrpc_test *t)
{
	struct call_result cr = {};
	struct fyrpc_request *req;
	struct peer p;

	/* A notification (no id) and a mismatched-id response must be skipped;
	 * completion waits for the response whose id matches the request. */
	peer_open(t, &p);
	req = fyrpc_request_submit(p.conn, "ping", fy_map_empty, 7, false,
				    on_complete, &cr);
	FYAI_TCHECK(req);
	peer_send(&p, "{\"jsonrpc\":\"2.0\",\"method\":\"note\",\"params\":{}}");
	peer_send(&p, "{\"jsonrpc\":\"2.0\",\"id\":3,\"result\":{\"value\":1}}");
	peer_send(&p, "{\"jsonrpc\":\"2.0\",\"id\":7,\"result\":{\"value\":9}}");
	FYAI_TCHECK(!fyai_event_loop_run_until(loop(t), &cr.done, TEST_BOUND_MS));

	FYAI_TCHECK(cr.ok);
	FYAI_TCHECK(fy_get(cr.result, "value", 0LL) == 9);
	fyrpc_request_destroy(req);
	peer_close(&p);
	printf("ok - mismatched ids and notifications are ignored\n");
}

static void test_error_response(struct fyrpc_test *t)
{
	struct call_result cr = {};
	struct fyrpc_request *req;
	struct peer p;

	peer_open(t, &p);
	req = fyrpc_request_submit(p.conn, "ping", fy_map_empty, 1, false,
				    on_complete, &cr);
	FYAI_TCHECK(req);
	peer_send(&p, "{\"jsonrpc\":\"2.0\",\"id\":1,\"error\":"
		     "{\"code\":-1,\"message\":\"nope\"}}");
	FYAI_TCHECK(!fyai_event_loop_run_until(loop(t), &cr.done, TEST_BOUND_MS));

	FYAI_TCHECK(!cr.ok);
	fyrpc_request_destroy(req);
	peer_close(&p);
	printf("ok - an error response fails the request\n");
}

static void test_notification(struct fyrpc_test *t)
{
	struct call_result cr = {};
	struct fyrpc_request *req;
	struct peer p;

	/* A notification completes once written; no response is expected. */
	peer_open(t, &p);
	req = fyrpc_request_submit(p.conn, "note", fy_map_empty, 0, true,
				    on_complete, &cr);
	FYAI_TCHECK(req);
	FYAI_TCHECK(!fyai_event_loop_run_until(loop(t), &cr.done, TEST_BOUND_MS));

	FYAI_TCHECK(cr.ok);
	fyrpc_request_destroy(req);
	peer_close(&p);
	printf("ok - a notification completes on write\n");
}

static void test_cancel(struct fyrpc_test *t)
{
	struct call_result cr = {};
	struct fyrpc_request *req;
	struct peer p;

	peer_open(t, &p);
	req = fyrpc_request_submit(p.conn, "ping", fy_map_empty, 1, false,
				    on_complete, &cr);
	FYAI_TCHECK(req);
	/* No response ever arrives; cancellation finishes it immediately. */
	FYAI_TCHECK(!strcmp(fyrpc_request_state(req), "awaiting"));
	fyrpc_request_cancel(req);
	FYAI_TCHECK(fyrpc_request_done(req));
	FYAI_TCHECK(!strcmp(fyrpc_request_state(req), "cancelled"));
	FYAI_TCHECK(cr.done);
	FYAI_TCHECK(!cr.ok);
	/* A final state has no way out. */
	fyrpc_request_cancel(req);
	FYAI_TCHECK(!strcmp(fyrpc_request_state(req), "cancelled"));
	fyrpc_request_destroy(req);
	peer_close(&p);
	printf("ok - a pending request can be cancelled\n");
}


/* Record requests and notifications that the connection serves. */
struct served {
	struct fyrpc_test *t;
	volatile int requests;
	volatile int notifications;
	char method[64];
	long long arg;
	bool fail_next;
};

static fy_generic on_serve(struct fyrpc_conn *conn, const char *method,
			   fy_generic params, fy_generic id, void *userdata,
			   fy_generic *errorp)
{
	struct served *sv = userdata;
	struct fyrpc_test *t = sv->t;

	(void)conn;
	snprintf(sv->method, sizeof(sv->method), "%s", method ? method : "");
	sv->arg = fy_get(params, "n", 0LL);
	if (!fy_is_valid(id)) {
		sv->notifications++;
		return fy_invalid;
	}
	sv->requests++;
	if (sv->fail_next) {
		*errorp = fy_mapping(t->transient.gb,
				     "code", -32000LL, "message", "refused");
		return fy_invalid;
	}
	return fy_mapping(t->transient.gb, "echo", sv->arg);
}

/* Read one framed line the client wrote back to us. */
static char *peer_recv(struct peer *p, char *buf, size_t cap)
{
	size_t used = 0;
	ssize_t n;

	while (used + 1 < cap) {
		n = read(p->from_client, buf + used, 1);
		if (n <= 0)
			break;
		if (buf[used] == '\n')
			break;
		used++;
	}
	buf[used] = '\0';
	return buf;
}

/* A cancel on a connection that asks for it tells the peer. */
static void test_cancel_notifies(struct fyrpc_test *t)
{
	struct call_result cr = {};
	struct fyrpc_request *req;
	struct peer p;
	char line[512];

	peer_open(t, &p);
	fyrpc_conn_cancel_notify(p.conn, true);
	req = fyrpc_request_submit(p.conn, "tools/call", fy_map_empty, 1,
				   false, on_complete, &cr);
	FYAI_TCHECK(req);
	FYAI_TCHECK(!fyai_event_loop_run_until(loop(t), NULL, 100));
	peer_recv(&p, line, sizeof(line));
	FYAI_TCHECK(strstr(line, "tools/call"));
	fyrpc_request_cancel(req);
	FYAI_TCHECK(cr.done && !cr.ok);
	FYAI_TCHECK(!fyai_event_loop_run_until(loop(t), NULL, 100));
	peer_recv(&p, line, sizeof(line));
	FYAI_TCHECK(strstr(line, "notifications/cancelled"));
	FYAI_TCHECK(strstr(line, "requestId"));
	FYAI_TCHECK(!strstr(line, "\"id\""));
	fyrpc_request_destroy(req);
	peer_close(&p);
	printf("ok - a cancel sends notifications/cancelled when asked\n");
}

/* Notifications of a stream request go to its owner, others to serve. */
struct stream_seen {
	struct call_result cr;		/* first: on_complete takes it */
	volatile int owned;
	volatile int served;
};

static void on_stream_message(struct fyrpc_request *req, fy_generic msg,
			      void *userdata)
{
	struct stream_seen *ss = userdata;

	(void)req;
	(void)msg;
	ss->owned++;
}

static fy_generic on_stream_serve(struct fyrpc_conn *conn, const char *method,
				  fy_generic params, fy_generic id,
				  void *userdata, fy_generic *errorp)
{
	struct stream_seen *ss = userdata;

	(void)conn; (void)method; (void)params; (void)id; (void)errorp;
	ss->served++;
	return fy_invalid;
}

static void test_stream_routes(struct fyrpc_test *t)
{
	struct stream_seen ss = {};
	struct fyrpc_request *req;
	struct peer p;

	peer_open(t, &p);
	FYAI_TCHECK(!fyrpc_conn_serve(p.conn, on_stream_serve, &ss));
	req = fyrpc_request_submit_stream(p.conn, "events/stream",
					  fy_map_empty, 5, on_stream_message,
					  on_complete, &ss);
	FYAI_TCHECK(req);
	/* By subscription id, by progress token, and two that are not its. */
	peer_send(&p, "{\"jsonrpc\":\"2.0\",\"method\":\"n\",\"params\":{\"_meta\":"
		      "{\"io.modelcontextprotocol/subscriptionId\":5}}}\n");
	peer_send(&p, "{\"jsonrpc\":\"2.0\",\"method\":\"n\",\"params\":"
		      "{\"progressToken\":5}}\n");
	peer_send(&p, "{\"jsonrpc\":\"2.0\",\"method\":\"n\",\"params\":{\"_meta\":"
		      "{\"io.modelcontextprotocol/subscriptionId\":6}}}\n");
	peer_send(&p, "{\"jsonrpc\":\"2.0\",\"method\":\"n\",\"params\":{}}\n");
	FYAI_TCHECK(!fyai_event_loop_run_until(loop(t), NULL, 300));
	FYAI_TCHECK(ss.owned == 2);
	FYAI_TCHECK(ss.served == 2);
	/* A stream request has no timeout and ends with its answer. */
	FYAI_TCHECK(!ss.cr.done);
	peer_send(&p, "{\"jsonrpc\":\"2.0\",\"id\":5,\"result\":{}}\n");
	FYAI_TCHECK(!fyai_event_loop_run_until(loop(t), &ss.cr.done, TEST_BOUND_MS));
	FYAI_TCHECK(ss.cr.ok);
	fyrpc_request_destroy(req);
	peer_close(&p);
	printf("ok - stream notifications go to the owner of the request\n");
}

/*
 * A stream that is cancelled completes once. A message that the peer sent
 * before, and the answer that it sends after, do not reach its owner.
 */
static void test_stream_cancel(struct fyrpc_test *t)
{
	struct stream_seen ss = {};
	struct fyrpc_request *req;
	struct peer p;

	peer_open(t, &p);
	req = fyrpc_request_submit_stream(p.conn, "events/stream",
					  fy_map_empty, 5, on_stream_message,
					  on_complete, &ss);
	FYAI_TCHECK(req);
	FYAI_TCHECK(!strcmp(fyrpc_request_state(req), "awaiting"));
	peer_send(&p, "{\"jsonrpc\":\"2.0\",\"method\":\"n\",\"params\":"
		      "{\"progressToken\":5}}\n");
	fyrpc_request_cancel(req);
	FYAI_TCHECK(!strcmp(fyrpc_request_state(req), "cancelled"));
	FYAI_TCHECK(ss.cr.done && !ss.cr.ok);
	ss.cr.done = false;
	peer_send(&p, "{\"jsonrpc\":\"2.0\",\"id\":5,\"result\":{}}\n");
	FYAI_TCHECK(!fyai_event_loop_run_until(loop(t), NULL, 300));
	FYAI_TCHECK(!ss.owned && !ss.cr.done);
	FYAI_TCHECK(!strcmp(fyrpc_request_state(req), "cancelled"));
	fyrpc_request_destroy(req);
	peer_close(&p);
	printf("ok - a cancelled stream completes once\n");
}

/* ---- HTTP, against the mock server of libfynet ------------------------- */

#define SSE_TYPE "Content-Type: text/event-stream\r\n"

/* A connection to a mock server that answers from @script. */
struct web {
	struct fyai_http_mock m;
	struct fyrpc_conn *conn;
};

static void web_open(struct fyrpc_test *t, struct web *w,
		     const struct fyai_http_answer *script, size_t n,
		     const struct fyrpc_http_hooks *hooks)
{
	FYAI_TCHECK(curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK);
	fyai_http_mock_start(&w->m, loop(t), t->diag, script, n);
	w->conn = fyrpc_conn_http(test_jsonrpc_cfg(t), t->pump, w->m.url, 0,
				  "peer", NULL, hooks);
	FYAI_TCHECK(w->conn);
}

static void web_close(struct fyrpc_test *t, struct web *w)
{
	fyrpc_conn_destroy(w->conn);
	fyai_http_mock_stop(&w->m);
	fyai_curl_pump_release(t->pump);
	curl_global_cleanup();
}

/* Run the loop until @cond, for no longer than the bound of a test. */
#define WEB_UNTIL(t, cond)						\
	do {								\
		fyai_event_ms_t end_ = fyai_event_now_ms() + TEST_BOUND_MS; \
		while (!(cond) && fyai_event_now_ms() < end_)		\
			FYAI_TCHECK(fyai_event_loop_step(loop(t), 100) >= 0); \
		FYAI_TCHECK(cond);					\
	} while (0)

static void test_http_response(struct fyrpc_test *t)
{
	const struct fyai_http_answer script[] = {
		{ .status = 200, .body = "{\"jsonrpc\":\"2.0\",\"id\":1,"
					 "\"result\":{\"value\":42}}" },
	};
	struct call_result cr = {};
	struct fyrpc_request *req;
	struct web w;

	web_open(t, &w, script, 1, NULL);
	req = fyrpc_request_submit(w.conn, "ping", fy_map_empty, 1, false,
				   on_complete, &cr);
	FYAI_TCHECK(req);
	WEB_UNTIL(t, cr.done);
	FYAI_TCHECK(cr.ok);
	FYAI_TCHECK(fy_get(cr.result, "value", 0LL) == 42);
	FYAI_TCHECK(fyrpc_request_http_status(req) == 200);
	FYAI_TCHECK(w.m.nseen == 1 && !strcmp(w.m.seen[0].method, "POST"));
	FYAI_TCHECK(strstr(w.m.seen[0].body, "ping"));
	fyrpc_request_destroy(req);
	web_close(t, &w);
	printf("ok - a POST completes with its JSON answer\n");
}

/* A status outside 2xx fails the request, and the owner can read it. */
static void test_http_status(struct fyrpc_test *t)
{
	const struct fyai_http_answer script[] = {
		{ .status = 503, .body = "{\"busy\":true}" },
	};
	struct call_result cr = {};
	struct fyrpc_request *req;
	struct web w;

	web_open(t, &w, script, 1, NULL);
	req = fyrpc_request_submit(w.conn, "ping", fy_map_empty, 1, false,
				   on_complete, &cr);
	FYAI_TCHECK(req);
	WEB_UNTIL(t, cr.done);
	FYAI_TCHECK(!cr.ok);
	FYAI_TCHECK(fyrpc_request_http_status(req) == 503);
	FYAI_TCHECK(fyrpc_request_curl_code(req) == CURLE_OK);
	FYAI_TCHECK(strstr(fyrpc_request_response_body(req), "busy"));
	fyrpc_request_destroy(req);
	web_close(t, &w);
	printf("ok - a failed status is left to the owner\n");
}

/* The messages of an event stream go to the owner, up to the answer. */
static void test_http_stream(struct fyrpc_test *t)
{
	const struct fyai_http_answer script[] = {
		{ .status = 200, .headers = SSE_TYPE, .stream = true },
	};
	struct stream_seen ss = {};
	struct fyrpc_request *req;
	struct web w;

	web_open(t, &w, script, 1, NULL);
	req = fyrpc_request_submit_stream(w.conn, "events/stream", fy_map_empty,
					  5, on_stream_message, on_complete,
					  &ss);
	FYAI_TCHECK(req);
	WEB_UNTIL(t, w.m.stream);
	fyai_http_mock_push(&w.m, "data: {\"jsonrpc\":\"2.0\","
				  "\"method\":\"n\",\"params\":{}}\n\n");
	WEB_UNTIL(t, ss.owned == 1);
	FYAI_TCHECK(!ss.cr.done);
	fyai_http_mock_push(&w.m, "data: {\"jsonrpc\":\"2.0\",\"id\":5,"
				  "\"result\":{}}\n\n");
	fyai_http_mock_end(&w.m);
	WEB_UNTIL(t, ss.cr.done);
	FYAI_TCHECK(ss.cr.ok);
	fyrpc_request_destroy(req);
	web_close(t, &w);
	printf("ok - an event stream carries messages and the answer\n");
}

/* An answer that was cut is asked for again after the last event. */
static void test_http_resume(struct fyrpc_test *t)
{
	const struct fyai_http_answer script[] = {
		{ .status = 200, .headers = SSE_TYPE, .stream = true,
		  .cut = true, .body = "id: cut-1\nretry: 10\ndata:\n\n" },
		{ .status = 200, .headers = SSE_TYPE, .stream = true,
		  .cut = true, .body = "data: {\"jsonrpc\":\"2.0\",\"id\":1,"
				       "\"result\":{\"value\":7}}\n\n" },
	};
	struct call_result cr = {};
	struct fyrpc_request *req;
	struct web w;
	char last[32];

	web_open(t, &w, script, 2, NULL);
	fyrpc_conn_resume(w.conn, true);
	req = fyrpc_request_submit(w.conn, "call", fy_map_empty, 1, false,
				   on_complete, &cr);
	FYAI_TCHECK(req);
	WEB_UNTIL(t, cr.done);
	FYAI_TCHECK(cr.ok);
	FYAI_TCHECK(fy_get(cr.result, "value", 0LL) == 7);
	FYAI_TCHECK(w.m.nseen == 2 && !strcmp(w.m.seen[1].method, "GET"));
	FYAI_TCHECK(fyai_http_mock_header(&w.m, 1, "Last-Event-ID", last,
					  sizeof(last)));
	FYAI_TCHECK(!strcmp(last, "cut-1"));
	fyrpc_request_destroy(req);
	web_close(t, &w);
	printf("ok - a cut answer is resumed\n");
}

/*
 * A cancel while a request waits to resume its stream ends it at once, and no
 * resume is sent.
 */
static void test_cancel_resume(struct fyrpc_test *t)
{
	const struct fyai_http_answer script[] = {
		{ .status = 200, .headers = SSE_TYPE, .stream = true,
		  .cut = true, .body = "id: cut-1\nretry: 60000\ndata:\n\n" },
	};
	struct call_result cr = {};
	struct fyrpc_request *req;
	struct web w;

	web_open(t, &w, script, 1, NULL);
	fyrpc_conn_resume(w.conn, true);
	req = fyrpc_request_submit(w.conn, "call", fy_map_empty, 1, false,
				   on_complete, &cr);
	FYAI_TCHECK(req);
	FYAI_TCHECK(!fyai_event_loop_run_until(loop(t), NULL, 300));
	FYAI_TCHECK(w.m.nseen == 1);
	FYAI_TCHECK(!cr.done);
	FYAI_TCHECK(!strcmp(fyrpc_request_state(req), "streaming"));

	fyrpc_request_cancel(req);
	FYAI_TCHECK(cr.done && !cr.ok);
	FYAI_TCHECK(!strcmp(fyrpc_request_state(req), "cancelled"));

	fyrpc_request_destroy(req);
	web_close(t, &w);
	printf("ok - a cancel ends the wait of a resume\n");
}

/* A cancel closes the transfer, so the server sees the client leave. */
static void test_http_cancel(struct fyrpc_test *t)
{
	const struct fyai_http_answer script[] = {
		{ .status = 200, .body = "{}", .hold = true },
	};
	struct call_result cr = {};
	struct fyrpc_request *req;
	struct web w;

	web_open(t, &w, script, 1, NULL);
	req = fyrpc_request_submit(w.conn, "call", fy_map_empty, 1, false,
				   on_complete, &cr);
	FYAI_TCHECK(req);
	WEB_UNTIL(t, w.m.nheld == 1);
	fyrpc_request_cancel(req);
	WEB_UNTIL(t, cr.done && w.m.dropped == 1);
	FYAI_TCHECK(!cr.ok);
	fyrpc_request_destroy(req);
	web_close(t, &w);
	printf("ok - a cancel drops the transfer\n");
}

static int retry_headers(void *userdata, const char *method, fy_generic params,
			 struct curl_slist **headers)
{
	(void)userdata; (void)method; (void)params;
	*headers = curl_slist_append(*headers, "Authorization: Bearer old");
	return *headers ? 0 : -1;
}

static bool retry_hook(void *userdata, long status, const char *challenge,
		       const char *http_method, struct curl_slist **headers)
{
	int *retries = userdata;

	(void)challenge; (void)http_method;
	if (status != 401)
		return false;
	(*retries)++;
	*headers = curl_slist_append(*headers, "Authorization: Bearer new");
	return *headers != NULL;
}

/* A 401 is sent once more with the credential of the hook. */
static void test_http_retry(struct fyrpc_test *t)
{
	const struct fyai_http_answer script[] = {
		{ .status = 401, .body = "{}" },
		{ .status = 200, .body = "{\"jsonrpc\":\"2.0\",\"id\":1,"
					 "\"result\":{}}" },
	};
	int retries = 0;
	const struct fyrpc_http_hooks hooks = {
		.add_headers = retry_headers,
		.retry = retry_hook,
		.userdata = &retries,
	};
	struct call_result cr = {};
	struct fyrpc_request *req;
	struct web w;

	web_open(t, &w, script, 2, &hooks);
	req = fyrpc_request_submit(w.conn, "ping", fy_map_empty, 1, false,
				   on_complete, &cr);
	FYAI_TCHECK(req);
	WEB_UNTIL(t, cr.done);
	FYAI_TCHECK(cr.ok);
	FYAI_TCHECK(retries == 1 && w.m.nseen == 2);
	FYAI_TCHECK(!strcmp(w.m.seen[0].bearer, "old"));
	FYAI_TCHECK(!strcmp(w.m.seen[1].bearer, "new"));
	fyrpc_request_destroy(req);
	web_close(t, &w);
	printf("ok - a refused request is sent again\n");
}

static void test_serve_request(struct fyrpc_test *t)
{
	struct served sv = { .t = t };
	struct peer p;
	char line[512];

	peer_open(t, &p);
	FYAI_TCHECK(!fyrpc_conn_serve(p.conn, on_serve, &sv));

	peer_send(&p, "{\"jsonrpc\":\"2.0\",\"id\":7,\"method\":\"ping\","
		      "\"params\":{\"n\":41}}");
	FYAI_TCHECK(!fyai_event_loop_run_until(loop(t), NULL, 300));

	FYAI_TCHECK(sv.requests == 1);
	FYAI_TCHECK(!strcmp(sv.method, "ping"));
	FYAI_TCHECK(sv.arg == 41);

	/* The response must go back with the same id. */
	peer_recv(&p, line, sizeof(line));
	FYAI_TCHECK(strstr(line, "\"id\": 7") || strstr(line, "\"id\":7"));
	FYAI_TCHECK(strstr(line, "echo"));

	peer_close(&p);
	printf("ok - an inbound request is served and answered\n");
}

static void test_serve_notification(struct fyrpc_test *t)
{
	struct served sv = { .t = t };
	struct peer p;

	peer_open(t, &p);
	FYAI_TCHECK(!fyrpc_conn_serve(p.conn, on_serve, &sv));

	peer_send(&p, "{\"jsonrpc\":\"2.0\",\"method\":\"note\",\"params\":{\"n\":5}}");
	FYAI_TCHECK(!fyai_event_loop_run_until(loop(t), NULL, 300));

	FYAI_TCHECK(sv.notifications == 1);
	FYAI_TCHECK(sv.requests == 0);
	FYAI_TCHECK(sv.arg == 5);
	peer_close(&p);
	printf("ok - an inbound notification is served without a reply\n");
}

static void test_serve_error(struct fyrpc_test *t)
{
	struct served sv = { .t = t, .fail_next = true };
	struct peer p;
	char line[512];

	peer_open(t, &p);
	FYAI_TCHECK(!fyrpc_conn_serve(p.conn, on_serve, &sv));
	peer_send(&p, "{\"jsonrpc\":\"2.0\",\"id\":9,\"method\":\"ping\"}");
	FYAI_TCHECK(!fyai_event_loop_run_until(loop(t), NULL, 300));

	peer_recv(&p, line, sizeof(line));
	FYAI_TCHECK(strstr(line, "error"));
	FYAI_TCHECK(strstr(line, "refused"));
	FYAI_TCHECK(!strstr(line, "result"));
	peer_close(&p);
	printf("ok - a handler error becomes a JSON-RPC error response\n");
}

static void test_unserved_request_is_answered(struct fyrpc_test *t)
{
	struct peer p;
	char line[512];
	struct fyrpc_request *req;

	/* Reject a request when no handler is registered. */
	peer_open(t, &p);
	peer_send(&p, "{\"jsonrpc\":\"2.0\",\"method\":\"note\"}");
	peer_send(&p, "{\"jsonrpc\":\"2.0\",\"id\":3,\"method\":\"ping\"}");
	FYAI_TCHECK(!fyrpc_conn_serve(p.conn, NULL, NULL));
	/* Arm the reader the way an outstanding call would. */
	{
		struct call_result cr = {};

		req = fyrpc_request_submit(p.conn, "probe", fy_map_empty, 1,
					   false, on_complete, &cr);
		FYAI_TCHECK(req);
		FYAI_TCHECK(!fyai_event_loop_run_until(loop(t), NULL, 300));
		peer_recv(&p, line, sizeof(line));   /* our own probe */
		peer_recv(&p, line, sizeof(line));   /* the refusal */
		FYAI_TCHECK(strstr(line, "-32601"));
		fyrpc_request_cancel(req);
		fyrpc_request_destroy(req);
	}
	peer_close(&p);
	printf("ok - a request with no handler is refused, not dropped\n");
}

/* Deliver notifications while a request is pending. */
static void test_notification_during_request(struct fyrpc_test *t)
{
	struct call_result cr = {};
	struct served sv = { .t = t };
	struct fyrpc_request *req;
	struct peer p;

	peer_open(t, &p);
	FYAI_TCHECK(!fyrpc_conn_serve(p.conn, on_serve, &sv));
	req = fyrpc_request_submit(p.conn, "run", fy_map_empty, 11, false,
				   on_complete, &cr);
	FYAI_TCHECK(req);

	peer_send(&p, "{\"jsonrpc\":\"2.0\",\"method\":\"progress\",\"params\":{\"n\":1}}");
	peer_send(&p, "{\"jsonrpc\":\"2.0\",\"method\":\"progress\",\"params\":{\"n\":2}}");
	peer_send(&p, "{\"jsonrpc\":\"2.0\",\"id\":11,\"result\":{\"done\":true}}");
	FYAI_TCHECK(!fyai_event_loop_run_until(loop(t), &cr.done, TEST_BOUND_MS));

	FYAI_TCHECK(sv.notifications == 2);
	FYAI_TCHECK(sv.arg == 2);
	FYAI_TCHECK(cr.ok);
	fyrpc_request_destroy(req);
	peer_close(&p);
	printf("ok - notifications arrive while a request is outstanding\n");
}


/* Ignore non-frame lines and continue to process valid frames. */
static void test_skips_non_frames(struct fyrpc_test *t)
{
	struct served sv = { .t = t };
	struct peer p;

	peer_open(t, &p);
	FYAI_TCHECK(!fyrpc_conn_serve(p.conn, on_serve, &sv));

	peer_send(&p, "{\"jsonrpc\":\"2.0\",\"method\":\"note\",\"params\":{\"n\":1}}");
	peer_send(&p, "warning: something wrote to stdout");
	peer_send(&p, "");
	peer_send(&p, "   ");
	peer_send(&p, "{\"jsonrpc\":\"2.0\",\"method\":\"note\",\"params\":{\"n\":2}}");
	FYAI_TCHECK(!fyai_event_loop_run_until(loop(t), NULL, 300));

	FYAI_TCHECK(sv.notifications == 2);
	FYAI_TCHECK(sv.arg == 2);
	peer_close(&p);
	printf("ok - a stray line is skipped, not fatal to the stream\n");
}

static void test_read_yields(struct fyrpc_test *t)
{
	struct served sv = { .t = t };
	struct peer p;
	char *line;
	size_t payload_len = 5000;
	int rc;

	peer_open(t, &p);
	FYAI_TCHECK(!fyrpc_conn_serve(p.conn, on_serve, &sv));
	line = malloc(payload_len + 128);
	FYAI_TCHECK(line);
	rc = snprintf(line, payload_len + 128,
		      "{\"jsonrpc\":\"2.0\",\"method\":\"note\","
		      "\"params\":{\"text\":\"");
	FYAI_TCHECK(rc > 0);
	memset(line + rc, 'x', payload_len);
	strcpy(line + rc + payload_len, "\"}}\n");
	FYAI_TCHECK(write(p.to_client, line, strlen(line)) ==
		    (ssize_t)strlen(line));

	rc = fyai_event_loop_step(loop(t), TEST_BOUND_MS);
	FYAI_TCHECK(rc >= 0);
	FYAI_TCHECK(sv.notifications == 0);
	rc = fyai_event_loop_step(loop(t), TEST_BOUND_MS);
	FYAI_TCHECK(rc >= 0);
	FYAI_TCHECK(sv.notifications == 1);

	free(line);
	peer_close(&p);
	printf("ok - JSON-RPC reads yield between chunks\n");
}

static void test_malformed_frame_fails_pending(struct fyrpc_test *t)
{
	struct call_result cr = {};
	struct fyrpc_request *req;
	struct peer p;

	/*
	 * A peer that writes a broken frame and then holds the connection
	 * open must not leave a request outstanding indefinitely: the request
	 * carries no timeout here, so the protocol failure is its only way
	 * out.
	 */
	peer_open(t, &p);
	req = fyrpc_request_submit(p.conn, "ping", fy_map_empty, 1, false,
				   on_complete, &cr);
	FYAI_TCHECK(req);
	peer_send(&p, "{\"jsonrpc\":\"2.0\",\"id\":");
	FYAI_TCHECK(!fyai_event_loop_run_until(loop(t), &cr.done, TEST_BOUND_MS));

	FYAI_TCHECK(cr.done);
	FYAI_TCHECK(!cr.ok);
	fyrpc_request_destroy(req);
	peer_close(&p);
	printf("ok - an invalid frame settles the pending requests\n");
}

static void test_destroy_settles_pending(struct fyrpc_test *t)
{
	struct call_result cr = {};
	struct fyrpc_request *req;
	struct peer p;

	/* Destroying the connection completes its remaining requests. */
	peer_open(t, &p);
	req = fyrpc_request_submit(p.conn, "ping", fy_map_empty, 1, false,
				   on_complete, &cr);
	FYAI_TCHECK(req);
	fyrpc_conn_destroy(p.conn);
	p.conn = NULL;

	FYAI_TCHECK(cr.done);
	FYAI_TCHECK(!cr.ok);
	fyrpc_request_destroy(req);
	close(p.from_client);
	close(p.to_client);
	printf("ok - destruction settles an outstanding request\n");
}

static void test_closed_peer_is_no_error(struct fyrpc_test *t)
{
	struct sigaction ignore = { .sa_handler = SIG_IGN }, old;
	struct peer p;
	int i, rc;

	/*
	 * A peer that closed its end is gone, as the end of file of its output
	 * says. A write to it closes the connection and raises no error of its
	 * own: that error would be the first, and hide the cause that ended the
	 * peer.
	 */
	rc = sigaction(SIGPIPE, &ignore, &old);
	FYAI_TCHECK(!rc);
	peer_open(t, &p);
	close(p.from_client);
	p.from_client = -1;
	rc = fyrpc_notify(p.conn, "tty/resize", fy_map_empty);
	FYAI_TCHECK(!rc);
	for (i = 0; i < 10 && !fyrpc_conn_closed(p.conn); i++) {
		rc = fyai_event_loop_step(loop(t), TEST_BOUND_MS);
		FYAI_TCHECK(rc >= 0);
	}
	FYAI_TCHECK(fyrpc_conn_closed(p.conn));
	FYAI_TCHECK(!fyai_diag_got_error(t->diag));
	/* Nothing is left to wait for: a caller that flushes the connection
	 * before it exits must not wait for output that cannot be written. */
	FYAI_TCHECK(!fyrpc_conn_has_output(p.conn));
	peer_close(&p);
	rc = sigaction(SIGPIPE, &old, NULL);
	FYAI_TCHECK(!rc);
	printf("ok - a write to a closed peer is no error\n");
}

struct frame_log {
	int count;
	char last[256];
};

static void on_frame(struct fyrpc_conn *conn, fy_generic frame, void *data)
{
	struct frame_log *log = data;

	(void)conn;
	/* A frame with an ID and a method is not taken as a request. */
	FYAI_TCHECK(fy_get(frame, "id", 0LL) == 1);
	snprintf(log->last, sizeof(log->last), "%s",
		 fy_get(frame, "type", ""));
	log->count++;
}

static void test_frames(struct fyrpc_test *t)
{
	struct frame_log log = {};
	struct peer p;
	char buf[256];
	ssize_t n;
	int rc;

	/* Each object is a frame; none is answered or read as JSON-RPC. */
	peer_open(t, &p);
	rc = fyrpc_conn_frames(p.conn, on_frame, &log);
	FYAI_TCHECK(!rc);
	peer_send(&p, "{\"type\":\"user\",\"id\":1,\"method\":\"x\"}");
	while (!log.count) {
		rc = fyai_event_loop_step(loop(t), TEST_BOUND_MS);
		FYAI_TCHECK(rc > 0);
	}
	FYAI_TCHECK(!strcmp(log.last, "user"));
	rc = fyrpc_conn_send_frame(p.conn, fy_mapping(t->transient.gb,
						"type", "result"));
	FYAI_TCHECK(!rc);
	while (fyrpc_conn_has_output(p.conn)) {
		rc = fyai_event_loop_step(loop(t), TEST_BOUND_MS);
		FYAI_TCHECK(rc > 0);
	}
	n = read(p.from_client, buf, sizeof(buf) - 1);
	FYAI_TCHECK(n > 0);
	buf[n] = '\0';
	FYAI_TCHECK(strstr(buf, "result") && buf[n - 1] == '\n');
	peer_close(&p);
	printf("ok - a frame connection passes objects both ways\n");
}

static void test_socket_frames(struct fyrpc_test *t)
{
	struct frame_log log = {};
	struct fyrpc_conn *conn;
	int fd[2], rc;
	char buf[256];
	ssize_t n;
	const char *request = "{\"type\":\"user\",\"id\":1}\n";

	FYAI_TCHECK(!socketpair(AF_UNIX, SOCK_STREAM, 0, fd));
	conn = fyrpc_conn_socket(test_jsonrpc_cfg(t), fd[0], 1, "socket",
				 NULL);
	FYAI_TCHECK(conn);
	FYAI_TCHECK(!fyrpc_conn_frames(conn, on_frame, &log));
	FYAI_TCHECK(write(fd[1], request, strlen(request)) == (ssize_t)strlen(request));
	while (!log.count) {
		rc = fyai_event_loop_step(loop(t), TEST_BOUND_MS);
		FYAI_TCHECK(rc > 0);
	}
	FYAI_TCHECK(!strcmp(log.last, "user"));
	FYAI_TCHECK(!fyrpc_conn_send_frame(conn, fy_mapping(t->transient.gb,
							   "type", "result")));
	while (fyrpc_conn_has_output(conn)) {
		rc = fyai_event_loop_step(loop(t), TEST_BOUND_MS);
		FYAI_TCHECK(rc > 0);
	}
	n = read(fd[1], buf, sizeof(buf) - 1);
	FYAI_TCHECK(n > 0);
	buf[n] = 0;
	FYAI_TCHECK(strstr(buf, "result") && buf[n - 1] == '\n');
	fyrpc_conn_destroy(conn);
	close(fd[0]);
	close(fd[1]);
}

struct image_log {
	int count;
	size_t length;
	long long id;
};

static void on_image_frame(struct fyrpc_conn *conn, fy_generic frame,
			   void *data)
{
	struct image_log *log = data;
	fy_generic text = fy_get(frame, "data", fy_invalid);

	(void)conn;
	log->length = strlen(fy_castp(&text, ""));
	log->id = fy_get(frame, "id", 0LL);
	log->count++;
}

static void image_pair(struct fyrpc_test *t, struct fyrpc_conn *conn[2],
		       int fd[2], struct image_log log[2])
{
	int i;

	memset(log, 0, 2 * sizeof(*log));
	FYAI_TCHECK(!socketpair(AF_UNIX, SOCK_STREAM, 0, fd));
	for (i = 0; i < 2; i++) {
		conn[i] = fyrpc_conn_socket(test_jsonrpc_cfg(t), fd[i], 1,
					    "image", NULL);
		FYAI_TCHECK(conn[i]);
		FYAI_TCHECK(!fyrpc_conn_set_image(conn[i]));
		FYAI_TCHECK(!fyrpc_conn_frames(conn[i], on_image_frame, &log[i]));
	}
}

static void test_image_frames(struct fyrpc_test *t)
{
	struct image_log log[2] = {};
	struct fyrpc_conn *conn[2];
	struct fy_generic_builder *gb = t->transient.gb;
	size_t sizes[] = { 1, 5000, 300000 }, i;
	char *text;
	int fd[2], rc;

	if (getenv("FYAI_REMOTE_NO_IMAGE")) {
		printf("ok - no image mode here\n");
		return;
	}
	image_pair(t, conn, fd, log);
	for (i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
		text = malloc(sizes[i] + 1);
		FYAI_TCHECK(text);
		memset(text, 'x', sizes[i]);
		text[sizes[i]] = '\0';
		FYAI_TCHECK(!fyrpc_conn_send_frame(conn[0], fy_mapping(gb,
			"type", "t", "id", (long long)i + 1, "data", (const char *)text)));
		while (log[1].count != (int)i + 1) {
			rc = fyai_event_loop_step(loop(t), TEST_BOUND_MS);
			FYAI_TCHECK(rc > 0);
		}
		FYAI_TCHECK(log[1].length == sizes[i] && log[1].id == (long long)i + 1);
		free(text);
	}
	fyrpc_conn_destroy(conn[0]);
	fyrpc_conn_destroy(conn[1]);
	close(fd[0]);
	close(fd[1]);
	printf("ok - frames cross a connection as images\n");
}

/* A peer that sends a damaged image or a wrong length ends the connection. */
static void test_image_damaged(struct fyrpc_test *t)
{
	struct image_log log[2] = {};
	struct fyrpc_conn *conn[2];
	struct fy_generic_builder *gb = t->transient.gb;
	unsigned char *image, *frame;
	size_t size, i, bad = 0;
	uint64_t len;
	int fd[2], rc;

	if (getenv("FYAI_REMOTE_NO_IMAGE")) {
		printf("ok - no image mode here\n");
		return;
	}
	image = fyrpc_image_encode(NULL, fy_mapping(gb, "type", "t", "id", 1LL,
		"data", "a string that is long enough to be out of line",
		"list", fy_sequence(gb, "x", "another string out of line, too")),
		&size);
	FYAI_TCHECK(image);
	frame = malloc(sizeof(len) + size);
	FYAI_TCHECK(frame);
	len = size;
	/* each damaged copy goes to a connection of its own */
	for (i = 32; i < size; i += 8) {
		memcpy(frame, &len, sizeof(len));
		memcpy(frame + sizeof(len), image, size);
		memset(frame + sizeof(len) + i, 0xff, 8);
		image_pair(t, conn, fd, log);
		FYAI_TCHECK(write(fd[1], frame, sizeof(len) + size) ==
			    (ssize_t)(sizeof(len) + size));
		/* The frame is read, or refused and the connection ends. */
		while (!log[0].count && !fyrpc_conn_closed(conn[0])) {
			rc = fyai_event_loop_step(loop(t), TEST_BOUND_MS);
			FYAI_TCHECK(rc > 0);
		}
		bad += !log[0].count;
		fyrpc_conn_destroy(conn[0]);
		fyrpc_conn_destroy(conn[1]);
		close(fd[0]);
		close(fd[1]);
	}
	FYAI_TCHECK(bad > 0);
	/* a length that is no image */
	len = ~(uint64_t)0;
	image_pair(t, conn, fd, log);
	FYAI_TCHECK(write(fd[1], &len, sizeof(len)) == (ssize_t)sizeof(len));
	while (!fyrpc_conn_closed(conn[0])) {
		rc = fyai_event_loop_step(loop(t), TEST_BOUND_MS);
		FYAI_TCHECK(rc > 0);
	}
	FYAI_TCHECK(fyrpc_conn_closed(conn[0]) && !log[0].count);
	fyrpc_conn_destroy(conn[0]);
	fyrpc_conn_destroy(conn[1]);
	close(fd[0]);
	close(fd[1]);
	free(frame);
	fyrpc_image_free(image);
	printf("ok - a damaged image ends the connection\n");
}

struct tunnel_log {
	int count;
	long long id;
	char method[32];
};

static int tunnel_send(void *userdata, fy_generic frame)
{
	struct tunnel_log *log = userdata;

	log->count++;
	log->id = fy_get(frame, "id", -1LL);
	snprintf(log->method, sizeof(log->method), "%s",
		 fy_get(frame, "method", ""));
	return 0;
}

static void test_tunnel_request(struct fyrpc_test *t)
{
	struct tunnel_log log = {};
	struct call_result cr = {};
	struct fyrpc_request *req;
	struct fyrpc_conn *conn;

	/* The owner carries the request and hands back the response. */
	conn = fyrpc_conn_tunnel(test_jsonrpc_cfg(t), 1, "tunnel", NULL,
				 tunnel_send, &log);
	FYAI_TCHECK(conn);
	req = fyrpc_request_submit(conn, "tools/list", fy_map_empty, 5, false,
				   on_complete, &cr);
	FYAI_TCHECK(req);
	FYAI_TCHECK(log.count == 1 && log.id == 5);
	FYAI_TCHECK(!strcmp(log.method, "tools/list"));
	FYAI_TCHECK(!cr.done);
	fyrpc_conn_tunnel_receive(conn, fy_mapping(t->transient.gb,
		"jsonrpc", "2.0", "id", 5LL,
		"result", fy_mapping(t->transient.gb, "value", 7LL)));
	FYAI_TCHECK(cr.done && cr.ok);
	FYAI_TCHECK(fy_get(cr.result, "value", 0LL) == 7);
	fyrpc_request_destroy(req);
	fyrpc_conn_destroy(conn);
	printf("ok - a tunnel completes a request with its response\n");
}

/* A result and error data last as long as their request. */
static void test_values_outlive_transient(struct fyrpc_test *t)
{
	struct call_result ok = {}, failed = {};
	struct fyrpc_request *req_ok, *req_failed;
	fy_generic data;
	struct peer p;

	peer_open(t, &p);
	req_ok = fyrpc_request_submit(p.conn, "ping", fy_map_empty, 1, false,
				      on_complete, &ok);
	req_failed = fyrpc_request_submit(p.conn, "ping", fy_map_empty, 2,
					  false, on_complete, &failed);
	FYAI_TCHECK(req_ok && req_failed);
	fyrpc_request_quiet(req_failed);
	peer_send(&p, "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":"
		  "{\"text\":\"a result that is not stored inline\"}}");
	peer_send(&p, "{\"jsonrpc\":\"2.0\",\"id\":2,\"error\":"
		  "{\"code\":-1,\"data\":"
		  "{\"text\":\"error data that is not stored inline\"}}}");
	FYAI_TCHECK(!fyai_event_loop_run_until(loop(t), &ok.done,
					       TEST_BOUND_MS));
	FYAI_TCHECK(!fyai_event_loop_run_until(loop(t), &failed.done,
					       TEST_BOUND_MS));

	renew_transient(t);

	FYAI_TCHECK(!strcmp(fy_get(fyrpc_request_result(req_ok), "text", ""),
			    "a result that is not stored inline"));
	data = fyrpc_request_error_data(req_failed);
	FYAI_TCHECK(!strcmp(fy_get(data, "text", ""),
			    "error data that is not stored inline"));
	fyrpc_request_destroy(req_ok);
	fyrpc_request_destroy(req_failed);
	peer_close(&p);
	printf("ok - results and error data belong to their request\n");
}

static void on_complete_builder(struct fyrpc_request *req, void *userdata)
{
	struct call_result *cr = userdata;

	FYAI_TCHECK(cr->t->transient.gb);
	on_complete(req, userdata);
}

/* A completion that comes outside a turn finds the builder of a turn. */
static void test_completion_has_turn_builder(struct fyrpc_test *t)
{
	struct call_result cr = { .t = t };
	struct fyrpc_request *req;
	struct peer p;

	peer_open(t, &p);
	req = fyrpc_request_submit(p.conn, "ping", fy_map_empty, 1, false,
				   on_complete_builder, &cr);
	FYAI_TCHECK(req);
	/* The turn ends while the request waits. */
	fyai_transient_cleanup(&t->transient);
	peer_send(&p, "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{}}");
	FYAI_TCHECK(!fyai_event_loop_run_until(loop(t), &cr.done, TEST_BOUND_MS));
	FYAI_TCHECK(cr.ok);
	fyrpc_request_destroy(req);
	peer_close(&p);
	printf("ok - a completion finds the builder of a turn\n");
}

static void test_tunnel_notification(struct fyrpc_test *t)
{
	struct tunnel_log log = {};
	struct call_result cr = {};
	struct fyrpc_request *req;
	struct fyrpc_conn *conn;

	/* A notification completes after its submit returns. */
	conn = fyrpc_conn_tunnel(test_jsonrpc_cfg(t), 1, "tunnel", NULL,
				 tunnel_send, &log);
	FYAI_TCHECK(conn);
	req = fyrpc_request_submit(conn, "notifications/initialized",
				   fy_map_empty, 0, true, on_complete, &cr);
	FYAI_TCHECK(req);
	FYAI_TCHECK(log.count == 1 && log.id == -1);
	FYAI_TCHECK(!cr.done);
	FYAI_TCHECK(!fyai_event_loop_run_until(loop(t), &cr.done, TEST_BOUND_MS));
	FYAI_TCHECK(cr.ok);
	fyrpc_request_destroy(req);
	fyrpc_conn_destroy(conn);
	printf("ok - a tunnel notification completes after its submit\n");
}

static void test_tunnel_close_settles(struct fyrpc_test *t)
{
	struct tunnel_log log = {};
	struct call_result cr = {};
	struct fyrpc_request *req;
	struct fyrpc_conn *conn;

	/* A tunnel whose peer is gone fails what waits for it. */
	conn = fyrpc_conn_tunnel(test_jsonrpc_cfg(t), 0, "tunnel", NULL,
				 tunnel_send, &log);
	FYAI_TCHECK(conn);
	req = fyrpc_request_submit(conn, "tools/call", fy_map_empty, 2, false,
				   on_complete, &cr);
	FYAI_TCHECK(req);
	fyrpc_conn_tunnel_close(conn, "is gone");
	FYAI_TCHECK(cr.done && !cr.ok);
	FYAI_TCHECK(!fyrpc_request_submit(conn, "x", fy_map_empty, 3, false,
					  on_complete, &cr));
	fyrpc_request_destroy(req);
	fyrpc_conn_destroy(conn);
	printf("ok - closing a tunnel settles its requests\n");
}

/* Run one test with an isolated context. */
/* Read what the connection queued for its peer. */
static void peer_drain(struct fyrpc_test *t, struct peer *p, char *buf,
		       size_t cap)
{
	ssize_t n;

	while (fyrpc_conn_has_output(p->conn))
		FYAI_TCHECK(fyai_event_loop_step(loop(t), TEST_BOUND_MS) >= 0);
	n = read(p->from_client, buf, cap - 1);
	FYAI_TCHECK(n > 0);
	buf[n] = '\0';
}

static fy_generic on_batch_serve(struct fyrpc_conn *conn, const char *method,
				 fy_generic params, fy_generic id,
				 void *userdata, fy_generic *errorp)
{

	FYAI_TCHECK(fyrpc_conn_in_batch(conn));
	return on_serve(conn, method, params, id, userdata, errorp);
}

static void test_batches(struct fyrpc_test *t)
{
	struct served sv = { .t = t };
	struct peer p;
	char out[1024];

	peer_open(t, &p);
	FYAI_TCHECK(!fyrpc_conn_in_batch(p.conn));
	FYAI_TCHECK(!fyrpc_conn_in_batch(NULL));
	fyrpc_conn_accept_batches(NULL);
	fyrpc_conn_accept_batches(p.conn);
	FYAI_TCHECK(!fyrpc_conn_serve(p.conn, on_batch_serve, &sv));
	/* an id may be larger than a C int */
	peer_send(&p, "[{\"jsonrpc\":\"2.0\",\"id\":12391239123,\"method\":\"a\","
		      "\"params\":{\"n\":4}},"
		      "{\"jsonrpc\":\"2.0\",\"method\":\"b\"},7]");
	while (!sv.requests || !sv.notifications)
		FYAI_TCHECK(fyai_event_loop_step(loop(t), TEST_BOUND_MS) >= 0);
	/* One frame answers the request and refuses the item that is none. */
	peer_drain(t, &p, out, sizeof(out));
	FYAI_TCHECK(out[0] == '[' && strchr(out, '\n') == out + strlen(out) - 1);
	FYAI_TCHECK(strstr(out, "\"echo\"") && strstr(out, "-32600"));
	FYAI_TCHECK(strstr(out, "12391239123"));
	FYAI_TCHECK(!fyrpc_conn_in_batch(p.conn));
	/* An empty batch is refused as one request. */
	peer_send(&p, "[]");
	FYAI_TCHECK(!fyai_event_loop_run_until(loop(t), NULL, 100));
	peer_drain(t, &p, out, sizeof(out));
	FYAI_TCHECK(out[0] == '{' && strstr(out, "-32600"));
	peer_close(&p);
}

/* A frame that is encoded once goes as the same line to each connection. */
static void test_encoded_frames(struct fyrpc_test *t)
{
	struct peer a, b;
	const char *line;
	char out[2][256];

	peer_open(t, &a);
	peer_open(t, &b);
	line = fyrpc_frame_encode(t->transient.gb,
				  fy_mapping(t->transient.gb, "k", 1));
	FYAI_TCHECK(line && strstr(line, "\"k\"") && !strchr(line, '\n'));
	FYAI_TCHECK(!fyrpc_conn_output_size(a.conn));
	FYAI_TCHECK(!fyrpc_conn_send_encoded(a.conn, line));
	FYAI_TCHECK(!fyrpc_conn_send_encoded(b.conn, line));
	FYAI_TCHECK(fyrpc_conn_output_size(a.conn) == strlen(line) + 1);
	FYAI_TCHECK(!fyrpc_conn_output_size(NULL));
	peer_drain(t, &a, out[0], sizeof(out[0]));
	peer_drain(t, &b, out[1], sizeof(out[1]));
	FYAI_TCHECK(!strncmp(out[0], line, strlen(line)) &&
		    !strcmp(out[0] + strlen(line), "\n") && !strcmp(out[0], out[1]));
	FYAI_TCHECK(fyrpc_conn_send_encoded(NULL, line) == -1);

	FYAI_TCHECK(!strncmp(fyrpc_image_feature(), "image-", 6));
	FYAI_TCHECK(!fyrpc_conn_image(a.conn) && !fyrpc_conn_image(NULL));
	FYAI_TCHECK(!fyrpc_conn_set_image(a.conn));
	FYAI_TCHECK(fyrpc_conn_image(a.conn));
	peer_close(&a);
	peer_close(&b);
}

/*
 * A write that finds the peer gone says so. What the peer sent before it left
 * is still read, and a close that the owner expects raises nothing.
 */
static void test_peer_left(struct fyrpc_test *t)
{
	struct sigaction ignore = { .sa_handler = SIG_IGN }, old;
	struct call_result cr = {};
	struct fyrpc_request *req;
	struct peer p;

	FYAI_TCHECK(!sigaction(SIGPIPE, &ignore, &old));
	peer_open(t, &p);
	req = fyrpc_request_submit(p.conn, "ping", fy_map_empty, 1, false,
				   on_complete, &cr);
	FYAI_TCHECK(req);
	FYAI_TCHECK(!fyai_event_loop_run_until(loop(t), NULL, 50));
	FYAI_TCHECK(!fyrpc_conn_peer_left(p.conn));
	fyrpc_conn_expect_close(p.conn);
	fyrpc_conn_expect_close(NULL);
	peer_send(&p, "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{}}");
	close(p.from_client);
	p.from_client = -1;
	close(p.to_client);
	p.to_client = -1;
	FYAI_TCHECK(!fyrpc_notify(p.conn, "late", fy_map_empty));
	WEB_UNTIL(t, fyrpc_conn_closed(p.conn));
	FYAI_TCHECK(fyrpc_conn_peer_left(p.conn));
	FYAI_TCHECK(cr.done && cr.ok);
	FYAI_TCHECK(!fyai_diag_got_error(t->diag));
	fyrpc_request_destroy(req);
	peer_close(&p);
	FYAI_TCHECK(!sigaction(SIGPIPE, &old, NULL));
}

static void test_stdio_timeout(struct fyrpc_test *t)
{
	struct call_result cr = {};
	struct fyrpc_request *req;
	struct peer p;

	peer_open(t, &p);	/* its timeout is one second */
	req = fyrpc_request_submit(p.conn, "ping", fy_map_empty, 1, false,
				   on_complete, &cr);
	FYAI_TCHECK(req);
	WEB_UNTIL(t, cr.done);
	FYAI_TCHECK(!cr.ok && !strcmp(fyrpc_request_state(req), "failed"));
	FYAI_TCHECK(fyai_diag_got_error(t->diag));
	fyrpc_request_destroy(req);
	peer_close(&p);
}

/* A body of events with no type of content is read as a whole. */
static void test_http_sse_body(struct fyrpc_test *t)
{
	const struct fyai_http_answer script[] = {
		{ .status = 200, .headers = "X-Test: 1\r\n",
		  .body = "data: {\"jsonrpc\":\"2.0\",\"method\":\"note\","
			  "\"params\":{\"n\":3}}\n\n"
			  "data: {\"jsonrpc\":\"2.0\",\"id\":1,"
			  "\"result\":{\"value\":7}}\n" },
	};
	struct served sv = { .t = t };
	struct call_result cr = {};
	struct fyrpc_request *req;
	struct web w;

	web_open(t, &w, script, 1, NULL);
	FYAI_TCHECK(!fyrpc_conn_serve(w.conn, on_serve, &sv));
	req = fyrpc_request_submit(w.conn, "ping", fy_map_empty, 1, false,
				   on_complete, &cr);
	FYAI_TCHECK(req);
	WEB_UNTIL(t, cr.done);
	FYAI_TCHECK(cr.ok && fy_get(cr.result, "value", 0LL) == 7);
	FYAI_TCHECK(sv.notifications == 1 && sv.arg == 3);
	fyrpc_request_destroy(req);
	web_close(t, &w);
}

struct refusal {
	int count;
	long status;
};

static void on_refused(void *data, long status)
{
	struct refusal *r = data;

	r->count++;
	r->status = status;
}

/* The stream of a server is served, and opens again from its last event. */
static void test_http_listen(struct fyrpc_test *t)
{
	const struct fyai_http_answer script[] = {
		{ .status = 200, .stream = true,
		  .headers = "Content-Type: text/event-stream\r\n",
		  .body = "retry: 10\nid: e1\ndata: {\"jsonrpc\":\"2.0\","
			  "\"method\":\"note\",\"params\":{\"n\":5}}\n\n"
			  "data: not json\n\n" },
		{ .status = 200, .stream = true,
		  .headers = "Content-Type: text/event-stream\r\n",
		  .body = ":\n\n" },
	};
	struct served sv = { .t = t };
	struct web w;
	char last[32];

	web_open(t, &w, script, 2, NULL);
	FYAI_TCHECK(!fyrpc_conn_serve(w.conn, on_serve, &sv));
	FYAI_TCHECK(!fyrpc_conn_listening(w.conn));
	FYAI_TCHECK(!fyrpc_conn_listen(w.conn, NULL, NULL));
	FYAI_TCHECK(!fyrpc_conn_listen(w.conn, NULL, NULL));
	FYAI_TCHECK(fyrpc_conn_listening(w.conn));
	WEB_UNTIL(t, sv.notifications == 1);
	FYAI_TCHECK(sv.arg == 5);
	FYAI_TCHECK(!strcmp(w.m.seen[0].method, "GET"));
	fyai_http_mock_end(&w.m);
	WEB_UNTIL(t, w.m.nseen == 2 && w.m.stream);
	FYAI_TCHECK(fyai_http_mock_header(&w.m, 1, "Last-Event-ID", last,
					  sizeof(last)));
	FYAI_TCHECK(!strcmp(last, "e1"));
	fyrpc_conn_shutdown(w.conn, "stops");
	FYAI_TCHECK(!fyrpc_conn_listening(w.conn));
	FYAI_TCHECK(fyrpc_conn_listen(w.conn, NULL, NULL) == -1);
	web_close(t, &w);
}

static void test_http_listen_refused(struct fyrpc_test *t)
{
	const struct fyai_http_answer script[] = {
		{ .status = 405, .body = "no stream" },
	};
	struct refusal r = {};
	struct web w;

	web_open(t, &w, script, 1, NULL);
	FYAI_TCHECK(!fyrpc_conn_listen(w.conn, on_refused, &r));
	WEB_UNTIL(t, r.count);
	FYAI_TCHECK(r.count == 1 && r.status == 405);
	FYAI_TCHECK(!fyrpc_conn_listening(w.conn));
	web_close(t, &w);
}

/* A server that asks for a wait past the timeout is not taken up again. */
static void test_http_resume_timeout(struct fyrpc_test *t)
{
	const struct fyai_http_answer script[] = {
		{ .status = 200,
		  .headers = "Content-Type: text/event-stream\r\n",
		  .body = "retry: 60000\nid: e1\ndata:\n\n" },
	};
	struct call_result cr = {};
	struct fyrpc_request *req;
	struct web w;

	web_open(t, &w, script, 1, NULL);
	fyrpc_conn_destroy(w.conn);
	w.conn = fyrpc_conn_http(test_jsonrpc_cfg(t), t->pump, w.m.url, 5,
				 "peer", NULL, NULL);
	FYAI_TCHECK(w.conn);
	fyrpc_conn_resume(w.conn, true);
	req = fyrpc_request_submit(w.conn, "ping", fy_map_empty, 1, false,
				   on_complete, &cr);
	FYAI_TCHECK(req);
	WEB_UNTIL(t, cr.done);
	FYAI_TCHECK(!cr.ok && w.m.nseen == 1);
	fyrpc_request_destroy(req);
	web_close(t, &w);
}

static int jsonrpc_run(void (*testfn)(struct fyrpc_test *t))
{
	struct fyrpc_test t = {};

	t.diag = fyai_diag_create();
	t.loop = fyai_loop_create(t.diag);
	FYAI_TCHECK(t.diag && t.loop);
	t.pump = fyai_curl_pump_create(t.loop, t.diag);
	FYAI_TCHECK(t.pump);
	setup_builders(&t);

	testfn(&t);

	fyai_diag_drain(t.diag);
	fyai_curl_pump_destroy(t.pump);
	fyai_loop_destroy(t.loop);
	fyai_diag_destroy(t.diag);
	fyai_transient_cleanup(&t.transient);
	fy_generic_builder_destroy(t.work_gb);
	fy_allocator_destroy(t.work_allocator);
	return 0;
}

int jsonrpc_batches(void)
{
	return jsonrpc_run(test_batches);
}

int jsonrpc_encoded_frames(void)
{
	return jsonrpc_run(test_encoded_frames);
}

int jsonrpc_peer_left(void)
{
	return jsonrpc_run(test_peer_left);
}

int jsonrpc_stdio_timeout(void)
{
	return jsonrpc_run(test_stdio_timeout);
}

int jsonrpc_http_sse_body(void)
{
	return jsonrpc_run(test_http_sse_body);
}

int jsonrpc_http_listen(void)
{
	return jsonrpc_run(test_http_listen);
}

int jsonrpc_http_listen_refused(void)
{
	return jsonrpc_run(test_http_listen_refused);
}

int jsonrpc_http_resume_timeout(void)
{
	return jsonrpc_run(test_http_resume_timeout);
}

int jsonrpc_request_response(void)
{
	return jsonrpc_run(test_request_response);
}

int jsonrpc_ignores_other_ids(void)
{
	return jsonrpc_run(test_ignores_other_ids);
}

int jsonrpc_error_response(void)
{
	return jsonrpc_run(test_error_response);
}

int jsonrpc_notification(void)
{
	return jsonrpc_run(test_notification);
}

int jsonrpc_cancel(void)
{
	return jsonrpc_run(test_cancel);
}

int jsonrpc_cancel_notifies(void)
{
	return jsonrpc_run(test_cancel_notifies);
}

int jsonrpc_stream_cancel(void)
{
	return jsonrpc_run(test_stream_cancel);
}

int jsonrpc_cancel_resume(void)
{
	return jsonrpc_run(test_cancel_resume);
}

int jsonrpc_http_response(void)
{
	return jsonrpc_run(test_http_response);
}

int jsonrpc_http_status(void)
{
	return jsonrpc_run(test_http_status);
}

int jsonrpc_http_stream(void)
{
	return jsonrpc_run(test_http_stream);
}

int jsonrpc_http_resume(void)
{
	return jsonrpc_run(test_http_resume);
}

int jsonrpc_http_cancel(void)
{
	return jsonrpc_run(test_http_cancel);
}

int jsonrpc_http_retry(void)
{
	return jsonrpc_run(test_http_retry);
}

int jsonrpc_stream_routes(void)
{
	return jsonrpc_run(test_stream_routes);
}

int jsonrpc_serve_request(void)
{
	return jsonrpc_run(test_serve_request);
}

int jsonrpc_serve_notification(void)
{
	return jsonrpc_run(test_serve_notification);
}

int jsonrpc_serve_error(void)
{
	return jsonrpc_run(test_serve_error);
}

int jsonrpc_unserved_request_is_answered(void)
{
	return jsonrpc_run(test_unserved_request_is_answered);
}

int jsonrpc_notification_during_request(void)
{
	return jsonrpc_run(test_notification_during_request);
}

int jsonrpc_skips_non_frames(void)
{
	return jsonrpc_run(test_skips_non_frames);
}

int jsonrpc_read_yields(void)
{
	return jsonrpc_run(test_read_yields);
}

int jsonrpc_malformed_frame_fails_pending(void)
{
	return jsonrpc_run(test_malformed_frame_fails_pending);
}

int jsonrpc_destroy_settles_pending(void)
{
	return jsonrpc_run(test_destroy_settles_pending);
}

int jsonrpc_closed_peer_is_no_error(void)
{
	return jsonrpc_run(test_closed_peer_is_no_error);
}

int jsonrpc_frames(void)
{
	return jsonrpc_run(test_frames);
}

int jsonrpc_tunnel_request(void)
{
	return jsonrpc_run(test_tunnel_request);
}

int jsonrpc_tunnel_notification(void)
{
	return jsonrpc_run(test_tunnel_notification);
}

int jsonrpc_tunnel_close_settles(void)
{
	return jsonrpc_run(test_tunnel_close_settles);
}

int jsonrpc_values_outlive_transient(void)
{
	return jsonrpc_run(test_values_outlive_transient);
}

int jsonrpc_completion_has_turn_builder(void)
{
	return jsonrpc_run(test_completion_has_turn_builder);
}

int jsonrpc_socket_frames(void)
{
	return jsonrpc_run(test_socket_frames);
}

int jsonrpc_image_frames(void)
{
	return jsonrpc_run(test_image_frames);
}

int jsonrpc_image_damaged(void)
{
	return jsonrpc_run(test_image_damaged);
}
