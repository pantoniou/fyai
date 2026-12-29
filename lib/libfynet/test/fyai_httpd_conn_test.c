/*
 * fyai_httpd_conn_test.c - the connections, limits and WebSocket of the server
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#include <stdio.h>

#include "libfydiag.h"
#include "fyai_httpd.h"
#include "fyai_loop.h"
#include "fyai_tls.h"
#include "fyai_ws.h"

#include "fyai_test_registry.h"
#include "fyai_test_scratch.h"
#include "fynet_peer.h"
#include "fynet_test.h"

FYAI_TEST_ENTRY(httpdconn, options_and_listeners, httpdconn_listeners)
FYAI_TEST_ENTRY(httpdconn, connection_facts, httpdconn_facts)
FYAI_TEST_ENTRY(httpdconn, time_limit_and_hold, httpdconn_deadline)
FYAI_TEST_ENTRY(httpdconn, refused_upgrades, httpdconn_upgrades)
FYAI_TEST_ENTRY(httpdconn, websocket_control_frames, httpdconn_ws_control)
FYAI_TEST_ENTRY(httpdconn, output_limit, httpdconn_output_limit)
FYAI_TEST_ENTRY(httpdconn, bad_bodies, httpdconn_bad_bodies)
FYAI_TEST_ENTRY(httpdconn, stop_keeps_one, httpdconn_stop)
FYAI_TEST_ENTRY(httpdconn, tls, httpdconn_tls)

struct srv {
	struct fynet_test ft;
	struct fyai_event_loop *el;
	struct fyai_httpd *h;
	char bound[64];
	struct fyai_httpd_conn *conn;	/* the last one with a request */
	int requests, closed, messages, drains;
	char log[2048];
};

static const char upgrade_head[] =
	"GET /ws HTTP/1.1\r\nHost: h\r\nUpgrade: websocket\r\n"
	"Connection: Upgrade\r\nSec-WebSocket-Version: 13\r\n"
	"Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n\r\n";

static void on_request(void *data, struct fyai_httpd_conn *c,
		       const struct fyai_http_request *req)
{
	struct srv *s = data;
	char extra[1500];
	char body[64];

	s->requests++;
	s->conn = c;
	if (!strcmp(req->target, "/ws")) {
		if (!fyai_httpd_ws_check(c, req))
			FYAI_TCHECK(!fyai_httpd_ws_accept(c, req));
		return;
	}
	if (!strcmp(req->target, "/hold")) {
		fyai_httpd_conn_hold(c);
		return;
	}
	if (!strcmp(req->target, "/odd")) {
		fyai_httpd_respond(c, 599, NULL, NULL, "x", 1);
		/* The connection takes nothing after its answer. */
		FYAI_TCHECK(fyai_httpd_conn_write(c, "y", 1) < 0);
		fyai_httpd_respond(c, 200, NULL, NULL, "z", 1);
		return;
	}
	if (!strcmp(req->target, "/huge-head")) {
		memset(extra, 'a', sizeof(extra));
		extra[sizeof(extra) - 1] = '\0';
		fyai_httpd_respond(c, 200, NULL, extra, NULL, 0);
		return;
	}
	if (!strcmp(req->target, "/body")) {
		snprintf(body, sizeof(body), "%zu:%.40s", req->body_len,
			 req->body);
		fyai_httpd_respond(c, 200, NULL, NULL, body, strlen(body));
		return;
	}
	fyai_httpd_respond(c, 404, "no such path", NULL, NULL, 0);
}

static void on_message(void *data, struct fyai_httpd_conn *c,
		       const struct fyai_ws_message *msg)
{
	struct srv *s = data;

	(void)c;
	(void)msg;
	s->messages++;
}

static void on_drain(void *data, struct fyai_httpd_conn *c)
{
	struct srv *s = data;

	(void)c;
	s->drains++;
}

