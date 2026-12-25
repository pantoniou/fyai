/*
 * fyai_jsonrpc_test.c - unit tests for the async JSON-RPC transport
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 *
 * These drive the stdio transport end to end over a pipe pair on one event
 * loop: the client half is the module under test, the "server" half is the
 * test writing framed responses. The HTTP transport is exercised by the
 * functional MCP cases against the mock provider.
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
#include <netinet/in.h>
#include <curl/curl.h>

#include "fyai.h"
#include "fyai_curl.h"
#include "fyai_event.h"
#include "fyai_host.h"
#include "fyai_jsonrpc.h"
#include "fyai_test.h"

#include "fyai_test_registry.h"
#include "fyai_test_diag.h"

FYAI_TEST_ENTRY(jsonrpc, request_response, jsonrpc_request_response)
FYAI_TEST_ENTRY(jsonrpc, ignores_other_ids, jsonrpc_ignores_other_ids)
FYAI_TEST_ENTRY(jsonrpc, error_response, jsonrpc_error_response)
FYAI_TEST_ENTRY(jsonrpc, notification, jsonrpc_notification)
FYAI_TEST_ENTRY(jsonrpc, cancel, jsonrpc_cancel)
FYAI_TEST_ENTRY(jsonrpc, cancel_notifies, jsonrpc_cancel_notifies)
FYAI_TEST_ENTRY(jsonrpc, stream_routes, jsonrpc_stream_routes)
FYAI_TEST_ENTRY(jsonrpc, stream_cancel, jsonrpc_stream_cancel)
FYAI_TEST_ENTRY(jsonrpc, cancel_resume, jsonrpc_cancel_resume)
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

static struct fyai_cfg test_cfg;
static struct fyai_loop test_loop = { .dump_fd = -1 };
static struct fyai_ctx test_ctx = { .cfg = &test_cfg, .loop = &test_loop };

/* The connection component is held by the context; set up before any test runs. */
static void __attribute__((constructor)) test_link_setup(void)
{
	fyai_test_attach(&test_ctx);
}

struct call_result {
	volatile bool done;
	bool ok;
	fy_generic result;
};

static void on_complete(struct jsonrpc_request *req, void *userdata)
{
	struct call_result *cr = userdata;

	FYAI_TCHECK(jsonrpc_request_done(req));
	cr->ok = jsonrpc_request_ok(req);
	cr->result = jsonrpc_request_result(req);
	cr->done = true;
}

/* A client connection whose peer is two pipes the test drives directly. */
struct peer {
	struct jsonrpc_conn *conn;
	int to_client;		/* test writes responses here (client stdout) */
	int from_client;	/* test reads requests here (client stdin) */
};

static void peer_open(struct peer *p)
{
	int reqpipe[2], resppipe[2];

	FYAI_TCHECK(!pipe(reqpipe));
	FYAI_TCHECK(!pipe(resppipe));
	/* client writes requests to reqpipe[1], reads responses from resppipe[0]. */
	p->from_client = reqpipe[0];
	p->to_client = resppipe[1];
	p->conn = jsonrpc_conn_stdio(fyai_jsonrpc_cfg(&test_ctx), reqpipe[1], resppipe[0], 1,
				     "peer", NULL);
	FYAI_TCHECK(p->conn);
}

static void peer_close(struct peer *p)
{
	jsonrpc_conn_destroy(p->conn);
	close(p->from_client);
	close(p->to_client);
}

static void peer_send(struct peer *p, const char *line)
{
	size_t len = strlen(line);

	FYAI_TCHECK(write(p->to_client, line, len) == (ssize_t)len);
	FYAI_TCHECK(write(p->to_client, "\n", 1) == 1);
}

static void setup_transient(void)
{
	struct fy_auto_allocator_cfg acfg;
	struct fy_generic_builder_cfg gbc;

	memset(&acfg, 0, sizeof(acfg));
	acfg.scenario = FYAST_PER_TAG_FREE_DEDUP;
	fyai_test_transient_of(&test_ctx)->allocator = fy_allocator_create("auto", &acfg);
	memset(&gbc, 0, sizeof(gbc));
	gbc.flags = FYGBCF_SCOPE_LEADER | FYGBCF_DEDUP_ENABLED | FYGBCF_CREATE_TAG;
	gbc.allocator = fyai_test_transient_of(&test_ctx)->allocator;
	gbc.parent = fyai_test_arena_of(&test_ctx)->gb;
	fyai_test_transient_of(&test_ctx)->gb = fy_generic_builder_create(&gbc);
	FYAI_TCHECK(fyai_test_transient_of(&test_ctx)->gb);
}

static void setup_builders(void)
{
	struct fy_auto_allocator_cfg acfg;
	memset(&acfg, 0, sizeof(acfg));
	acfg.scenario = FYAST_PER_TAG_FREE_DEDUP;
	fyai_test_arena_of(&test_ctx)->gb = fy_generic_builder_create(&(struct fy_generic_builder_cfg){
		.flags = FYGBCF_SCOPE_LEADER | FYGBCF_DEDUP_ENABLED |
			 FYGBCF_CREATE_TAG,
		.allocator = fy_allocator_create("auto", &acfg),
	});
	FYAI_TCHECK(fyai_test_arena_of(&test_ctx)->gb);

	setup_transient();
}

/* Release the builder of the turn, so that a value left in it is gone. */
static void renew_transient(void)
{
	struct fyai_transient *t = fyai_test_transient_of(&test_ctx);

	fy_generic_builder_destroy(t->gb);
	fy_allocator_destroy(t->allocator);
	setup_transient();
}

