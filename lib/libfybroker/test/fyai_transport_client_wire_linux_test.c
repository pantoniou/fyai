/* SPDX-License-Identifier: MIT */
/*
 * The client against a transport that the test plays by hand: the frames that
 * a client must refuse, the loss of the channel, and release.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "fyai_event.h"
#include "fyai_loop.h"
#include "fyai_test.h"
#include "fyai_test_registry.h"
#include "fyai_transport.h"
#include "fyai_transport_client.h"
#include "fyai_transport_sock.h"
#include "libfydiag.h"

FYAI_TEST_ENTRY(transport_wire, bad_call_frames, wire_bad_call_frames)
FYAI_TEST_ENTRY(transport_wire, errors_map_to_ends, wire_errors)
FYAI_TEST_ENTRY(transport_wire, bad_channel_loses_all, wire_bad_channel)
FYAI_TEST_ENTRY(transport_wire, release_keeps_channel, wire_release)

#define EXEC_ID 9

struct wire {
	struct fyai_diag *diag;
	struct fyai_loop *loop;
	struct fyai_event_loop *el;
	struct fyai_tclient *client;
	int peer;		/* the end of the transport */
	int channel;
};

struct outcome {
	int ends;
	struct fyai_tcall_result result;
	size_t bytes;
};

static size_t on_body(const void *data, size_t len, void *ud)
{
	struct outcome *o = ud;

	(void)data;
	o->bytes += len;
	return len;
}

static void on_end(struct fyai_tcall *call, const struct fyai_tcall_result *r,
		   void *ud)
{
	struct outcome *o = ud;

	(void)call;
	o->ends++;
	o->result = *r;
}

static void wire_open(struct wire *w)
{
	int sv[2];

	memset(w, 0, sizeof(*w));
	w->diag = fyai_diag_create();
	w->loop = fyai_loop_create(w->diag);
	FYAI_TCHECK(w->diag && w->loop);
	w->el = fyai_event_loop_create(w->loop);
	FYAI_TCHECK(w->el && !fyai_transport_socketpair(sv));
	w->channel = sv[0];
	w->peer = sv[1];
	w->client = fyai_tclient_open(w->el, w->diag, sv[0], EXEC_ID);
	FYAI_TCHECK(w->client && fyai_tclient_alive(w->client));
}

static void wire_close(struct wire *w)
{
	fyai_tclient_close(w->client);
	if (w->peer >= 0)
		close(w->peer);
	fyai_event_loop_destroy(w->el);
	fyai_loop_destroy(w->loop);
	fyai_diag_destroy(w->diag);
}

/* The next frame from the client, without its payload. */
static void peer_read(struct wire *w, struct fyai_transport_hdr *h)
{
	uint8_t buf[FYAI_TRANSPORT_MAX_FRAME];
	ssize_t n = recv(w->peer, buf, sizeof(buf), MSG_DONTWAIT);

	FYAI_TCHECK(n >= FYAI_TRANSPORT_HDR_SIZE);
	FYAI_TCHECK(!fyai_transport_hdr_decode(buf, n, h));
	FYAI_TCHECK(h->exec_id == EXEC_ID);
}

static struct fyai_tcall *wire_call(struct wire *w, struct outcome *o,
				    uint64_t *id)
{
	struct fyai_transport_request rq = { .profile = "p" };
	struct fyai_tcall_callbacks cb = {
		.body = on_body, .end = on_end, .userdata = o,
	};
	struct fyai_transport_hdr h;
	struct fyai_tcall *call;

	memset(o, 0, sizeof(*o));
	call = fyai_tclient_submit(w->client, &rq, &cb);
	FYAI_TCHECK(call);
	peer_read(w, &h);
	FYAI_TCHECK(h.kind == FYAI_TK_REQUEST);
	*id = h.request_id;
	return call;
}

static void peer_send(struct wire *w, uint16_t kind, uint64_t id, uint64_t seq,
		      const char *payload)
{
	struct fyai_transport_hdr h = {
		.kind = kind, .exec_id = EXEC_ID, .request_id = id,
		.seq = seq, .len = strlen(payload),
	};

	FYAI_TCHECK(!fyai_transport_send_frame(w->peer, &h, payload));
}

static void wire_step(struct wire *w)
{
	int i;

	for (i = 0; i < 4; i++)
		FYAI_TCHECK(fyai_event_loop_step(w->el, 10) >= 0);
}