static void on_closed(void *data, struct fyai_httpd_conn *c)
{
	struct srv *s = data;

	s->closed++;
	if (s->conn == c)
		s->conn = NULL;
}

static void on_log(void *data, const char *line)
{
	struct srv *s = data;
	size_t len = strlen(s->log);

	snprintf(s->log + len, sizeof(s->log) - len, "%s\n", line);
}

static void srv_start(struct srv *s, const struct fyai_httpd_opts *o,
		      SSL_CTX *tls)
{
	struct fyai_httpd_ops ops = { .request = on_request,
		.ws_message = on_message, .ws_drain = on_drain,
		.closed = on_closed, .log = on_log, .data = s };
	struct fyai_httpd_opts opts = *o;

	s->el = fyai_loop_get(s->ft.loop);
	FYAI_TCHECK(s->el);
	opts.loop = s->el;
	s->h = fyai_httpd_new(s->ft.diag, &opts, &ops);
	FYAI_TCHECK(s->h);
	FYAI_TCHECK(!fyai_httpd_listen(s->h, "127.0.0.1:0", tls, s->bound,
				       sizeof(s->bound)));
}

static struct fyai_httpd_opts default_opts(void)
{
	struct fyai_httpd_opts o = { .max_conns = 8, .max_message = 4096,
				     .max_output = 4096 };

	return o;
}

static void srv_setup(struct srv *s)
{
	memset(s, 0, sizeof(*s));
	fynet_block_sigpipe();
	fynet_test_setup(&s->ft);
}

static void srv_teardown(struct srv *s)
{
	fyai_httpd_close(s->h);
	fyai_diag_drain(s->ft.diag);
	fynet_test_teardown(&s->ft);
}

/* Send @request on a new connection and collect all of the answer. */
static void exchange(struct srv *s, const char *request, struct fynet_got *got)
{
	int fd = fynet_peer_connect(s->bound);

	memset(got, 0, sizeof(*got));
	fynet_peer_text(fd, request);
	FYNET_PUMP_UNTIL(s->el, fd, got, got->eof);
	close(fd);
}

/* A connection that the server has upgraded. */
static int ws_open(struct srv *s, struct fynet_got *got)
{
	int fd = fynet_peer_connect(s->bound);

	memset(got, 0, sizeof(*got));
	fynet_peer_text(fd, upgrade_head);
	FYNET_PUMP_UNTIL(s->el, fd, got, strstr(got->data, "\r\n\r\n"));
	FYAI_TCHECK(!strncmp(got->data, "HTTP/1.1 101", 12));
	got->len = 0;
	got->data[0] = '\0';
	return fd;
}

/* One masked frame of a client. */
static void ws_put(int fd, int opcode, const void *data, size_t n)
{
	static const unsigned char key[4] = { 1, 2, 3, 4 };
	unsigned char frame[FYAI_WS_HEADER_MAX + 256];

	FYAI_TCHECK(n <= 256);
	fynet_peer_send(fd, frame,
			fyai_ws_encode(frame, opcode, data, n, key));
}

