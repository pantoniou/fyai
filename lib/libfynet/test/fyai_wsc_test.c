/*
 * fyai_wsc_test.c - the two WebSocket clients against a scripted server
 *
 * The server of the client on a loop is the test itself. The blocking client
 * needs a server that runs beside it: a thread.
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>

#include "libfydiag.h"
#include "fyai_loop.h"
#include "fyai_tls.h"
#include "fyai_ws.h"
#include "fyai_ws_client.h"

#include "fyai_test_registry.h"
#include "fyai_test_scratch.h"
#include "fynet_peer.h"
#include "fynet_test.h"

FYAI_TEST_ENTRY(wscpeer, control_frames, wscpeer_control)
FYAI_TEST_ENTRY(wscpeer, close_and_limits, wscpeer_close)
FYAI_TEST_ENTRY(wscpeer, bad_answers, wscpeer_bad_answers)
FYAI_TEST_ENTRY(wscpeer, open_time_limit, wscpeer_open_ms)
FYAI_TEST_ENTRY(wscpeer, close_before_open, wscpeer_early_close)
FYAI_TEST_ENTRY(wscpeer, blocking_client, wscpeer_blocking)
FYAI_TEST_ENTRY(wscpeer, blocking_client_tls, wscpeer_blocking_tls)
FYAI_TEST_ENTRY(wscpeer, blocking_client_refused, wscpeer_blocking_refused)

struct client {
	struct fynet_test ft;
	struct fyai_event_loop *el;
	struct fyai_wsc *c;
	int lfd, fd;			/* the server */
	char bound[64], port[16];
	struct fynet_got got;		/* what the server read */
	int opens, messages, drains, closes;
	bool opened_at_close;
	char last[64];
};

static void on_open(void *data, struct fyai_wsc *c)
{
	struct client *t = data;

	(void)c;
	t->opens++;
}

static void on_message(void *data, struct fyai_wsc *c,
		       const struct fyai_ws_message *msg)
{
	struct client *t = data;

	(void)c;
	t->messages++;
	snprintf(t->last, sizeof(t->last), "%d:%.*s", msg->opcode,
		 (int)msg->size, (const char *)msg->data);
}

static void on_drain(void *data, struct fyai_wsc *c)
{
	struct client *t = data;

	(void)c;
	t->drains++;
}

static void on_closed(void *data, struct fyai_wsc *c, bool opened)
{
	struct client *t = data;

	(void)c;
	t->closes++;
	t->opened_at_close = opened;
	t->c = NULL;
}

static void client_setup(struct client *t)
{
	memset(t, 0, sizeof(*t));
	t->fd = -1;
	fynet_block_sigpipe();
	fynet_test_setup(&t->ft);
	t->el = fyai_loop_get(t->ft.loop);
	FYAI_TCHECK(t->el);
	t->lfd = fyai_net_listen(t->ft.diag, "127.0.0.1:0", t->bound,
				 sizeof(t->bound));
	FYAI_TCHECK(t->lfd >= 0);
	snprintf(t->port, sizeof(t->port), "%s", strrchr(t->bound, ':') + 1);
}

static void client_teardown(struct client *t)
{
	if (t->fd >= 0)
		close(t->fd);
	if (t->lfd >= 0)
		close(t->lfd);
	/* One turn frees a client that ended. */
	FYAI_TCHECK(fyai_event_loop_step(t->el, 0) >= 0);
	fyai_diag_drain(t->ft.diag);
	fynet_test_teardown(&t->ft);
}

static struct fyai_wsc_opts client_opts(struct client *t)
{
	struct fyai_wsc_opts o = { .loop = t->el, .max_output = 1024 };

	snprintf(o.ws.url.host, sizeof(o.ws.url.host), "127.0.0.1");
	snprintf(o.ws.url.port, sizeof(o.ws.url.port), "%s", t->port);
	snprintf(o.ws.url.authority, sizeof(o.ws.url.authority), "%s",
		 t->bound);
	o.ws.path = "/ws";
	o.ws.bearer = "token";
	o.ws.max_message = 1024;
	return o;
}

static void client_open(struct client *t, const struct fyai_wsc_opts *o)
{
	struct fyai_wsc_ops ops = { .open = on_open, .message = on_message,
		.drain = on_drain, .closed = on_closed, .data = t };

	t->c = fyai_wsc_open(t->ft.diag, o, &ops);
	FYAI_TCHECK(t->c);
}