static void expect_lost(struct outcome *o, const char *message)
{
	FYAI_TCHECK(o->ends == 1 && o->result.end == FYAI_TC_LOST);
	FYAI_TCHECK(!o->result.transient);
	FYAI_TCHECK(strstr(o->result.message, message));
}

/* A frame that is wrong for its call ends that call only. */
int wire_bad_call_frames(void)
{
	const struct {
		uint16_t kind;
		uint64_t seq;
		const char *payload, *message;
		bool cancels;
	} bad[] = {
		{ FYAI_TK_RESP_BODY, 0, "x", "body before a start", false },
		{ FYAI_TK_RESP_START, 1, "{\"status\":200}", "out of order",
		  true },
		{ FYAI_TK_RESP_START, 0, "nonsense", "bad response start",
		  true },
		{ FYAI_TK_CREDIT, 0, "", "unknown kind", false },
	};
	struct wire w;
	struct outcome o, other;
	struct fyai_tcall *call, *keep;
	struct fyai_transport_hdr h;
	uint64_t id, kid;
	size_t i;

	wire_open(&w);
	keep = wire_call(&w, &other, &kid);
	for (i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
		call = wire_call(&w, &o, &id);
		peer_send(&w, bad[i].kind, id, bad[i].seq, bad[i].payload);
		wire_step(&w);
		expect_lost(&o, bad[i].message);
		if (bad[i].cancels) {
			peer_read(&w, &h);
			FYAI_TCHECK(h.kind == FYAI_TK_CANCEL &&
				    h.request_id == id);
		}
		/* The tail of an ended call is dropped. */
		peer_send(&w, FYAI_TK_RESP_END, id, 1, "");
		wire_step(&w);
		FYAI_TCHECK(o.ends == 1);
		fyai_tcall_cancel(call);
		fyai_tcall_destroy(call);
	}
	FYAI_TCHECK(recv(w.peer, &h, sizeof(h), MSG_DONTWAIT) < 0);
	FYAI_TCHECK(!other.ends && fyai_tclient_alive(w.client));
	/* Destroying a live call cancels it. */
	fyai_tcall_destroy(keep);
	peer_read(&w, &h);
	FYAI_TCHECK(h.kind == FYAI_TK_CANCEL && h.request_id == kid);
	fyai_tcall_cancel(NULL);
	fyai_tcall_destroy(NULL);
	wire_close(&w);
	return 0;
}

int wire_errors(void)
{
	const struct {
		const char *payload;
		enum fyai_tcall_end end;
		long code;
		bool transient;
		const char *message;
	} errors[] = {
		{ "{\"code\":-2,\"message\":\"c\"}", FYAI_TC_CANCELLED, 0,
		  false, "c" },
		{ "{\"code\":-1,\"message\":\"r\"}", FYAI_TC_REFUSED, 0, false,
		  "r" },
		{ "{\"code\":28,\"message\":\"f\",\"transient\":true}",
		  FYAI_TC_FAILED, 28, true, "f" },
		/*
		 * An error that cannot be read. Only that it is an end that is
		 * not good is checked: see the report on call_error().
		 */
		{ "", FYAI_TC_OK, 0, false,
		  "the transport reported an error" },
		{ "junk", FYAI_TC_OK, 0, false,
		  "the transport reported an error" },
	};
	struct wire w;
	struct outcome o;
	struct fyai_tcall *call;
	struct fyai_transport_ratelimit rl;
	uint64_t id;
	size_t i;

	wire_open(&w);
	for (i = 0; i < sizeof(errors) / sizeof(errors[0]); i++) {
		call = wire_call(&w, &o, &id);
		peer_send(&w, FYAI_TK_RESP_ERROR, id, 0, errors[i].payload);
		wire_step(&w);
		FYAI_TCHECK(o.ends == 1);
		if (errors[i].end == FYAI_TC_OK)
			FYAI_TCHECK(o.result.end != FYAI_TC_OK);
		else
			FYAI_TCHECK(o.result.end == errors[i].end);
		FYAI_TCHECK(o.result.code == errors[i].code);
		FYAI_TCHECK(o.result.transient == errors[i].transient);
		FYAI_TCHECK(!strcmp(o.result.message, errors[i].message));
		fyai_tcall_destroy(call);
	}
	/* A start with no start callback, and no rate limit to record. */
	call = wire_call(&w, &o, &id);
	peer_send(&w, FYAI_TK_RESP_START, id, 0, "{\"status\":200}");
	peer_send(&w, FYAI_TK_RESP_BODY, id, 1, "abc");
	peer_send(&w, FYAI_TK_RESP_END, id, 2, "");
	wire_step(&w);
	FYAI_TCHECK(o.ends == 1 && o.result.end == FYAI_TC_OK && o.bytes == 3);
	FYAI_TCHECK(!fyai_tclient_ratelimit(w.client, &rl));
	fyai_tcall_destroy(call);
	wire_close(&w);
	return 0;
}