int httpdconn_listeners(void)
{
	struct fyai_httpd_opts o = default_opts();
	struct fyai_httpd_ops ops = { .request = on_request };
	struct srv s;
	struct fynet_got got;
	char bound[64];
	int fd;

	srv_setup(&s);
	/* A server needs a loop. */
	FYAI_TCHECK(!fyai_httpd_new(s.ft.diag, &o, &ops));
	fyai_httpd_close(NULL);
	srv_start(&s, &o, NULL);
	FYAI_TCHECK(fyai_httpd_listen(s.h, "not-an-address", NULL, bound,
				      sizeof(bound)) < 0);
	FYAI_TCHECK(fyai_httpd_listen(s.h, s.bound, NULL, bound,
				      sizeof(bound)) < 0);

	/* A listener of the caller, served as the server's own. */
	fd = fyai_net_listen(s.ft.diag, "127.0.0.1:0", bound, sizeof(bound));
	FYAI_TCHECK(fd >= 0);
	FYAI_TCHECK(!fyai_httpd_adopt(s.h, fd, NULL));
	snprintf(s.bound, sizeof(s.bound), "%s", bound);
	exchange(&s, "GET /odd HTTP/1.1\r\nHost: h\r\n\r\n", &got);
	FYAI_TCHECK(!strncmp(got.data, "HTTP/1.1 599 Error\r\n", 20));
	FYAI_TCHECK(strstr(got.data, "Content-Length: 1\r\n"));
	FYAI_TCHECK(strstr(got.data, "\r\n\r\nx"));
	FYAI_TCHECK(!strstr(got.data, "200 OK"));

	/* A head that does not fit ends the connection with no answer. */
	exchange(&s, "GET /huge-head HTTP/1.1\r\nHost: h\r\n\r\n", &got);
	FYAI_TCHECK(!got.len);

	/* A head that is not HTTP is refused and logged. */
	exchange(&s, "nonsense\r\n\r\n", &got);
	FYAI_TCHECK(!strncmp(got.data, "HTTP/1.1 400 ", 13));
	FYAI_TCHECK(strstr(s.log, "refused: 400 bad request"));

	/* Bytes after the head of a server that takes no body. */
	exchange(&s, "GET /odd HTTP/1.1\r\nHost: h\r\n\r\nmore", &got);
	FYAI_TCHECK(!strncmp(got.data, "HTTP/1.1 400 ", 13));
	FYAI_TCHECK(strstr(s.log, "bytes after the head"));
	srv_teardown(&s);
	return 0;
}

int httpdconn_facts(void)
{
	struct fyai_httpd_opts o = default_opts();
	struct fynet_got got = { 0 };
	struct srv s;
	int fd, mark = 7, second;
	struct fynet_got over;

	o.max_conns = 1;
	srv_setup(&s);
	srv_start(&s, &o, NULL);
	fd = fynet_peer_connect(s.bound);
	fynet_peer_text(fd, "GET /hold HTTP/1.1\r\nHost: h\r\n\r\n");
	FYNET_PUMP_UNTIL(s.el, fd, &got, s.conn);
	FYAI_TCHECK(!fyai_httpd_conn_user(s.conn));
	fyai_httpd_conn_set_user(s.conn, &mark);
	FYAI_TCHECK(fyai_httpd_conn_user(s.conn) == &mark);
	FYAI_TCHECK(!strncmp(fyai_httpd_conn_peer(s.conn), "127.0.0.1:", 10));
	FYAI_TCHECK(!fyai_httpd_conn_tls(s.conn));
	FYAI_TCHECK(!fyai_httpd_ws_pending(s.conn));

	/* A connection over the limit is closed at once. */
	{
		memset(&over, 0, sizeof(over));

		second = fynet_peer_connect(s.bound);
		FYNET_PUMP_UNTIL(s.el, second, &over, over.eof);
		FYAI_TCHECK(!over.len && !s.closed);
		close(second);
	}

	/* The handler answers later, in pieces, and ends the request. */
	FYAI_TCHECK(!fyai_httpd_conn_write(s.conn, "part one,", 9));
	FYAI_TCHECK(!fyai_httpd_conn_write(s.conn, "part two", 8));
	fyai_httpd_conn_done(s.conn, true);
	FYNET_PUMP_UNTIL(s.el, fd, &got, got.eof);
	FYAI_TCHECK(!strcmp(got.data, "part one,part two"));
	FYAI_TCHECK(s.closed == 1);
	close(fd);

	/* A kill ends a held connection now. */
	memset(&got, 0, sizeof(got));
	fd = fynet_peer_connect(s.bound);
	fynet_peer_text(fd, "GET /hold HTTP/1.1\r\nHost: h\r\n\r\n");
	FYNET_PUMP_UNTIL(s.el, fd, &got, s.conn);
	fyai_httpd_kill(s.conn);
	FYNET_PUMP_UNTIL(s.el, fd, &got, got.eof);
	FYAI_TCHECK(!got.len && s.closed == 2);
	close(fd);
	srv_teardown(&s);
	return 0;
}