/* Take the connection and read the upgrade request. */
static void server_take(struct client *t)
{
	if (t->fd >= 0)
		close(t->fd);
	t->fd = -1;
	memset(&t->got, 0, sizeof(t->got));
	FYNET_PUMP_UNTIL(t->el, -1, &t->got,
			 (t->fd = accept(t->lfd, NULL, NULL)) >= 0);
	FYNET_PUMP_UNTIL(t->el, t->fd, &t->got,
			 strstr(t->got.data, "\r\n\r\n"));
}

/* The accepting answer to the request that was read. */
static size_t upgrade_answer(const char *request, char *out, size_t size)
{
	const char *key = strstr(request, "Sec-WebSocket-Key: ");
	char value[FYAI_WS_KEY_SIZE];
	int n;

	FYAI_TCHECK(key);
	key += strlen("Sec-WebSocket-Key: ");
	snprintf(value, sizeof(value), "%.*s", (int)strcspn(key, "\r"), key);
	n = fyai_ws_server_response(value, out, size);
	FYAI_TCHECK(n > 0);
	return (size_t)n;
}

/* Answer the upgrade, with @n bytes of frames in the same segment. */
static void server_accept(struct client *t, const void *frames, size_t n)
{
	char out[512];
	size_t len = upgrade_answer(t->got.data, out, sizeof(out));

	FYAI_TCHECK(len + n <= sizeof(out));
	if (n)
		memcpy(out + len, frames, n);
	memset(&t->got, 0, sizeof(t->got));
	fynet_peer_send(t->fd, out, len + n);
}

/* The next frame of the client, which must be masked and whole. */
static void server_expect(struct client *t, int opcode, const void *data,
			  size_t n)
{
	struct fyai_ws_message msg;
	struct fyai_ws ws;
	size_t used = 0;
	int rc = 0;

	fyai_ws_init(&ws, true, 1024);
	while (!rc) {
		FYNET_PUMP_UNTIL(t->el, t->fd, &t->got, t->got.len);
		rc = fyai_ws_feed(&ws, (unsigned char *)t->got.data,
				  t->got.len, &used, &msg);
		memmove(t->got.data, t->got.data + used, t->got.len - used);
		t->got.len -= used;
		t->got.data[t->got.len] = '\0';
	}
	FYAI_TCHECK(rc == 1 && msg.opcode == opcode && msg.size == n);
	FYAI_TCHECK(!n || !memcmp(msg.data, data, n));
	fyai_ws_release(&ws);
}

int wscpeer_control(void)
{
	/* A text, a ping, a pong and a binary, behind the answer. */
	static const unsigned char frames[] = {
		0x81, 2, 'h', 'i', 0x89, 1, 'p', 0x8a, 0, 0x82, 1, 'b',
	};
	struct fyai_wsc_opts o;
	struct client t;
	char big[1025];

	client_setup(&t);
	o = client_opts(&t);
	o.open_ms = 60000;
	client_open(&t, &o);
	/* Nothing may be sent before the connection is open. */
	FYAI_TCHECK(fyai_wsc_send(t.c, FYAI_WS_TEXT, "x", 1) < 0);
	server_take(&t);
	FYAI_TCHECK(!strncmp(t.got.data, "GET /ws HTTP/1.1\r\n", 18));
	FYAI_TCHECK(strstr(t.got.data, "Authorization: Bearer token\r\n"));
	server_accept(&t, frames, sizeof(frames));
	FYNET_PUMP_UNTIL(t.el, -1, &t.got, t.messages == 2);
	FYAI_TCHECK(t.opens == 1);
	FYAI_TCHECK(!strcmp(t.last, "2:b"));
	server_expect(&t, FYAI_WS_PONG, "p", 1);

	FYAI_TCHECK(!fyai_wsc_send(t.c, FYAI_WS_TEXT, "from client", 11));
	server_expect(&t, FYAI_WS_TEXT, "from client", 11);
	FYAI_TCHECK(!fyai_wsc_send(t.c, FYAI_WS_BINARY, "", 0));
	server_expect(&t, FYAI_WS_BINARY, "", 0);
	{
		memset(big, 0, sizeof(big));

		/* Over the limit of the queue: refused, and still open. */
		FYAI_TCHECK(fyai_wsc_send(t.c, FYAI_WS_BINARY, big,
					  sizeof(big)) < 0);
		FYAI_TCHECK(!t.closes);
	}

	/* A close of the server comes back with its status. */
	fynet_peer_send(t.fd, "\x88\x02\x03\xe9", 4);
	server_expect(&t, FYAI_WS_CLOSE, "\x03\xe9", 2);
	FYNET_PUMP_UNTIL(t.el, -1, &t.got, t.closes);
	FYAI_TCHECK(t.closes == 1 && t.opened_at_close);
	client_teardown(&t);
	return 0;
}