/* A transport that breaks the protocol, or goes, ends every call. */
int wire_bad_channel(void)
{
	const char *const why[] = {
		"bad frame", "bad frame", "bad frame", "not available",
	};
	struct fyai_transport_request rq = { .profile = "p" };
	struct fyai_transport_hdr h = { .kind = FYAI_TK_RESP_END,
					.exec_id = EXEC_ID + 1 };
	struct wire w;
	struct outcome a, b;
	struct fyai_tcall_callbacks cb = {
		.body = on_body, .end = on_end, .userdata = &a,
	};
	struct fyai_tcall *ca, *cc;
	uint8_t raw[FYAI_TRANSPORT_HDR_SIZE];
	uint64_t ida, idb;
	int i;

	for (i = 0; i < 4; i++) {
		wire_open(&w);
		ca = wire_call(&w, &a, &ida);
		cc = wire_call(&w, &b, &idb);
		FYAI_TCHECK(ida != idb);
		h.request_id = ida;
		switch (i) {
		case 0:		/* another execution */
			FYAI_TCHECK(!fyai_transport_send_frame(w.peer, &h,
							       NULL));
			break;
		case 1:		/* no frame at all */
			FYAI_TCHECK(send(w.peer, "x", 1, 0) == 1);
			break;
		case 2:		/* a length that the datagram does not have */
			h.exec_id = EXEC_ID;
			h.len = 5;
			fyai_transport_hdr_encode(raw, &h);
			FYAI_TCHECK(send(w.peer, raw, sizeof(raw), 0) ==
				    (ssize_t)sizeof(raw));
			break;
		case 3:
			close(w.peer);
			w.peer = -1;
			break;
		}
		wire_step(&w);
		expect_lost(&a, why[i]);
		expect_lost(&b, why[i]);
		FYAI_TCHECK(!fyai_tclient_alive(w.client));
		/* Nothing more is sent, and nothing retries. */
		FYAI_TCHECK(!fyai_tclient_submit(w.client, &rq, &cb));
		fyai_tclient_exchange_end(w.client);
		fyai_tcall_destroy(ca);
		fyai_tcall_destroy(cc);
		wire_close(&w);
	}

	/* A send that fails loses the channel too. */
	wire_open(&w);
	close(w.peer);
	w.peer = -1;
	memset(&a, 0, sizeof(a));
	FYAI_TCHECK(!fyai_tclient_submit(w.client, &rq, &cb));
	FYAI_TCHECK(!a.ends && !fyai_tclient_alive(w.client));
	wire_close(&w);
	return 0;
}

int wire_release(void)
{
	struct wire w;
	struct outcome o;
	struct fyai_tcall *call;
	struct fyai_transport_hdr h;
	uint64_t id;
	int fd;

	wire_open(&w);
	call = wire_call(&w, &o, &id);
	fyai_tclient_exchange_end(w.client);
	peer_read(&w, &h);
	FYAI_TCHECK(h.kind == FYAI_TK_EXCHANGE_END && !h.request_id && !h.len);

	fd = fyai_tclient_release(w.client);
	w.client = NULL;
	FYAI_TCHECK(fd == w.channel && fcntl(fd, F_GETFD) >= 0);
	/* The call is no longer the business of a client. */
	fyai_tcall_cancel(call);
	fyai_tcall_destroy(call);
	FYAI_TCHECK(recv(w.peer, &h, sizeof(h), MSG_DONTWAIT) < 0 &&
		    errno == EAGAIN);

	/* The next owner of the channel serves it again. */
	w.client = fyai_tclient_open(w.el, w.diag, fd, EXEC_ID);
	FYAI_TCHECK(w.client);
	call = wire_call(&w, &o, &id);
	/* Closing with a call open leaves the call to its owner. */
	fyai_tclient_close(w.client);
	w.client = NULL;
	fyai_tcall_destroy(call);
	FYAI_TCHECK(fcntl(fd, F_GETFD) < 0);

	FYAI_TCHECK(fyai_tclient_release(NULL) == -1);
	FYAI_TCHECK(!fyai_tclient_alive(NULL));
	fyai_tclient_close(NULL);
	fyai_tclient_exchange_end(NULL);
	wire_close(&w);
	return 0;
}