static struct fyai_event_loop *loop(void)
{
	struct fyai_event_loop *el = fyai_ctx_loop(&test_ctx);

	FYAI_TCHECK(el);
	return el;
}

static void test_request_response(void)
{
	struct call_result cr = {};
	struct jsonrpc_request *req;
	struct peer p;

	peer_open(&p);
	req = jsonrpc_request_submit(p.conn, "ping", fy_map_empty, 1, false,
				    on_complete, &cr);
	FYAI_TCHECK(req);
	peer_send(&p, "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{\"value\":42}}");
	FYAI_TCHECK(!fyai_event_loop_run_until(loop(), &cr.done, TEST_BOUND_MS));

	FYAI_TCHECK(cr.ok);
	FYAI_TCHECK(fy_get(cr.result, "value", 0LL) == 42);
	jsonrpc_request_destroy(req);
	peer_close(&p);
	printf("ok - request completes with its matching response\n");
}

static void test_ignores_other_ids(void)
{
	struct call_result cr = {};
	struct jsonrpc_request *req;
	struct peer p;

	/* A notification (no id) and a mismatched-id response must be skipped;
	 * completion waits for the response whose id matches the request. */
	peer_open(&p);
	req = jsonrpc_request_submit(p.conn, "ping", fy_map_empty, 7, false,
				    on_complete, &cr);
	FYAI_TCHECK(req);
	peer_send(&p, "{\"jsonrpc\":\"2.0\",\"method\":\"note\",\"params\":{}}");
	peer_send(&p, "{\"jsonrpc\":\"2.0\",\"id\":3,\"result\":{\"value\":1}}");
	peer_send(&p, "{\"jsonrpc\":\"2.0\",\"id\":7,\"result\":{\"value\":9}}");
	FYAI_TCHECK(!fyai_event_loop_run_until(loop(), &cr.done, TEST_BOUND_MS));

	FYAI_TCHECK(cr.ok);
	FYAI_TCHECK(fy_get(cr.result, "value", 0LL) == 9);
	jsonrpc_request_destroy(req);
	peer_close(&p);
	printf("ok - mismatched ids and notifications are ignored\n");
}

static void test_error_response(void)
{
	struct call_result cr = {};
	struct jsonrpc_request *req;
	struct peer p;

	peer_open(&p);
	req = jsonrpc_request_submit(p.conn, "ping", fy_map_empty, 1, false,
				    on_complete, &cr);
	FYAI_TCHECK(req);
	peer_send(&p, "{\"jsonrpc\":\"2.0\",\"id\":1,\"error\":"
		     "{\"code\":-1,\"message\":\"nope\"}}");
	FYAI_TCHECK(!fyai_event_loop_run_until(loop(), &cr.done, TEST_BOUND_MS));

	FYAI_TCHECK(!cr.ok);
	jsonrpc_request_destroy(req);
	peer_close(&p);
	printf("ok - an error response fails the request\n");
}

static void test_notification(void)
{
	struct call_result cr = {};
	struct jsonrpc_request *req;
	struct peer p;

	/* A notification completes once written; no response is expected. */
	peer_open(&p);
	req = jsonrpc_request_submit(p.conn, "note", fy_map_empty, 0, true,
				    on_complete, &cr);
	FYAI_TCHECK(req);
	FYAI_TCHECK(!fyai_event_loop_run_until(loop(), &cr.done, TEST_BOUND_MS));

	FYAI_TCHECK(cr.ok);
	jsonrpc_request_destroy(req);
	peer_close(&p);
	printf("ok - a notification completes on write\n");
}

static void test_cancel(void)
{
	struct call_result cr = {};
	struct jsonrpc_request *req;
	struct peer p;

	peer_open(&p);
	req = jsonrpc_request_submit(p.conn, "ping", fy_map_empty, 1, false,
				    on_complete, &cr);
	FYAI_TCHECK(req);
	/* No response ever arrives; cancellation finishes it immediately. */
	FYAI_TCHECK(!strcmp(jsonrpc_request_state(req), "awaiting"));
	jsonrpc_request_cancel(req);
	FYAI_TCHECK(jsonrpc_request_done(req));
	FYAI_TCHECK(!strcmp(jsonrpc_request_state(req), "cancelled"));
	FYAI_TCHECK(cr.done);
	FYAI_TCHECK(!cr.ok);
	/* A final state has no way out. */
	jsonrpc_request_cancel(req);
	FYAI_TCHECK(!strcmp(jsonrpc_request_state(req), "cancelled"));
	jsonrpc_request_destroy(req);
	peer_close(&p);
	printf("ok - a pending request can be cancelled\n");
}


/* Record requests and notifications that the connection serves. */
struct served {
	volatile int requests;
	volatile int notifications;
	char method[64];
	long long arg;
	bool fail_next;
};