int wscpeer_close(void)
{
	struct fyai_wsc_opts o;
	struct client t;

	client_setup(&t);
	o = client_opts(&t);
	o.ws.bearer = NULL;

	/* The client closes, with its code. */
	client_open(&t, &o);
	server_take(&t);
	FYAI_TCHECK(!strstr(t.got.data, "Authorization"));
	server_accept(&t, NULL, 0);
	FYNET_PUMP_UNTIL(t.el, -1, &t.got, t.opens == 1);
	fyai_wsc_close(t.c, 1000);
	server_expect(&t, FYAI_WS_CLOSE, "\x03\xe8", 2);
	FYNET_PUMP_UNTIL(t.el, -1, &t.got, t.closes == 1);

	/* A close with no status is answered with the normal close. */
	client_open(&t, &o);
	server_take(&t);
	server_accept(&t, "\x88\x00", 2);
	server_expect(&t, FYAI_WS_CLOSE, "\x03\xe8", 2);
	FYNET_PUMP_UNTIL(t.el, -1, &t.got, t.closes == 2);

	/* A masked frame of a server is a protocol error. */
	client_open(&t, &o);
	server_take(&t);
	server_accept(&t, "\x81\x80\0\0\0\0", 6);
	server_expect(&t, FYAI_WS_CLOSE, "\x03\xea", 2);
	FYNET_PUMP_UNTIL(t.el, -1, &t.got, t.closes == 3);
	FYAI_TCHECK(!t.messages);

	/* A server that leaves ends the connection. */
	client_open(&t, &o);
	server_take(&t);
	server_accept(&t, NULL, 0);
	FYNET_PUMP_UNTIL(t.el, -1, &t.got, t.opens == 4);
	close(t.fd);
	t.fd = -1;
	FYNET_PUMP_UNTIL(t.el, -1, &t.got, t.closes == 4);
	FYAI_TCHECK(t.opened_at_close);
	client_teardown(&t);
	return 0;
}

int wscpeer_bad_answers(void)
{
	struct fyai_wsc_opts o;
	struct fyai_wsc_ops ops = { 0 };
	struct client t;
	char big[9000];

	client_setup(&t);
	o = client_opts(&t);

	o.loop = NULL;
	FYAI_TCHECK(!fyai_wsc_open(t.ft.diag, &o, &ops));
	o.loop = t.el;

	/* The server says no. */
	client_open(&t, &o);
	server_take(&t);
	fynet_peer_text(t.fd, "HTTP/1.1 401 Unauthorized\r\n\r\n");
	FYNET_PUMP_UNTIL(t.el, -1, &t.got, t.closes == 1);
	FYAI_TCHECK(!t.opened_at_close && !t.opens);

	/* The server leaves before it answered. */
	client_open(&t, &o);
	server_take(&t);
	close(t.fd);
	t.fd = -1;
	FYNET_PUMP_UNTIL(t.el, -1, &t.got, t.closes == 2);
	FYAI_TCHECK(!t.opened_at_close);

	/* An answer that never ends. */
	client_open(&t, &o);
	server_take(&t);
	memset(big, 'a', sizeof(big));
	fynet_peer_send(t.fd, big, sizeof(big));
	FYNET_PUMP_UNTIL(t.el, -1, &t.got, t.closes == 3);
	FYAI_TCHECK(!t.opened_at_close);

	/* Nothing listens: the connect fails. */
	close(t.lfd);
	t.lfd = -1;
	client_open(&t, &o);
	FYNET_PUMP_UNTIL(t.el, -1, &t.got, t.closes == 4);
	FYAI_TCHECK(!t.opened_at_close && !t.opens);
	client_teardown(&t);
	return 0;
}

int wscpeer_open_ms(void)
{
	struct fyai_wsc_opts o;
	struct client t;

	client_setup(&t);
	o = client_opts(&t);
	o.open_ms = 50;
	client_open(&t, &o);
	/* The server never answers. */
	FYNET_PUMP_UNTIL(t.el, -1, &t.got, t.closes == 1);
	FYAI_TCHECK(!t.opened_at_close && !t.opens);
	client_teardown(&t);
	return 0;
}