int httpdconn_deadline(void)
{
	struct fyai_httpd_opts o = default_opts();
	struct fynet_got got = { 0 }, idle = { 0 };
	struct srv s;
	int held, silent;

	o.head_ms = 100;
	srv_setup(&s);
	srv_start(&s, &o, NULL);
	held = fynet_peer_connect(s.bound);
	fynet_peer_text(held, "GET /hold HTTP/1.1\r\nHost: h\r\n\r\n");
	FYNET_PUMP_UNTIL(s.el, held, &got, s.requests == 1);
	/*
	 * A connection that came later and sends nothing is dropped after its
	 * time. The held one is older, so its limit would have passed too.
	 */
	silent = fynet_peer_connect(s.bound);
	FYNET_PUMP_UNTIL(s.el, silent, &idle, idle.eof);
	FYAI_TCHECK(!idle.len);
	FYAI_TCHECK(strstr(s.log, "no request in time"));
	FYAI_TCHECK(s.closed == 1 && s.conn);
	fyai_httpd_respond(s.conn, 200, NULL, NULL, "late", 4);
	FYNET_PUMP_UNTIL(s.el, held, &got, got.eof);
	FYAI_TCHECK(strstr(got.data, "\r\n\r\nlate"));
	close(held);
	close(silent);
	srv_teardown(&s);
	return 0;
}

int httpdconn_upgrades(void)
{
	const struct {
		const char *headers, *status, *why;
	} bad[] = {
		{ "", "HTTP/1.1 426 ", "not an upgrade" },
		{ "Upgrade: websocket\r\nConnection: Upgrade\r\n"
		  "Sec-WebSocket-Version: 8\r\n",
		  "HTTP/1.1 426 ", "WebSocket version" },
		{ "Upgrade: websocket\r\nConnection: Upgrade\r\n"
		  "Sec-WebSocket-Version: 13\r\n",
		  "HTTP/1.1 400 ", "no Sec-WebSocket-Key" },
		{ "Upgrade: websocket\r\nConnection: Upgrade\r\n"
		  "Sec-WebSocket-Version: 13\r\nSec-WebSocket-Key: short\r\n",
		  "HTTP/1.1 400 ", "bad Sec-WebSocket-Key" },
	};
	struct fyai_httpd_opts o = default_opts();
	struct fynet_got got;
	struct srv s;
	char request[512];
	size_t i;

	srv_setup(&s);
	srv_start(&s, &o, NULL);
	for (i = 0; i < sizeof(bad) / sizeof(*bad); i++) {
		snprintf(request, sizeof(request),
			 "GET /ws HTTP/1.1\r\nHost: h\r\n%s\r\n",
			 bad[i].headers);
		exchange(&s, request, &got);
		FYAI_TCHECK(!strncmp(got.data, bad[i].status,
				     strlen(bad[i].status)));
		FYAI_TCHECK(strstr(s.log, bad[i].why));
	}
	FYAI_TCHECK(s.closed == 4);
	srv_teardown(&s);
	return 0;
}

