/* SPDX-License-Identifier: MIT */
/*
 * The server against an agent that breaks the protocol or reads slowly, and
 * the requests that the server must refuse before anything leaves it.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "fyai_test.h"
#include "fyai_test_registry.h"
#include "fyai_transport_agent.h"
#include "fyai_transport_env.h"
#include "fyai_transport_mock.h"

FYAI_TEST_ENTRY(transport_edges, protocol_breaks_retire, edges_protocol_breaks)
FYAI_TEST_ENTRY(transport_edges, refused_before_sending, edges_refused)
FYAI_TEST_ENTRY(transport_edges, renewal_that_fails_later, edges_renewal_fails)
FYAI_TEST_ENTRY(transport_edges, slow_reader_gets_all, edges_slow_reader)

struct edges {
	struct transport_env env;
	struct agent a;
	const char *secret;	/* NULL: the source has no credential */
	int renewals;		/* answers to a renewal, after the first */
};

static int edges_cred(void *ud, const struct fyai_transport_profile *pr,
		      char **secret, struct curl_slist **extra)
{
	struct edges *t = ud;

	if (!t->secret)
		return -ENOENT;
	return agent_cred(t->secret, pr, secret, extra);
}

/* Renewable; the first answer says "done", the next one says it was not. */
static int edges_reject(void *ud, const struct fyai_transport_profile *pr,
			uint64_t tag, bool probe)
{
	struct edges *t = ud;

	(void)pr;
	if (probe)
		return 1;
	FYAI_TCHECK(tag == fyai_transport_credential_tag(t->secret));
	return t->renewals++ ? -ESTALE : 0;
}

static void edges_open(struct edges *t, int port)
{
	transport_env_setup(&t->env);
	t->secret = "sekret";
	agent_prepare(&t->a, fyai_loop_get(t->env.loop));
	t->a.srv = transport_env_server(&t->env, t->a.reg, edges_cred, t,
					agent_log_cb, &t->a);
	agent_admit(&t->a, port, false);
}

static void edges_close(struct edges *t)
{
	agent_destroy(&t->a, t->env.pump, t->env.loop);
	transport_env_teardown(&t->env);
}

static bool was_retired(const struct agent *a)
{
	/* The channel is freed from a deferred call, after the report. */
	return a->retired > 0 && !fyai_transport_find(a->reg, 7);
}

static void raw_frame(struct agent *a, uint16_t kind, const void *data,
		      size_t len)
{
	struct fyai_transport_hdr h = {
		.kind = kind, .exec_id = 7, .request_id = 1, .len = len,
	};

	FYAI_TCHECK(!fyai_transport_send_frame(a->fd, &h, data));
}

int edges_protocol_breaks(void)
{
	struct edges t = { 0 };
	struct tmock m;
	int i;

	for (i = 0; i < 3; i++) {
		tmock_start(&m, TMOCK_STALL);
		edges_open(&t, m.port);
		switch (i) {
		case 0:		/* the same request id twice */
			send_request(&t.a, "POST", "application/json", "{}");
			send_request(&t.a, "POST", "application/json", "{}");
			break;
		case 1:		/* a credit that is not four bytes */
			raw_frame(&t.a, FYAI_TK_CREDIT, "ab", 2);
			break;
		case 2:		/* a kind that only a transport sends */
			raw_frame(&t.a, FYAI_TK_RESP_END, "", 0);
			break;
		}
		FYAI_TCHECK(agent_wait(&t.a, was_retired));
		FYAI_TCHECK(t.a.retired == 1);
		FYAI_TCHECK(!fyai_transport_server_active(t.a.srv));
		FYAI_TCHECK(!fyai_transport_find(t.a.reg, 7));
		edges_close(&t);
		tmock_stop(&m);
	}
	return 0;
}

static void expect_refusal(struct agent *a, const char *message)
{
	const struct frame *f;

	FYAI_TCHECK(agent_wait(a, has_terminal));
	f = agent_frame(a, FYAI_TK_RESP_ERROR);
	FYAI_TCHECK(f && strstr((const char *)f->data, message));
	FYAI_TCHECK(!agent_has(a, FYAI_TK_RESP_START));
	FYAI_TCHECK(!fyai_transport_server_active(a->srv));
	agent_reset(a);
}