static fy_generic on_serve(struct jsonrpc_conn *conn, const char *method,
			   fy_generic params, fy_generic id, void *userdata,
			   fy_generic *errorp)
{
	struct served *sv = userdata;

	(void)conn;
	snprintf(sv->method, sizeof(sv->method), "%s", method ? method : "");
	sv->arg = fy_get(params, "n", 0LL);
	if (!fy_is_valid(id)) {
		sv->notifications++;
		return fy_invalid;
	}
	sv->requests++;
	if (sv->fail_next) {
		*errorp = fy_mapping(fyai_test_transient_of(&test_ctx)->gb,
				     "code", -32000LL, "message", "refused");
		return fy_invalid;
	}
	return fy_mapping(fyai_test_transient_of(&test_ctx)->gb, "echo", sv->arg);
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
static void test_cancel_notifies(void)
{
	struct call_result cr = {};
	struct jsonrpc_request *req;
	struct peer p;
	char line[512];

	peer_open(&p);
	jsonrpc_conn_cancel_notify(p.conn, true);
	req = jsonrpc_request_submit(p.conn, "tools/call", fy_map_empty, 1,
				     false, on_complete, &cr);
	FYAI_TCHECK(req);
	FYAI_TCHECK(!fyai_event_loop_run_until(loop(), NULL, 100));
	peer_recv(&p, line, sizeof(line));
	FYAI_TCHECK(strstr(line, "tools/call"));
	jsonrpc_request_cancel(req);
	FYAI_TCHECK(cr.done && !cr.ok);
	FYAI_TCHECK(!fyai_event_loop_run_until(loop(), NULL, 100));
	peer_recv(&p, line, sizeof(line));
	FYAI_TCHECK(strstr(line, "notifications/cancelled"));
	FYAI_TCHECK(strstr(line, "requestId"));
	FYAI_TCHECK(!strstr(line, "\"id\""));
	jsonrpc_request_destroy(req);
	peer_close(&p);
	printf("ok - a cancel sends notifications/cancelled when asked\n");
}

/* Notifications of a stream request go to its owner, others to serve. */
struct stream_seen {
	struct call_result cr;		/* first: on_complete takes it */
	volatile int owned;
	volatile int served;
};

static void on_stream_message(struct jsonrpc_request *req, fy_generic msg,
			      void *userdata)
{
	struct stream_seen *ss = userdata;

	(void)req;
	(void)msg;
	ss->owned++;
}

static fy_generic on_stream_serve(struct jsonrpc_conn *conn, const char *method,
				  fy_generic params, fy_generic id,
				  void *userdata, fy_generic *errorp)
{
	struct stream_seen *ss = userdata;

	(void)conn; (void)method; (void)params; (void)id; (void)errorp;
	ss->served++;
	return fy_invalid;
}

static void test_stream_routes(void)
{
	struct stream_seen ss = {};
	struct jsonrpc_request *req;
	struct peer p;

	peer_open(&p);
	FYAI_TCHECK(!jsonrpc_conn_serve(p.conn, on_stream_serve, &ss));
	req = jsonrpc_request_submit_stream(p.conn, "events/stream",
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
	FYAI_TCHECK(!fyai_event_loop_run_until(loop(), NULL, 300));
	FYAI_TCHECK(ss.owned == 2);
	FYAI_TCHECK(ss.served == 2);
	/* A stream request has no timeout and ends with its answer. */
	FYAI_TCHECK(!ss.cr.done);
	peer_send(&p, "{\"jsonrpc\":\"2.0\",\"id\":5,\"result\":{}}\n");
	FYAI_TCHECK(!fyai_event_loop_run_until(loop(), &ss.cr.done, TEST_BOUND_MS));
	FYAI_TCHECK(ss.cr.ok);
	jsonrpc_request_destroy(req);
	peer_close(&p);
	printf("ok - stream notifications go to the owner of the request\n");
}

/*
 * A stream that is cancelled completes once. A message that the peer sent
 * before, and the answer that it sends after, do not reach its owner.
 */
static void test_stream_cancel(void)
{
	struct stream_seen ss = {};
	struct jsonrpc_request *req;
	struct peer p;

	peer_open(&p);
	req = jsonrpc_request_submit_stream(p.conn, "events/stream",
					    fy_map_empty, 5, on_stream_message,
					    on_complete, &ss);
	FYAI_TCHECK(req);
	FYAI_TCHECK(!strcmp(jsonrpc_request_state(req), "awaiting"));
	peer_send(&p, "{\"jsonrpc\":\"2.0\",\"method\":\"n\",\"params\":"
		      "{\"progressToken\":5}}\n");
	jsonrpc_request_cancel(req);
	FYAI_TCHECK(!strcmp(jsonrpc_request_state(req), "cancelled"));
	FYAI_TCHECK(ss.cr.done && !ss.cr.ok);
	ss.cr.done = false;
	peer_send(&p, "{\"jsonrpc\":\"2.0\",\"id\":5,\"result\":{}}\n");
	FYAI_TCHECK(!fyai_event_loop_run_until(loop(), NULL, 300));
	FYAI_TCHECK(!ss.owned && !ss.cr.done);
	FYAI_TCHECK(!strcmp(jsonrpc_request_state(req), "cancelled"));
	jsonrpc_request_destroy(req);
	peer_close(&p);
	printf("ok - a cancelled stream completes once\n");
}

/* An HTTP server that answers each POST with a stream that it cuts. */
struct cut_server {
	int listener;
	int fd;
	int accepts;
	struct fyai_event_source *src;
};

static enum fyai_event_action cut_server_read(const struct fyai_event *ev)
{
	static const char reply[] =
		"HTTP/1.1 200 OK\r\n"
		"Content-Type: text/event-stream\r\n"
		"Connection: close\r\n\r\n"
		"id: cut-1\nretry: 60000\ndata:\n\n";
	struct cut_server *cs = ev->userdata;
	char buf[4096];

	/* The request is small and comes whole. */
	FYAI_TCHECK(read(cs->fd, buf, sizeof(buf)) > 0);
	FYAI_TCHECK(write(cs->fd, reply, sizeof(reply) - 1) ==
		    (ssize_t)sizeof(reply) - 1);
	fyai_event_source_remove(cs->src);
	cs->src = NULL;
	close(cs->fd);
	return FYAIEA_CONTINUE;
}

static enum fyai_event_action cut_server_accept(const struct fyai_event *ev)
{
	struct cut_server *cs = ev->userdata;

	cs->fd = accept(cs->listener, NULL, NULL);
	FYAI_TCHECK(cs->fd >= 0);
	cs->accepts++;
	FYAI_TCHECK(!fyai_event_add_fd(loop(), cs->fd, FYAIEV_READ,
				       cut_server_read, cs, &cs->src));
	return FYAIEA_CONTINUE;
}

/*
 * A cancel while a request waits to resume its stream ends it at once, and no
 * resume is sent.
 */
static void test_cancel_resume(void)
{
	struct cut_server cs = { .fd = -1 };
	struct sockaddr_in addr = { .sin_family = AF_INET };
	socklen_t len = sizeof(addr);
	struct fyai_event_source *src;
	struct call_result cr = {};
	struct jsonrpc_request *req;
	struct jsonrpc_conn *conn;
	char url[64];

	FYAI_TCHECK(curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK);
	cs.listener = socket(AF_INET, SOCK_STREAM, 0);
	FYAI_TCHECK(cs.listener >= 0);
	addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	FYAI_TCHECK(!bind(cs.listener, (struct sockaddr *)&addr, sizeof(addr)));
	FYAI_TCHECK(!listen(cs.listener, 2));
	FYAI_TCHECK(!getsockname(cs.listener, (struct sockaddr *)&addr, &len));
	snprintf(url, sizeof(url), "http://127.0.0.1:%u/",
		 (unsigned int)ntohs(addr.sin_port));
	FYAI_TCHECK(!fyai_event_add_fd(loop(), cs.listener, FYAIEV_READ,
				       cut_server_accept, &cs, &src));

	conn = jsonrpc_conn_http(fyai_jsonrpc_cfg(&test_ctx), test_ctx.link->pump, url, 0, "peer", NULL, NULL);
	FYAI_TCHECK(conn);
	jsonrpc_conn_resume(conn, true);
	req = jsonrpc_request_submit(conn, "call", fy_map_empty, 1, false,
				    on_complete, &cr);
	FYAI_TCHECK(req);
	FYAI_TCHECK(!fyai_event_loop_run_until(loop(), NULL, 300));
	FYAI_TCHECK(cs.accepts == 1);
	FYAI_TCHECK(!cr.done);
	FYAI_TCHECK(!strcmp(jsonrpc_request_state(req), "streaming"));

	jsonrpc_request_cancel(req);
	FYAI_TCHECK(cr.done && !cr.ok);
	FYAI_TCHECK(!strcmp(jsonrpc_request_state(req), "cancelled"));

	jsonrpc_request_destroy(req);
	jsonrpc_conn_destroy(conn);
	fyai_event_source_remove(src);
	close(cs.listener);
	fyai_curl_pump_release(test_ctx.link->pump);
	curl_global_cleanup();
	printf("ok - a cancel ends the wait of a resume\n");
}

static void test_serve_request(void)
{
	struct served sv = {};
	struct peer p;
	char line[512];

	peer_open(&p);
	FYAI_TCHECK(!jsonrpc_conn_serve(p.conn, on_serve, &sv));

	peer_send(&p, "{\"jsonrpc\":\"2.0\",\"id\":7,\"method\":\"ping\","
		      "\"params\":{\"n\":41}}");
	FYAI_TCHECK(!fyai_event_loop_run_until(loop(), NULL, 300));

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

static void test_serve_notification(void)
{
	struct served sv = {};
	struct peer p;

	peer_open(&p);
	FYAI_TCHECK(!jsonrpc_conn_serve(p.conn, on_serve, &sv));

	peer_send(&p, "{\"jsonrpc\":\"2.0\",\"method\":\"note\",\"params\":{\"n\":5}}");
	FYAI_TCHECK(!fyai_event_loop_run_until(loop(), NULL, 300));

	FYAI_TCHECK(sv.notifications == 1);
	FYAI_TCHECK(sv.requests == 0);
	FYAI_TCHECK(sv.arg == 5);
	peer_close(&p);
	printf("ok - an inbound notification is served without a reply\n");
}

static void test_serve_error(void)
{
	struct served sv = { .fail_next = true };
	struct peer p;
	char line[512];

	peer_open(&p);
	FYAI_TCHECK(!jsonrpc_conn_serve(p.conn, on_serve, &sv));
	peer_send(&p, "{\"jsonrpc\":\"2.0\",\"id\":9,\"method\":\"ping\"}");
	FYAI_TCHECK(!fyai_event_loop_run_until(loop(), NULL, 300));

	peer_recv(&p, line, sizeof(line));
	FYAI_TCHECK(strstr(line, "error"));
	FYAI_TCHECK(strstr(line, "refused"));
	FYAI_TCHECK(!strstr(line, "result"));
	peer_close(&p);
	printf("ok - a handler error becomes a JSON-RPC error response\n");
}

static void test_unserved_request_is_answered(void)
{
	struct peer p;
	char line[512];

	/* Reject a request when no handler is registered. */
	peer_open(&p);
	peer_send(&p, "{\"jsonrpc\":\"2.0\",\"method\":\"note\"}");
	peer_send(&p, "{\"jsonrpc\":\"2.0\",\"id\":3,\"method\":\"ping\"}");
	FYAI_TCHECK(!jsonrpc_conn_serve(p.conn, NULL, NULL));
	/* Arm the reader the way an outstanding call would. */
	{
		struct call_result cr = {};
		struct jsonrpc_request *req;

		req = jsonrpc_request_submit(p.conn, "probe", fy_map_empty, 1,
					     false, on_complete, &cr);
		FYAI_TCHECK(req);
		FYAI_TCHECK(!fyai_event_loop_run_until(loop(), NULL, 300));
		peer_recv(&p, line, sizeof(line));   /* our own probe */
		peer_recv(&p, line, sizeof(line));   /* the refusal */
		FYAI_TCHECK(strstr(line, "-32601"));
		jsonrpc_request_cancel(req);
		jsonrpc_request_destroy(req);
	}
	peer_close(&p);
	printf("ok - a request with no handler is refused, not dropped\n");
}

/* Deliver notifications while a request is pending. */
static void test_notification_during_request(void)
{
	struct call_result cr = {};
	struct served sv = {};
	struct jsonrpc_request *req;
	struct peer p;

	peer_open(&p);
	FYAI_TCHECK(!jsonrpc_conn_serve(p.conn, on_serve, &sv));
	req = jsonrpc_request_submit(p.conn, "run", fy_map_empty, 11, false,
				     on_complete, &cr);
	FYAI_TCHECK(req);

	peer_send(&p, "{\"jsonrpc\":\"2.0\",\"method\":\"progress\",\"params\":{\"n\":1}}");
	peer_send(&p, "{\"jsonrpc\":\"2.0\",\"method\":\"progress\",\"params\":{\"n\":2}}");
	peer_send(&p, "{\"jsonrpc\":\"2.0\",\"id\":11,\"result\":{\"done\":true}}");
	FYAI_TCHECK(!fyai_event_loop_run_until(loop(), &cr.done, TEST_BOUND_MS));

	FYAI_TCHECK(sv.notifications == 2);
	FYAI_TCHECK(sv.arg == 2);
	FYAI_TCHECK(cr.ok);
	jsonrpc_request_destroy(req);
	peer_close(&p);
	printf("ok - notifications arrive while a request is outstanding\n");
}


/* Ignore non-frame lines and continue to process valid frames. */
static void test_skips_non_frames(void)
{
	struct served sv = {};
	struct peer p;

	peer_open(&p);
	FYAI_TCHECK(!jsonrpc_conn_serve(p.conn, on_serve, &sv));

	peer_send(&p, "{\"jsonrpc\":\"2.0\",\"method\":\"note\",\"params\":{\"n\":1}}");
	peer_send(&p, "warning: something wrote to stdout");
	peer_send(&p, "");
	peer_send(&p, "   ");
	peer_send(&p, "{\"jsonrpc\":\"2.0\",\"method\":\"note\",\"params\":{\"n\":2}}");
	FYAI_TCHECK(!fyai_event_loop_run_until(loop(), NULL, 300));

	FYAI_TCHECK(sv.notifications == 2);
	FYAI_TCHECK(sv.arg == 2);
	peer_close(&p);
	printf("ok - a stray line is skipped, not fatal to the stream\n");
}

static void test_read_yields(void)
{
	struct served sv = {};
	struct peer p;
	char *line;
	size_t payload_len = 5000;
	int rc;

	peer_open(&p);
	FYAI_TCHECK(!jsonrpc_conn_serve(p.conn, on_serve, &sv));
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

	rc = fyai_event_loop_step(loop(), TEST_BOUND_MS);
	FYAI_TCHECK(rc >= 0);
	FYAI_TCHECK(sv.notifications == 0);
	rc = fyai_event_loop_step(loop(), TEST_BOUND_MS);
	FYAI_TCHECK(rc >= 0);
	FYAI_TCHECK(sv.notifications == 1);

	free(line);
	peer_close(&p);
	printf("ok - JSON-RPC reads yield between chunks\n");
}

static void test_malformed_frame_fails_pending(void)
{
	struct call_result cr = {};
	struct jsonrpc_request *req;
	struct peer p;

	/*
	 * A peer that writes a broken frame and then holds the connection
	 * open must not leave a request outstanding indefinitely: the request
	 * carries no timeout here, so the protocol failure is its only way
	 * out.
	 */
	peer_open(&p);
	req = jsonrpc_request_submit(p.conn, "ping", fy_map_empty, 1, false,
				     on_complete, &cr);
	FYAI_TCHECK(req);
	peer_send(&p, "{\"jsonrpc\":\"2.0\",\"id\":");
	FYAI_TCHECK(!fyai_event_loop_run_until(loop(), &cr.done, TEST_BOUND_MS));

	FYAI_TCHECK(cr.done);
	FYAI_TCHECK(!cr.ok);
	jsonrpc_request_destroy(req);
	peer_close(&p);
	printf("ok - an invalid frame settles the pending requests\n");
}

static void test_destroy_settles_pending(void)
{
	struct call_result cr = {};
	struct jsonrpc_request *req;
	struct peer p;

	/* Destroying the connection completes its remaining requests. */
	peer_open(&p);
	req = jsonrpc_request_submit(p.conn, "ping", fy_map_empty, 1, false,
				     on_complete, &cr);
	FYAI_TCHECK(req);
	jsonrpc_conn_destroy(p.conn);
	p.conn = NULL;

	FYAI_TCHECK(cr.done);
	FYAI_TCHECK(!cr.ok);
	jsonrpc_request_destroy(req);
	close(p.from_client);
	close(p.to_client);
	printf("ok - destruction settles an outstanding request\n");
}

static void test_closed_peer_is_no_error(void)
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
	peer_open(&p);
	close(p.from_client);
	p.from_client = -1;
	rc = jsonrpc_notify(p.conn, "tty/resize", fy_map_empty);
	FYAI_TCHECK(!rc);
	for (i = 0; i < 10 && !jsonrpc_conn_closed(p.conn); i++) {
		rc = fyai_event_loop_step(loop(), TEST_BOUND_MS);
		FYAI_TCHECK(rc >= 0);
	}
	FYAI_TCHECK(jsonrpc_conn_closed(p.conn));
	FYAI_TCHECK(!fyai_diag_got_error(test_cfg.diag));
	/* Nothing is left to wait for: a caller that flushes the connection
	 * before it exits must not wait for output that cannot be written. */
	FYAI_TCHECK(!jsonrpc_conn_has_output(p.conn));
	peer_close(&p);
	rc = sigaction(SIGPIPE, &old, NULL);
	FYAI_TCHECK(!rc);
	printf("ok - a write to a closed peer is no error\n");
}

struct frame_log {
	int count;
	char last[256];
};

static void on_frame(struct jsonrpc_conn *conn, fy_generic frame, void *data)
{
	struct frame_log *log = data;

	(void)conn;
	/* A frame with an ID and a method is not taken as a request. */
	FYAI_TCHECK(fy_get(frame, "id", 0LL) == 1);
	snprintf(log->last, sizeof(log->last), "%s",
		 fy_get(frame, "type", ""));
	log->count++;
}

static void test_frames(void)
{
	struct frame_log log = {};
	struct peer p;
	char buf[256];
	ssize_t n;
	int rc;

	/* Each object is a frame; none is answered or read as JSON-RPC. */
	peer_open(&p);
	rc = jsonrpc_conn_frames(p.conn, on_frame, &log);
	FYAI_TCHECK(!rc);
	peer_send(&p, "{\"type\":\"user\",\"id\":1,\"method\":\"x\"}");
	while (!log.count) {
		rc = fyai_event_loop_step(loop(), TEST_BOUND_MS);
		FYAI_TCHECK(rc > 0);
	}
	FYAI_TCHECK(!strcmp(log.last, "user"));
	rc = jsonrpc_conn_send_frame(p.conn, fy_mapping(fyai_test_transient_of(&test_ctx)->gb,
						"type", "result"));
	FYAI_TCHECK(!rc);
	while (jsonrpc_conn_has_output(p.conn)) {
		rc = fyai_event_loop_step(loop(), TEST_BOUND_MS);
		FYAI_TCHECK(rc > 0);
	}
	n = read(p.from_client, buf, sizeof(buf) - 1);
	FYAI_TCHECK(n > 0);
	buf[n] = '\0';
	FYAI_TCHECK(strstr(buf, "result") && buf[n - 1] == '\n');
	peer_close(&p);
	printf("ok - a frame connection passes objects both ways\n");
}

static void test_socket_frames(void)
{
	struct frame_log log = {};
	struct jsonrpc_conn *conn;
	int fd[2], rc;
	uid_t uid;
	char buf[256];
	ssize_t n;
	const char *request = "{\"type\":\"user\",\"id\":1}\n";

	FYAI_TCHECK(!socketpair(AF_UNIX, SOCK_STREAM, 0, fd));
	rc = fyai_host_peer_uid(fd[0], &uid);
	FYAI_TCHECK(rc == -ENOSYS || (!rc && uid == geteuid()));
	conn = jsonrpc_conn_socket(fyai_jsonrpc_cfg(&test_ctx), fd[0], 1, "socket", NULL);
	FYAI_TCHECK(conn);
	FYAI_TCHECK(!jsonrpc_conn_frames(conn, on_frame, &log));
	FYAI_TCHECK(write(fd[1], request, strlen(request)) == (ssize_t)strlen(request));
	while (!log.count) {
		rc = fyai_event_loop_step(loop(), TEST_BOUND_MS);
		FYAI_TCHECK(rc > 0);
	}
	FYAI_TCHECK(!strcmp(log.last, "user"));
	FYAI_TCHECK(!jsonrpc_conn_send_frame(conn, fy_mapping(fyai_test_transient_of(&test_ctx)->gb,
							   "type", "result")));
	while (jsonrpc_conn_has_output(conn)) {
		rc = fyai_event_loop_step(loop(), TEST_BOUND_MS);
		FYAI_TCHECK(rc > 0);
	}
	n = read(fd[1], buf, sizeof(buf) - 1);
	FYAI_TCHECK(n > 0);
	buf[n] = 0;
	FYAI_TCHECK(strstr(buf, "result") && buf[n - 1] == '\n');
	jsonrpc_conn_destroy(conn);
	close(fd[0]);
	close(fd[1]);
}

struct image_log {
	int count;
	size_t length;
	long long id;
};

static void on_image_frame(struct jsonrpc_conn *conn, fy_generic frame,
			   void *data)
{
	struct image_log *log = data;
	fy_generic text = fy_get(frame, "data", fy_invalid);

	(void)conn;
	log->length = strlen(fy_castp(&text, ""));
	log->id = fy_get(frame, "id", 0LL);
	log->count++;
}

static void image_pair(struct jsonrpc_conn *conn[2], int fd[2],
		       struct image_log log[2])
{
	int i;

	memset(log, 0, 2 * sizeof(*log));
	FYAI_TCHECK(!socketpair(AF_UNIX, SOCK_STREAM, 0, fd));
	for (i = 0; i < 2; i++) {
		conn[i] = jsonrpc_conn_socket(fyai_jsonrpc_cfg(&test_ctx), fd[i], 1, "image", NULL);
		FYAI_TCHECK(conn[i]);
		FYAI_TCHECK(!jsonrpc_conn_set_image(conn[i]));
		FYAI_TCHECK(!jsonrpc_conn_frames(conn[i], on_image_frame, &log[i]));
	}
}

static void test_image_frames(void)
{
	struct image_log log[2] = {};
	struct jsonrpc_conn *conn[2];
	struct fy_generic_builder *gb = fyai_test_transient_of(&test_ctx)->gb;
	size_t sizes[] = { 1, 5000, 300000 }, i;
	char *text;
	int fd[2], rc;

	if (getenv("FYAI_REMOTE_NO_IMAGE")) {
		printf("ok - no image mode here\n");
		return;
	}
	image_pair(conn, fd, log);
	for (i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
		text = malloc(sizes[i] + 1);
		FYAI_TCHECK(text);
		memset(text, 'x', sizes[i]);
		text[sizes[i]] = '\0';
		FYAI_TCHECK(!jsonrpc_conn_send_frame(conn[0], fy_mapping(gb,
			"type", "t", "id", (long long)i + 1, "data", (const char *)text)));
		while (log[1].count != (int)i + 1) {
			rc = fyai_event_loop_step(loop(), TEST_BOUND_MS);
			FYAI_TCHECK(rc > 0);
		}
		FYAI_TCHECK(log[1].length == sizes[i] && log[1].id == (long long)i + 1);
		free(text);
	}
	jsonrpc_conn_destroy(conn[0]);
	jsonrpc_conn_destroy(conn[1]);
	close(fd[0]);
	close(fd[1]);
	printf("ok - frames cross a connection as images\n");
}

/* A peer that sends a damaged image or a wrong length ends the connection. */
static void test_image_damaged(void)
{
	struct image_log log[2] = {};
	struct jsonrpc_conn *conn[2];
	struct fy_generic_builder *gb = fyai_test_transient_of(&test_ctx)->gb;
	unsigned char *image, *frame;
	size_t size, i, bad = 0;
	uint64_t len;
	int fd[2], rc;

	if (getenv("FYAI_REMOTE_NO_IMAGE")) {
		printf("ok - no image mode here\n");
		return;
	}
	image = jsonrpc_image_encode(NULL, fy_mapping(gb, "type", "t", "id", 1LL,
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
		image_pair(conn, fd, log);
		FYAI_TCHECK(write(fd[1], frame, sizeof(len) + size) ==
			    (ssize_t)(sizeof(len) + size));
		/* The frame is read, or refused and the connection ends. */
		while (!log[0].count && !jsonrpc_conn_closed(conn[0])) {
			rc = fyai_event_loop_step(loop(), TEST_BOUND_MS);
			FYAI_TCHECK(rc > 0);
		}
		bad += !log[0].count;
		jsonrpc_conn_destroy(conn[0]);
		jsonrpc_conn_destroy(conn[1]);
		close(fd[0]);
		close(fd[1]);
	}
	FYAI_TCHECK(bad > 0);
	/* a length that is no image */
	len = ~(uint64_t)0;
	image_pair(conn, fd, log);
	FYAI_TCHECK(write(fd[1], &len, sizeof(len)) == (ssize_t)sizeof(len));
	while (!jsonrpc_conn_closed(conn[0])) {
		rc = fyai_event_loop_step(loop(), TEST_BOUND_MS);
		FYAI_TCHECK(rc > 0);
	}
	FYAI_TCHECK(jsonrpc_conn_closed(conn[0]) && !log[0].count);
	jsonrpc_conn_destroy(conn[0]);
	jsonrpc_conn_destroy(conn[1]);
	close(fd[0]);
	close(fd[1]);
	free(frame);
	jsonrpc_image_free(image);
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

static void test_tunnel_request(void)
{
	struct tunnel_log log = {};
	struct call_result cr = {};
	struct jsonrpc_request *req;
	struct jsonrpc_conn *conn;

	/* The owner carries the request and hands back the response. */
	conn = jsonrpc_conn_tunnel(fyai_jsonrpc_cfg(&test_ctx), 1, "tunnel", NULL, tunnel_send,
				   &log);
	FYAI_TCHECK(conn);
	req = jsonrpc_request_submit(conn, "tools/list", fy_map_empty, 5, false,
				     on_complete, &cr);
	FYAI_TCHECK(req);
	FYAI_TCHECK(log.count == 1 && log.id == 5);
	FYAI_TCHECK(!strcmp(log.method, "tools/list"));
	FYAI_TCHECK(!cr.done);
	jsonrpc_conn_tunnel_receive(conn, fy_mapping(fyai_test_transient_of(&test_ctx)->gb,
		"jsonrpc", "2.0", "id", 5LL,
		"result", fy_mapping(fyai_test_transient_of(&test_ctx)->gb, "value", 7LL)));
	FYAI_TCHECK(cr.done && cr.ok);
	FYAI_TCHECK(fy_get(cr.result, "value", 0LL) == 7);
	jsonrpc_request_destroy(req);
	jsonrpc_conn_destroy(conn);
	printf("ok - a tunnel completes a request with its response\n");
}

/* A result and error data last as long as their request. */
static void test_values_outlive_transient(void)
{
	struct call_result ok = {}, failed = {};
	struct jsonrpc_request *req_ok, *req_failed;
	fy_generic data;
	struct peer p;

	peer_open(&p);
	req_ok = jsonrpc_request_submit(p.conn, "ping", fy_map_empty, 1, false,
					on_complete, &ok);
	req_failed = jsonrpc_request_submit(p.conn, "ping", fy_map_empty, 2,
					    false, on_complete, &failed);
	FYAI_TCHECK(req_ok && req_failed);
	jsonrpc_request_quiet(req_failed);
	peer_send(&p, "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":"
		  "{\"text\":\"a result that is not stored inline\"}}");
	peer_send(&p, "{\"jsonrpc\":\"2.0\",\"id\":2,\"error\":"
		  "{\"code\":-1,\"data\":"
		  "{\"text\":\"error data that is not stored inline\"}}}");
	FYAI_TCHECK(!fyai_event_loop_run_until(loop(), &ok.done,
					       TEST_BOUND_MS));
	FYAI_TCHECK(!fyai_event_loop_run_until(loop(), &failed.done,
					       TEST_BOUND_MS));

	renew_transient();

	FYAI_TCHECK(!strcmp(fy_get(jsonrpc_request_result(req_ok), "text", ""),
			    "a result that is not stored inline"));
	data = jsonrpc_request_error_data(req_failed);
	FYAI_TCHECK(!strcmp(fy_get(data, "text", ""),
			    "error data that is not stored inline"));
	jsonrpc_request_destroy(req_ok);
	jsonrpc_request_destroy(req_failed);
	peer_close(&p);
	printf("ok - results and error data belong to their request\n");
}

static void on_complete_builder(struct jsonrpc_request *req, void *userdata)
{
	FYAI_TCHECK(fyai_test_transient_of(&test_ctx)->gb);
	on_complete(req, userdata);
}

/* A completion that comes outside a turn finds the builder of a turn. */
static void test_completion_has_turn_builder(void)
{
	struct call_result cr = {};
	struct jsonrpc_request *req;
	struct peer p;

	peer_open(&p);
	req = jsonrpc_request_submit(p.conn, "ping", fy_map_empty, 1, false,
				     on_complete_builder, &cr);
	FYAI_TCHECK(req);
	/* The turn ends while the request waits. */
	fyai_transient_cleanup(fyai_test_transient_of(&test_ctx));
	peer_send(&p, "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{}}");
	FYAI_TCHECK(!fyai_event_loop_run_until(loop(), &cr.done, TEST_BOUND_MS));
	FYAI_TCHECK(cr.ok);
	jsonrpc_request_destroy(req);
	peer_close(&p);
	printf("ok - a completion finds the builder of a turn\n");
}

static void test_tunnel_notification(void)
{
	struct tunnel_log log = {};
	struct call_result cr = {};
	struct jsonrpc_request *req;
	struct jsonrpc_conn *conn;

	/* A notification completes after its submit returns. */
	conn = jsonrpc_conn_tunnel(fyai_jsonrpc_cfg(&test_ctx), 1, "tunnel", NULL, tunnel_send,
				   &log);
	FYAI_TCHECK(conn);
	req = jsonrpc_request_submit(conn, "notifications/initialized",
				     fy_map_empty, 0, true, on_complete, &cr);
	FYAI_TCHECK(req);
	FYAI_TCHECK(log.count == 1 && log.id == -1);
	FYAI_TCHECK(!cr.done);
	FYAI_TCHECK(!fyai_event_loop_run_until(loop(), &cr.done, TEST_BOUND_MS));
	FYAI_TCHECK(cr.ok);
	jsonrpc_request_destroy(req);
	jsonrpc_conn_destroy(conn);
	printf("ok - a tunnel notification completes after its submit\n");
}

static void test_tunnel_close_settles(void)
{
	struct tunnel_log log = {};
	struct call_result cr = {};
	struct jsonrpc_request *req;
	struct jsonrpc_conn *conn;

	/* A tunnel whose peer is gone fails what waits for it. */
	conn = jsonrpc_conn_tunnel(fyai_jsonrpc_cfg(&test_ctx), 0, "tunnel", NULL, tunnel_send,
				   &log);
	FYAI_TCHECK(conn);
	req = jsonrpc_request_submit(conn, "tools/call", fy_map_empty, 2, false,
				     on_complete, &cr);
	FYAI_TCHECK(req);
	jsonrpc_conn_tunnel_close(conn, "is gone");
	FYAI_TCHECK(cr.done && !cr.ok);
	FYAI_TCHECK(!jsonrpc_request_submit(conn, "x", fy_map_empty, 3, false,
					    on_complete, &cr));
	jsonrpc_request_destroy(req);
	jsonrpc_conn_destroy(conn);
	printf("ok - closing a tunnel settles its requests\n");
}

/* Run one test with an isolated diagnostic context. */
static int jsonrpc_run(void (*testfn)(void))
{
	int rc;

	rc = fyai_test_diag_setup(&test_cfg);
	FYAI_TCHECK(!rc);
	setup_builders();

	testfn();

	fyai_diag_drain(test_cfg.diag);
	fyai_test_diag_cleanup(&test_cfg);
	fyai_event_pool_drain(fyai_test_loop_of(&test_ctx));
	return 0;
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