int httpdconn_ws_control(void)
{
	static const unsigned char pong[] = { 0x8a, 2, 'h', 'i' };
	static const unsigned char normal[] = { 0x88, 2, 0x03, 0xe8 };
	static const unsigned char going[] = { 0x88, 2, 0x03, 0xe9 };
	static const unsigned char protocol[] = { 0x88, 2, 0x03, 0xea };
	static const unsigned char unmasked[] = { 0x81, 1, 'x' };
	struct fyai_httpd_opts o = default_opts();
	struct fynet_got got;
	struct srv s;
	int fd;

	srv_setup(&s);
	srv_start(&s, &o, NULL);

	/* A ping is answered with its payload; a pong is taken in silence. */
	fd = ws_open(&s, &got);
	ws_put(fd, FYAI_WS_PONG, "no", 2);
	ws_put(fd, FYAI_WS_PING, "hi", 2);
	FYNET_PUMP_UNTIL(s.el, fd, &got, got.len >= sizeof(pong));
	FYAI_TCHECK(got.len == sizeof(pong) &&
		    !memcmp(got.data, pong, sizeof(pong)));
	ws_put(fd, FYAI_WS_TEXT, "a", 1);
	ws_put(fd, FYAI_WS_BINARY, "b", 1);
	FYNET_PUMP_UNTIL(s.el, fd, &got, s.messages == 2);
	FYAI_TCHECK(s.drains > 0);

	/* A close with no status is answered with the normal close. */
	got.len = 0;
	ws_put(fd, FYAI_WS_CLOSE, "", 0);
	FYNET_PUMP_UNTIL(s.el, fd, &got, got.eof);
	FYAI_TCHECK(got.len == 4 && !memcmp(got.data, normal, 4));
	close(fd);

	/* The status of the client comes back. */
	fd = ws_open(&s, &got);
	ws_put(fd, FYAI_WS_CLOSE, "\x03\xe9", 2);
	FYNET_PUMP_UNTIL(s.el, fd, &got, got.eof);
	FYAI_TCHECK(got.len == 4 && !memcmp(got.data, going, 4));
	close(fd);

	/* A frame that is not valid is a protocol error. */
	fd = ws_open(&s, &got);
	fynet_peer_send(fd, unmasked, sizeof(unmasked));
	FYNET_PUMP_UNTIL(s.el, fd, &got, got.eof);
	FYAI_TCHECK(got.len == 4 && !memcmp(got.data, protocol, 4));
	close(fd);

	/* The server closes; its queue shows what waits. */
	fd = ws_open(&s, &got);
	FYAI_TCHECK(s.conn);
	fyai_httpd_ws_close(s.conn, 1001);
	FYAI_TCHECK(fyai_httpd_ws_pending(s.conn) == 4);
	fyai_httpd_ws_close(s.conn, 1000);
	FYAI_TCHECK(fyai_httpd_ws_pending(s.conn) == 4);
	FYNET_PUMP_UNTIL(s.el, fd, &got, got.eof);
	FYAI_TCHECK(got.len == 4 && !memcmp(got.data, going, 4));
	close(fd);
	FYAI_TCHECK(s.closed == 4);
	srv_teardown(&s);
	return 0;
}

int httpdconn_output_limit(void)
{
	struct fyai_httpd_opts o = default_opts();
	struct fynet_got got = { 0 };
	struct srv s;
	char big[64] = { 0 };
	int fd;
	char over[65];

	o.max_output = 64;
	srv_setup(&s);
	srv_start(&s, &o, NULL);
	fd = fynet_peer_connect(s.bound);
	fynet_peer_text(fd, "GET /hold HTTP/1.1\r\nHost: h\r\n\r\n");
	FYNET_PUMP_UNTIL(s.el, fd, &got, s.conn);
	{
		memset(over, 0, sizeof(over));

		FYAI_TCHECK(fyai_httpd_conn_write(s.conn, over,
						  sizeof(over)) < 0);
	}
	FYAI_TCHECK(strstr(s.log, "holds too much output"));
	FYAI_TCHECK(s.closed == 1);
	FYNET_PUMP_UNTIL(s.el, fd, &got, got.eof);
	close(fd);

	/* A frame over the limit is refused and the connection stays. */
	fd = ws_open(&s, &got);
	FYAI_TCHECK(fyai_httpd_ws_send(s.conn, FYAI_WS_BINARY, big, 65) < 0);
	FYAI_TCHECK(!fyai_httpd_ws_pending(s.conn));
	FYAI_TCHECK(!fyai_httpd_ws_send(s.conn, FYAI_WS_BINARY, big, 62));
	FYAI_TCHECK(fyai_httpd_ws_pending(s.conn) == 64);
	/* With no room for the close frame the connection just ends. */
	fyai_httpd_ws_close(s.conn, 1000);
	FYAI_TCHECK(s.closed == 2);
	FYNET_PUMP_UNTIL(s.el, fd, &got, got.eof);
	close(fd);
	srv_teardown(&s);
	return 0;
}