int edges_refused(void)
{
	struct edges t = { 0 };
	struct tmock m;
	char seen[256];

	tmock_start(&m, TMOCK_SMALL);
	edges_open(&t, m.port);
	profiles_set_auth(t.a.srv, m.port);
	send_request(&t.a, "GET", "application/json", "{}");
	expect_refusal(&t.a, "a GET request has no body");

	t.secret = NULL;
	send_request(&t.a, "POST", "application/json", "{}");
	expect_refusal(&t.a, "credential could not be resolved");

	/* A credential with a second header line never leaves. */
	t.secret = "a\r\nX-Evil: 1";
	send_request(&t.a, "POST", "application/json", "{}");
	expect_refusal(&t.a, "request headers could not be built");

	/* Credit and cancel for no request are not an error. */
	raw_frame(&t.a, FYAI_TK_CREDIT, "\1\0\0\0", 4);
	raw_frame(&t.a, FYAI_TK_CANCEL, "", 0);
	send_request(&t.a, "GET", "application/json", "{}");
	expect_refusal(&t.a, "a GET request has no body");
	FYAI_TCHECK(!t.a.retired);
	/* The provider heard nothing of all this. */
	FYAI_TCHECK(!tmock_report_nonblock(&m, seen, sizeof(seen)));
	edges_close(&t);
	tmock_stop(&m);
	return 0;
}

int edges_renewal_fails(void)
{
	struct edges t = { 0 };
	struct tmock m;

	tmock_start_many(&m, TMOCK_AUTH);
	edges_open(&t, m.port);
	profiles_set_auth(t.a.srv, m.port);
	fyai_transport_server_set_reject(t.a.srv, edges_reject);
	send_request(&t.a, "POST", "application/json", "{}");
	expect_refusal(&t.a, "credential could not be renewed");
	FYAI_TCHECK(t.renewals == 2);
	edges_close(&t);
	tmock_stop(&m);
	return 0;
}

static bool server_blocked(struct agent *a)
{
	return fyai_transport_server_paused(a->srv) == 1;
}

/*
 * An agent that grants credit and does not read: the socket fills, the server
 * holds the transfer, and every byte arrives once the agent reads.
 */
int edges_slow_reader(void)
{
	struct edges t = { 0 };
	struct fyai_transport_hdr h;
	struct tmock m;
	uint8_t buf[FYAI_TRANSPORT_MAX_FRAME];
	uint8_t credit[4] = { 0, 0, 0, 0x40 };
	fyai_event_ms_t end;
	size_t body = 0;
	uint64_t seq = 0;
	bool done = false;
	ssize_t n;

	tmock_start(&m, TMOCK_BIG);
	edges_open(&t, m.port);
	send_request(&t.a, "POST", "application/json", "{}");
	raw_frame(&t.a, FYAI_TK_CREDIT, credit, 4);
	end = fyai_event_now_ms() + tmock_bound_ms();
	while (!server_blocked(&t.a)) {
		FYAI_TCHECK(fyai_event_now_ms() < end);
		FYAI_TCHECK(fyai_event_loop_step(t.a.el, 20) >= 0);
	}
	while (!done) {
		FYAI_TCHECK(fyai_event_now_ms() < end);
		n = recv(t.a.fd, buf, sizeof(buf), MSG_DONTWAIT);
		if (n < 0) {
			FYAI_TCHECK(fyai_event_loop_step(t.a.el, 20) >= 0);
			continue;
		}
		FYAI_TCHECK(!fyai_transport_hdr_decode(buf, n, &h));
		FYAI_TCHECK(h.seq == seq++);
		if (h.kind == FYAI_TK_RESP_BODY)
			body += h.len;
		done = h.kind == FYAI_TK_RESP_END;
		FYAI_TCHECK(h.kind != FYAI_TK_RESP_ERROR);
	}
	FYAI_TCHECK(body == BIG_BODY);
	FYAI_TCHECK(!fyai_transport_server_active(t.a.srv));
	edges_close(&t);
	tmock_stop(&m);
	return 0;
}