int wscpeer_early_close(void)
{
	struct fyai_wsc_opts o;
	struct client t;

	client_setup(&t);
	o = client_opts(&t);
	client_open(&t, &o);
	/* No WebSocket yet: it ends at once, and only one time. */
	fyai_wsc_close(t.c, 1000);
	FYAI_TCHECK(t.closes == 1 && !t.opened_at_close);
	client_teardown(&t);
	return 0;
}

/* ---- the blocking client -------------------------------------------------- */

struct thread_server {
	int lfd;
	SSL_CTX *tls;
	const char *refusal;	/* answer this instead of the upgrade */
	bool silent;		/* close with no answer */
	bool masked_ok;		/* the frame of the client was as expected */
};

/* Wait until @fd can be read, so that the non-blocking listener can be used. */
static void wait_readable(int fd)
{
	struct pollfd p = { .fd = fd, .events = POLLIN };

	FYAI_TCHECK(poll(&p, 1, FYNET_WAIT_MS) == 1);
}

static void *server_thread(void *data)
{
	struct thread_server *s = data;
	/* A text and a ping behind the answer, in one write. */
	static const unsigned char frames[] = {
		0x81, 3, 'o', 'n', 'e', 0x89, 0,
	};
	struct fyai_ws_message msg;
	struct fyai_netio io;
	struct fyai_ws ws;
	char request[2048], out[512];
	size_t used, len = 0, n;
	ssize_t got;
	int fd, rc = 0;

	wait_readable(s->lfd);
	fd = accept(s->lfd, NULL, NULL);
	FYAI_TCHECK(fd >= 0);
	/* On BSD it takes O_NONBLOCK from the listener; this server blocks. */
	FYAI_TCHECK(!fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) & ~O_NONBLOCK));
	fyai_netio_init(&io, fd);
	if (s->tls)
		FYAI_TCHECK(!fyai_netio_tls_accept(&io, s->tls));
	do {
		got = fyai_netio_recv(&io, request + len,
				      sizeof(request) - 1 - len);
		if (got <= 0)
			goto out;	/* a client that gave up */
		len += (size_t)got;
		request[len] = '\0';
	} while (!strstr(request, "\r\n\r\n"));
	if (s->silent)
		goto out;
	if (s->refusal) {
		FYAI_TCHECK(!fyai_netio_send_all(&io, s->refusal,
						 strlen(s->refusal)));
		goto out;
	}
	n = upgrade_answer(request, out, sizeof(out));
	memcpy(out + n, frames, sizeof(frames));
	FYAI_TCHECK(!fyai_netio_send_all(&io, out, n + sizeof(frames)));
	fyai_ws_init(&ws, true, 1024);
	while (!rc) {
		got = fyai_netio_recv(&io, request, sizeof(request));
		FYAI_TCHECK(got > 0);
		rc = fyai_ws_feed(&ws, (unsigned char *)request, (size_t)got,
				  &used, &msg);
	}
	s->masked_ok = rc == 1 && msg.opcode == FYAI_WS_TEXT &&
		       msg.size == 5 && !memcmp(msg.data, "hello", 5);
	fyai_ws_release(&ws);
	FYAI_TCHECK(!fyai_netio_send_all(&io, "\x81\x03two", 5));
out:
	fyai_netio_close(&io);
	return NULL;
}

struct blocking {
	struct fynet_test ft;
	struct thread_server server;
	struct fyai_ws_client_opts o;
	pthread_t thread;
	char bound[64];
};

static void blocking_setup(struct blocking *b)
{
	memset(b, 0, sizeof(*b));
	fynet_block_sigpipe();
	fynet_test_setup(&b->ft);
	b->server.lfd = fyai_net_listen(b->ft.diag, "127.0.0.1:0", b->bound,
					sizeof(b->bound));
	FYAI_TCHECK(b->server.lfd >= 0);
	snprintf(b->o.url.host, sizeof(b->o.url.host), "127.0.0.1");
	snprintf(b->o.url.port, sizeof(b->o.url.port), "%s",
		 strrchr(b->bound, ':') + 1);
	snprintf(b->o.url.authority, sizeof(b->o.url.authority), "%s",
		 b->bound);
	b->o.path = "/";
	b->o.max_message = 1024;
}

static void blocking_serve(struct blocking *b)
{
	FYAI_TCHECK(!pthread_create(&b->thread, NULL, server_thread,
				    &b->server));
}

static void blocking_join(struct blocking *b)
{
	FYAI_TCHECK(!pthread_join(b->thread, NULL));
}

static void blocking_teardown(struct blocking *b)
{
	close(b->server.lfd);
	SSL_CTX_free(b->server.tls);
	fyai_diag_drain(b->ft.diag);
	fynet_test_teardown(&b->ft);
}