int httpdconn_bad_bodies(void)
{
	const struct {
		const char *request, *answer;
	} cases[] = {
		{ "Transfer-Encoding: gzip\r\n\r\n", "HTTP/1.1 400 " },
		{ "Transfer-Encoding: chunked\r\n\r\nzz\r\n", "HTTP/1.1 400 " },
		{ "Transfer-Encoding: chunked\r\n\r\n11\r\n", "HTTP/1.1 413 " },
		{ "Transfer-Encoding: chunked\r\n\r\n9\r\n123456789\r\n8\r\n",
		  "HTTP/1.1 413 " },
		{ "Content-Length: 1x\r\n\r\n", "HTTP/1.1 400 " },
		{ "Content-Length: 17\r\n\r\n", "HTTP/1.1 413 " },
		{ "Transfer-Encoding: chunked\r\n\r\n"
		  "3\r\nabc\r\n2\r\nde\r\n0\r\nX-Trailer: 1\r\n\r\n",
		  "HTTP/1.1 200 " },
	};
	struct fyai_httpd_opts o = default_opts();
	struct fynet_got got = { 0 };
	struct srv s;
	char request[512];
	size_t i;
	int fd;

	o.max_body = 16;
	srv_setup(&s);
	srv_start(&s, &o, NULL);
	for (i = 0; i < sizeof(cases) / sizeof(*cases); i++) {
		snprintf(request, sizeof(request),
			 "POST /body HTTP/1.1\r\nHost: h\r\n%s",
			 cases[i].request);
		exchange(&s, request, &got);
		FYAI_TCHECK(!strncmp(got.data, cases[i].answer,
				     strlen(cases[i].answer)));
	}
	FYAI_TCHECK(strstr(got.data, "\r\n\r\n5:abcde"));
	FYAI_TCHECK(s.requests == 1);

	/* A chunked body that comes in parts waits for its end. */
	memset(&got, 0, sizeof(got));
	fd = fynet_peer_connect(s.bound);
	fynet_peer_text(fd, "POST /body HTTP/1.1\r\nHost: h\r\n"
			"Transfer-Encoding: chunked\r\n"
			"Expect: 100-continue\r\n\r\n");
	FYNET_PUMP_UNTIL(s.el, fd, &got, strstr(got.data, "100 Continue"));
	fynet_peer_text(fd, "3\r\nab");
	fynet_peer_text(fd, "c\r\n0\r\n");
	fynet_peer_text(fd, "\r\n");
	FYNET_PUMP_UNTIL(s.el, fd, &got, got.eof);
	FYAI_TCHECK(strstr(got.data, "\r\n\r\n3:abc"));
	close(fd);
	srv_teardown(&s);
	return 0;
}