static void message_is(const struct fyai_ws_message *msg, int opcode,
		       const char *text)
{
	FYAI_TCHECK(msg->opcode == opcode && msg->size == strlen(text));
	FYAI_TCHECK(!memcmp(msg->data, text, msg->size));
}

/* Read until the next message, over as many reads as it takes. */
static int recv_next(struct fyai_ws_client *c, struct fyai_ws_message *msg)
{
	int rc;

	rc = fyai_ws_client_recv(c, msg, false);
	while (!rc) {
		wait_readable(fyai_ws_client_fd(c));
		rc = fyai_ws_client_recv(c, msg, true);
	}
	return rc;
}

/* The exchange that a good server makes with a client. */
static void blocking_talk(struct blocking *b)
{
	struct fyai_ws_message msg;
	struct fyai_ws_client *c;
	struct pollfd p;

	blocking_serve(b);
	c = fyai_ws_client_open(b->ft.diag, &b->o);
	FYAI_TCHECK(c);
	FYAI_TCHECK(fyai_ws_client_fd(c) >= 0);
	FYAI_TCHECK(recv_next(c, &msg) == 1);
	message_is(&msg, FYAI_WS_TEXT, "one");
	/* The ping came in the same bytes: the descriptor does not show it. */
	FYAI_TCHECK(fyai_ws_client_buffered(c));
	FYAI_TCHECK(fyai_ws_client_recv(c, &msg, false) == 1);
	message_is(&msg, FYAI_WS_PING, "");
	FYAI_TCHECK(!fyai_ws_client_buffered(c));
	FYAI_TCHECK(!fyai_ws_client_recv(c, &msg, false));
	p.fd = fyai_ws_client_fd(c);
	p.events = POLLIN;
	FYAI_TCHECK(!poll(&p, 1, 0));

	FYAI_TCHECK(!fyai_ws_client_send(c, FYAI_WS_TEXT, "hello", 5));
	FYAI_TCHECK(recv_next(c, &msg) == 1);
	message_is(&msg, FYAI_WS_TEXT, "two");
	/* The server has ended. */
	FYAI_TCHECK(recv_next(c, &msg) == -2);
	blocking_join(b);
	FYAI_TCHECK(b->server.masked_ok);
	fyai_ws_client_close(c);
}

int wscpeer_blocking(void)
{
	struct blocking b;

	blocking_setup(&b);
	blocking_talk(&b);
	fyai_ws_client_close(NULL);
	blocking_teardown(&b);
	return 0;
}

int wscpeer_blocking_tls(void)
{
	char fp[FYAI_TLS_FP_SIZE], path[512];
	struct blocking b;

	blocking_setup(&b);
	snprintf(path, sizeof(path), "%s/server.pem",
		 fyai_test_scratch_dir("wsctls"));
	FYAI_TCHECK(!fyai_test_scratch_add(path));
	b.server.tls = fyai_tls_server_ctx(b.ft.diag, NULL, NULL, path, NULL,
					   fp);
	FYAI_TCHECK(b.server.tls);
	b.o.url.tls = true;

	/* The pin of the server. */
	b.o.pin = fp;
	blocking_talk(&b);

	/* Its certificate as the root: the name must match, and does. */
	b.o.pin = NULL;
	b.o.ca_file = path;
	b.server.masked_ok = false;
	blocking_talk(&b);

	/* No root knows it. */
	b.o.ca_file = NULL;
	blocking_serve(&b);
	FYAI_TCHECK(!fyai_ws_client_open(b.ft.diag, &b.o));
	blocking_join(&b);
	blocking_teardown(&b);
	return 0;
}

int wscpeer_blocking_refused(void)
{
	struct blocking b;

	blocking_setup(&b);
	b.server.refusal = "HTTP/1.1 403 Forbidden\r\n\r\n";
	blocking_serve(&b);
	FYAI_TCHECK(!fyai_ws_client_open(b.ft.diag, &b.o));
	blocking_join(&b);
	b.server.refusal = NULL;
	b.server.silent = true;
	blocking_serve(&b);
	FYAI_TCHECK(!fyai_ws_client_open(b.ft.diag, &b.o));
	blocking_join(&b);
	/* Nothing listens. */
	close(b.server.lfd);
	b.server.lfd = -1;
	FYAI_TCHECK(!fyai_ws_client_open(b.ft.diag, &b.o));
	blocking_teardown(&b);
	return 0;
}