int httpdconn_stop(void)
{
	struct fyai_httpd_opts o = default_opts();
	struct fynet_got ga = { 0 }, gb = { 0 };
	struct fyai_httpd_conn *keep;
	struct sockaddr_in sa = { .sin_family = AF_INET };
	struct srv s;
	int a, b, fd;

	srv_setup(&s);
	srv_start(&s, &o, NULL);
	a = fynet_peer_connect(s.bound);
	fynet_peer_text(a, "GET /hold HTTP/1.1\r\nHost: h\r\n\r\n");
	FYNET_PUMP_UNTIL(s.el, a, &ga, s.requests == 1);
	b = fynet_peer_connect(s.bound);
	fynet_peer_text(b, "GET /hold HTTP/1.1\r\nHost: h\r\n\r\n");
	FYNET_PUMP_UNTIL(s.el, b, &gb, s.requests == 2);
	keep = s.conn;

	fyai_httpd_stop(s.h, keep);
	FYAI_TCHECK(s.closed == 1);
	FYNET_PUMP_UNTIL(s.el, a, &ga, ga.eof);
	/* Nothing listens any more. */
	sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	sa.sin_port = htons((unsigned short)atoi(strrchr(s.bound, ':') + 1));
	fd = socket(AF_INET, SOCK_STREAM, 0);
	FYAI_TCHECK(fd >= 0);
	FYAI_TCHECK(connect(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0);
	close(fd);
	/* The one that was kept can still be answered. */
	fyai_httpd_respond(keep, 200, NULL, NULL, "kept", 4);
	/* A close sends the answer that waits, and ends the rest. */
	fyai_httpd_close(s.h);
	s.h = NULL;
	FYAI_TCHECK(s.closed == 2);
	FYNET_PUMP_UNTIL(s.el, b, &gb, gb.eof);
	FYAI_TCHECK(strstr(gb.data, "\r\n\r\nkept"));
	close(a);
	close(b);
	srv_teardown(&s);
	return 0;
}

int httpdconn_tls(void)
{
	struct fyai_httpd_opts o = default_opts();
	char fp[FYAI_TLS_FP_SIZE], path[512], reply[512];
	struct fynet_got got = { 0 };
	struct fyai_netio io;
	struct srv s;
	SSL_CTX *tls;
	SSL *ssl;
	ssize_t n;
	size_t len = 0;
	int fd;

	srv_setup(&s);
	snprintf(path, sizeof(path), "%s/server.pem",
		 fyai_test_scratch_dir("httpdtls"));
	FYAI_TCHECK(!fyai_test_scratch_add(path));
	tls = fyai_tls_server_ctx(s.ft.diag, NULL, NULL, path, NULL, fp);
	FYAI_TCHECK(tls);
	srv_start(&s, &o, tls);
	SSL_CTX_free(tls);	/* the listener holds its own reference */

	fd = fynet_peer_connect(s.bound);
	fyai_netio_init(&io, fd);
	ssl = fyai_tls_client_new(s.ft.diag, "127.0.0.1", fp, NULL, NULL);
	FYAI_TCHECK(ssl);
	FYAI_TCHECK(!fyai_net_nonblock(fd));
	FYAI_TCHECK(!fyai_netio_tls_connect(&io, ssl));
	FYNET_PUMP_UNTIL(s.el, -1, &got, fyai_netio_handshake(&io) != 0);
	FYAI_TCHECK(io.handshaken);
	FYAI_TCHECK(!fyai_tls_client_verify(s.ft.diag, io.ssl, "127.0.0.1", fp));
	FYAI_TCHECK(!fyai_netio_send_all(&io, "GET /hold HTTP/1.1\r\n"
					 "Host: h\r\n\r\n", 31));
	FYNET_PUMP_UNTIL(s.el, -1, &got, s.conn);
	FYAI_TCHECK(fyai_httpd_conn_tls(s.conn));
	fyai_httpd_respond(s.conn, 200, NULL, NULL, "secret", 6);
	for (;;) {
		FYAI_TCHECK(fyai_event_loop_step(s.el, 5) >= 0);
		n = fyai_netio_recv(&io, reply + len, sizeof(reply) - 1 - len);
		if (!n)
			break;
		if (n > 0)
			len += (size_t)n;
		else
			FYAI_TCHECK(errno == EAGAIN);
	}
	reply[len] = '\0';
	FYAI_TCHECK(strstr(reply, "\r\n\r\nsecret"));
	fyai_netio_close(&io);
	FYAI_TCHECK(io.fd == -1 && !io.ssl);
	srv_teardown(&s);
	return 0;
}
