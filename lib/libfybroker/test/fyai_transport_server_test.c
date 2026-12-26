/*
 * fyai_transport_server_test.c - tests for the transport request engine
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis@konsulko.com>
 * SPDX-License-Identifier: MIT
 *
 * The server runs in this process on the event loop, with no tap and no
 * program. The provider is a forked loopback HTTP server.
 */

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include "fyai_test.h"
#include "fyai_transport_agent.h"
#include "fyai_transport_env.h"
#include "fyai_transport_mock.h"

#include "fyai_test_registry.h"

FYAI_TEST_ENTRY(transport_server, headers_build, transport_server_headers_build)
FYAI_TEST_ENTRY(transport_server, ratelimit_codec, transport_server_ratelimit_codec)
FYAI_TEST_ENTRY(transport_server, records_ratelimit, transport_server_records_ratelimit)
FYAI_TEST_ENTRY(transport_server, enforces_grant, transport_server_enforces_grant)
FYAI_TEST_ENTRY(transport_server, narrows_model, transport_server_narrows_model)
FYAI_TEST_ENTRY(transport_server, injects_credential, transport_server_injects_credential)
FYAI_TEST_ENTRY(transport_server, credential_adds_headers, transport_server_credential_adds_headers)
FYAI_TEST_ENTRY(transport_server, parks_until_prepared, transport_server_parks_until_prepared)
FYAI_TEST_ENTRY(transport_server, prepare_failure_ends_request, transport_server_prepare_failure_ends_request)
FYAI_TEST_ENTRY(transport_server, cancel_while_parked, transport_server_cancel_while_parked)
FYAI_TEST_ENTRY(transport_server, rejection_retries_once, transport_server_rejection_retries_once)
FYAI_TEST_ENTRY(transport_server, rejection_waits_for_renewal, transport_server_rejection_waits_for_renewal)
FYAI_TEST_ENTRY(transport_server, rejection_without_renewal_passes, transport_server_rejection_without_renewal_passes)
FYAI_TEST_ENTRY(transport_server, second_rejection_passes, transport_server_second_rejection_passes)
FYAI_TEST_ENTRY(transport_server, reload_profiles, transport_server_reload_profiles)
FYAI_TEST_ENTRY(transport_server, streams_response, transport_server_streams_response)
FYAI_TEST_ENTRY(transport_server, no_credential_for_no_auth, transport_server_no_credential_for_no_auth)
FYAI_TEST_ENTRY(transport_server, credit_bounds_stream, transport_server_credit_bounds_stream)
FYAI_TEST_ENTRY(transport_server, cancel_request, transport_server_cancel_request)
FYAI_TEST_ENTRY(transport_server, channel_close_cancels, transport_server_channel_close_cancels)
FYAI_TEST_ENTRY(transport_server, connect_failure_is_transient, transport_server_connect_failure_is_transient)
FYAI_TEST_ENTRY(transport_server, refuses_bad_requests, transport_server_refuses_bad_requests)
FYAI_TEST_ENTRY(transport_server, ignores_copied_descriptor, transport_server_ignores_copied_descriptor)

/* The run function of a test holds this on its stack. */
struct server_test {
	struct transport_env env;
	/* The value of every credential source; a renewal changes it. */
	const char *cred_value;
	/* The state that the prepare callback reports. */
	struct {
		int mode;		/* 0 ready, 1 wait then ready, 2 wait then fail */
		unsigned int started;	/* requests that were told to wait */
	} prep;
	/* What the reject callback does after an HTTP 401. */
	struct {
		int mode;		/* 0 renewed now, 1 later, 2 not possible, 3 no change */
		unsigned int calls;
		uint64_t tag;		/* the tag that the last call received */
		bool asked;		/* the first answer was given */
		bool done;		/* mode 1: the renewal ended */
	} rej;
};

static void server_test_setup(struct server_test *t)
{
	memset(t, 0, sizeof(*t));
	transport_env_setup(&t->env);
	t->cred_value = "sekret";
}

static void server_test_teardown(struct server_test *t)
{
	transport_env_teardown(&t->env);
}

static int cred_cb(void *ud, const struct fyai_transport_profile *pr, char **secret,
		   struct curl_slist **extra)
{
	struct server_test *t = ud;

	return agent_cred(t->cred_value, pr, secret, extra);
}

static int prepare_cb(void *ud, const struct fyai_transport_profile *pr,
		      bool resumed)
{
	struct server_test *t = ud;

	(void)pr;
	if (!t->prep.mode)
		return 0;
	if (resumed)
		return t->prep.mode == 2 ? -ESTALE : 0;
	t->prep.started++;
	return 1;
}

static int reject_cb(void *ud, const struct fyai_transport_profile *pr,
		     uint64_t tag, bool probe)
{
	struct server_test *t = ud;

	(void)pr;
	if (probe)
		return 1;
	/* A request that can wait asks again; the answer follows the state. */
	if (t->rej.asked)
		return t->rej.mode == 2 ? -ESTALE :
		       t->rej.mode == 1 && !t->rej.done ? 1 : 0;
	t->rej.asked = true;
	t->rej.calls++;
	t->rej.tag = tag;
	switch (t->rej.mode) {
	case 1:
		return 1;
	case 2:
		return -ESTALE;
	case 3:
		return 0;	/* renewed, but the new value is no better */
	}
	t->cred_value = "fresh";
	return 0;
}

static void agent_open(struct server_test *t, struct agent *a, int port,
		       bool with_model)
{
	agent_prepare(a, fyai_loop_get(t->env.loop));
	a->userdata = t;
	a->srv = transport_env_server(&t->env, a->reg, cred_cb, t,
				      agent_log_cb, a);
	agent_admit(a, port, with_model);
}

static void agent_close(struct server_test *t, struct agent *a)
{
	agent_destroy(a, t->env.pump, t->env.loop);
}

static void send_raw_request(struct agent *a, const char *json, const char *body)
{
	size_t hl = strlen(json), bl = strlen(body), i;
	uint8_t *p = malloc(4 + hl + bl);

	FYAI_TCHECK(p);
	for (i = 0; i < 4; i++)
		p[i] = (hl >> (8 * i)) & 0xff;
	memcpy(p + 4, json, hl);
	memcpy(p + 4 + hl, body, bl);
	FYAI_TCHECK(!fyai_transport_send_message(a->fd, FYAI_TK_REQUEST, 7, 1,
						 p, 4 + hl + bl));
	free(p);
}

static void send_credit(struct agent *a, uint32_t n)
{
	uint8_t b[4] = { n, n >> 8, n >> 16, n >> 24 };
	struct fyai_transport_hdr h = {
		.kind = FYAI_TK_CREDIT, .exec_id = 7, .request_id = 1, .len = 4,
	};

	FYAI_TCHECK(!fyai_transport_send_frame(a->fd, &h, b));
}

static bool has_body(const struct agent *a)
{
	return agent_has(a, FYAI_TK_RESP_BODY);
}

static bool server_paused(const struct agent *a)
{
	return fyai_transport_server_paused(a->srv) == 1;
}

static bool has_body_credit_limit(const struct agent *a)
{
	return a->body_bytes >= FYAI_TRANSPORT_INITIAL_CREDIT - 16384;
}

static long error_code(const struct frame *f)
{
	struct fy_generic_builder_cfg cfg = { .flags = FYGBCF_SCOPE_LEADER };
	struct fy_generic_builder *gb = fy_generic_builder_create(&cfg);
	struct fyai_transport_error er;

	FYAI_TCHECK(gb);
	FYAI_TCHECK(!fyai_transport_error_parse(gb, f->data, f->len, &er));
	fy_generic_builder_destroy(gb);
	return er.code;
}

/* Tests. */

int transport_server_headers_build(void)
{
	struct fyai_transport_grant g = { 0 };
	struct fyai_transport_request rq = {
		.profile = "p", .content_type = "application/json",
		.accept = "text/event-stream",
	};
	struct curl_slist *l, *it;
	bool bearer = false, key = false, ver = false, ct = false, expect = false;
	bool session = false;
	struct fyai_transport_profile_spec go = {
		.name = "go", .url = "https://go.example/v1/chat",
		.auth = FYAI_TA_BEARER, .credential = "env:K",
		.session_header = "x-opencode-session",
	};
	static const char id[] = "0123456789abcdef0123456789abcdef";

	FYAI_TCHECK(!fyai_transport_grant_add(&g, "b", "https://a.example/", NULL,
					      NULL, FYAI_TA_BEARER, NULL, "env:K"));
	FYAI_TCHECK(!fyai_transport_grant_add(&g, "h", "https://a.example/", NULL,
					      NULL, FYAI_TA_HEADER, "x-api-key", "env:K"));
	FYAI_TCHECK(!fyai_transport_grant_add_header(&g, "h", "anthropic-version", "2023-06-01"));

	FYAI_TCHECK(!fyai_transport_headers_build(fyai_transport_grant_find(&g, "b"),
						  &rq, "sekret", &l));
	for (it = l; it; it = it->next) {
		bearer |= !strcmp(it->data, "Authorization: Bearer sekret");
		ct |= !strcmp(it->data, "Content-Type: application/json");
		expect |= !strcmp(it->data, "Expect:");
	}
	FYAI_TCHECK(bearer && ct && expect);
	curl_slist_free_all(l);

	FYAI_TCHECK(!fyai_transport_grant_add_spec(&g, &go));
	rq.conversation_id = id;
	FYAI_TCHECK(!fyai_transport_headers_build(fyai_transport_grant_find(&g, "go"),
						  &rq, "sekret", &l));
	for (it = l; it; it = it->next)
		session |= !strcmp(it->data,
			"x-opencode-session: 0123456789abcdef0123456789abcdef");
	FYAI_TCHECK(session);
	curl_slist_free_all(l);
	rq.conversation_id = NULL;
	FYAI_TCHECK(fyai_transport_headers_build(fyai_transport_grant_find(&g, "go"),
						 &rq, "sekret", &l) == -EINVAL);
	rq.conversation_id = id;
	FYAI_TCHECK(fyai_transport_headers_build(fyai_transport_grant_find(&g, "b"),
						 &rq, "sekret", &l) == -EINVAL);
	rq.conversation_id = NULL;

	FYAI_TCHECK(!fyai_transport_headers_build(fyai_transport_grant_find(&g, "h"),
						  &rq, "sekret", &l));
	for (it = l; it; it = it->next) {
		key |= !strcmp(it->data, "x-api-key: sekret");
		ver |= !strcmp(it->data, "anthropic-version: 2023-06-01");
	}
	FYAI_TCHECK(key && ver);
	curl_slist_free_all(l);

	/* A credential cannot carry a second header line. */
	FYAI_TCHECK(fyai_transport_headers_build(fyai_transport_grant_find(&g, "b"),
						 &rq, "a\r\nX: y", &l) == -EINVAL);
	FYAI_TCHECK(fyai_transport_headers_build(fyai_transport_grant_find(&g, "b"),
						 &rq, "", &l) == -EINVAL);
	FYAI_TCHECK(!l);

	/* A fixed header cannot replace the authentication or repeat itself. */
	FYAI_TCHECK(fyai_transport_grant_add_header(&g, "h", "X-Api-Key", "z") == -EINVAL);
	FYAI_TCHECK(fyai_transport_grant_add_header(&g, "h", "Authorization", "z") == -EINVAL);
	FYAI_TCHECK(fyai_transport_grant_add_header(&g, "h", "anthropic-version", "2") == -EINVAL);
	FYAI_TCHECK(fyai_transport_grant_add_header(&g, "h", "X-A", "a\nb") == -EINVAL);
	FYAI_TCHECK(fyai_transport_grant_add_header(&g, "nope", "X-A", "a") == -ENOENT);
	fyai_transport_grant_clear(&g);
	return 0;
}

int transport_server_streams_response(void)
{
	struct server_test t;
	struct tmock m;
	struct agent a;
	const struct frame *st;
	struct fy_generic_builder_cfg cfg = { .flags = FYGBCF_SCOPE_LEADER };
	struct fy_generic_builder *gb;
	struct fyai_transport_response rs;
	char seen[8192];

	server_test_setup(&t);
	tmock_start(&m, TMOCK_SMALL);
	agent_open(&t, &a, m.port, true);
	send_request(&a, "POST", "application/json", "{\"model\":\"m1\",\"x\":1}");
	FYAI_TCHECK(agent_wait(&a, has_terminal));

	FYAI_TCHECK(a.nframes == 3 && a.seq_ok);
	FYAI_TCHECK(a.frames[0].kind == FYAI_TK_RESP_START);
	FYAI_TCHECK(a.frames[1].kind == FYAI_TK_RESP_BODY && a.frames[1].len == 5);
	FYAI_TCHECK(!memcmp(a.frames[1].data, "hello", 5));
	FYAI_TCHECK(a.frames[2].kind == FYAI_TK_RESP_END);
	st = agent_frame(&a, FYAI_TK_RESP_START);
	gb = fy_generic_builder_create(&cfg);
	FYAI_TCHECK(gb);
	FYAI_TCHECK(!fyai_transport_response_parse(gb, st->data, st->len, &rs));
	FYAI_TCHECK(rs.status == 200 && rs.retry_after_s == 7);
	FYAI_TCHECK(!strcmp(rs.content_type, "text/plain"));
	FYAI_TCHECK(!strcmp(rs.tag, "chat") && !strcmp(rs.model, "m1"));
	/* The two rate-limit headers are reported, the other is not. */
	FYAI_TCHECK(rs.rate_limit.count == 2);
	FYAI_TCHECK(!strcmp(rs.rate_limit.item[0].name, "x-ratelimit-remaining-requests"));
	FYAI_TCHECK(!strcmp(rs.rate_limit.item[0].value, "99"));
	FYAI_TCHECK(!strcmp(rs.rate_limit.item[1].name, "anthropic-ratelimit-requests-limit"));
	fy_generic_builder_destroy(gb);
	FYAI_TCHECK(!fyai_transport_server_active(a.srv));

	/* The provider saw the fixed header, the body, and the type. */
	tmock_report(&m, seen, sizeof(seen));
	FYAI_TCHECK(strstr(seen, "POST /v1/x HTTP/1.1"));
	FYAI_TCHECK(strcasestr(seen, "X-Version: 2"));
	FYAI_TCHECK(strcasestr(seen, "Content-Type: application/json"));
	FYAI_TCHECK(strcasestr(seen, "Accept: text/event-stream"));
	FYAI_TCHECK(!strcasestr(seen, "Expect:"));
	FYAI_TCHECK(strstr(seen, "{\"model\":\"m1\",\"x\":1}"));
	agent_close(&t, &a);
	tmock_stop(&m);
	server_test_teardown(&t);
	return 0;
}

/* A profile without authentication sends no credential, whatever the agent does. */
int transport_server_no_credential_for_no_auth(void)
{
	struct server_test t;
	struct tmock m;
	struct agent a;
	char seen[8192];

	server_test_setup(&t);
	tmock_start(&m, TMOCK_SMALL);
	agent_open(&t, &a, m.port, false);
	send_request(&a, "POST", "application/json", "{}");
	FYAI_TCHECK(agent_wait(&a, has_terminal));
	FYAI_TCHECK(agent_has(&a, FYAI_TK_RESP_END));
	tmock_report(&m, seen, sizeof(seen));
	FYAI_TCHECK(!strcasestr(seen, "authorization"));
	FYAI_TCHECK(!strstr(seen, "sekret"));
	FYAI_TCHECK(!strcasestr(seen, "proxy"));
	agent_close(&t, &a);
	tmock_stop(&m);
	server_test_teardown(&t);
	return 0;
}

/* Without credit the transfer pauses; credit resumes it, in order and whole. */
int transport_server_credit_bounds_stream(void)
{
	struct server_test t;
	struct tmock m;
	struct agent a;

	server_test_setup(&t);
	tmock_start(&m, TMOCK_BIG);
	agent_open(&t, &a, m.port, false);
	send_request(&a, "POST", "application/json", "{}");
	FYAI_TCHECK(agent_wait(&a, has_body_credit_limit));

	/*
	 * The window is full: wait until the server says that the transfer is
	 * paused, which is a state and not a time, and then it must not have sent
	 * more than the credit.
	 */
	FYAI_TCHECK(agent_wait(&a, server_paused));
	agent_drain(&a);
	FYAI_TCHECK(a.body_bytes <= FYAI_TRANSPORT_INITIAL_CREDIT);
	FYAI_TCHECK(!agent_terminal(&a));

	send_credit(&a, BIG_BODY);
	FYAI_TCHECK(agent_wait(&a, has_terminal));
	FYAI_TCHECK(agent_has(&a, FYAI_TK_RESP_END));
	FYAI_TCHECK(a.body_bytes == BIG_BODY && a.seq_ok);
	agent_close(&t, &a);
	tmock_stop(&m);
	server_test_teardown(&t);
	return 0;
}

int transport_server_cancel_request(void)
{
	struct server_test t;
	struct tmock m;
	struct agent a;
	struct fyai_transport_hdr h = {
		.kind = FYAI_TK_CANCEL, .exec_id = 7, .request_id = 1,
	};

	server_test_setup(&t);
	tmock_start(&m, TMOCK_STALL);
	agent_open(&t, &a, m.port, false);
	send_request(&a, "POST", "application/json", "{}");
	FYAI_TCHECK(agent_wait(&a, has_body));
	FYAI_TCHECK(fyai_transport_server_active(a.srv) == 1);
	FYAI_TCHECK(!fyai_transport_send_frame(a.fd, &h, NULL));
	FYAI_TCHECK(agent_wait(&a, has_terminal));
	FYAI_TCHECK(agent_frame(&a, FYAI_TK_RESP_ERROR));
	FYAI_TCHECK(error_code(agent_frame(&a, FYAI_TK_RESP_ERROR)) == -2);
	FYAI_TCHECK(!fyai_transport_server_active(a.srv));
	agent_close(&t, &a);
	tmock_stop(&m);
	server_test_teardown(&t);
	return 0;
}

static bool transfer_gone(const struct agent *a)
{
	return !fyai_transport_server_active(a->srv);
}

/* An agent that goes away takes its transfers with it. */
int transport_server_channel_close_cancels(void)
{
	struct server_test t;
	struct tmock m;
	struct agent a;

	server_test_setup(&t);
	tmock_start(&m, TMOCK_STALL);
	agent_open(&t, &a, m.port, false);
	send_request(&a, "POST", "application/json", "{}");
	FYAI_TCHECK(agent_wait(&a, has_body));
	FYAI_TCHECK(fyai_transport_server_active(a.srv) == 1);
	close(a.fd);
	a.fd = -1;
	FYAI_TCHECK(agent_wait(&a, transfer_gone));
	FYAI_TCHECK(a.retired == 1);
	agent_close(&t, &a);
	tmock_stop(&m);
	server_test_teardown(&t);
	return 0;
}

int transport_server_connect_failure_is_transient(void)
{
	struct server_test t;
	struct tmock m;
	struct agent a;
	struct fy_generic_builder_cfg cfg = { .flags = FYGBCF_SCOPE_LEADER };
	struct fy_generic_builder *gb;
	struct fyai_transport_error er;
	const struct frame *f;

	server_test_setup(&t);
	/* Nothing listens after the mock exits. */
	tmock_start(&m, TMOCK_SMALL);
	tmock_stop(&m);
	agent_open(&t, &a, m.port, false);
	send_request(&a, "POST", "application/json", "{}");
	FYAI_TCHECK(agent_wait(&a, has_terminal));
	f = agent_frame(&a, FYAI_TK_RESP_ERROR);
	FYAI_TCHECK(f);
	gb = fy_generic_builder_create(&cfg);
	FYAI_TCHECK(gb);
	FYAI_TCHECK(!fyai_transport_error_parse(gb, f->data, f->len, &er));
	FYAI_TCHECK(er.code == CURLE_COULDNT_CONNECT && er.transient);
	fy_generic_builder_destroy(gb);
	agent_close(&t, &a);
	m.report = open("/dev/null", O_RDONLY);
	server_test_teardown(&t);
	return 0;
}

/* A request that names anything but a profile is refused, and nothing is sent. */
int transport_server_refuses_bad_requests(void)
{
	struct server_test t;
	struct tmock m;
	struct agent a;
	char seen[64];
	const char *const bad[] = {
		"{\"profile\":\"main\",\"url\":\"http://evil.example/\"}",
		"{\"profile\":\"main\",\"headers\":{\"Authorization\":\"x\"}}",
		"{\"profile\":\"main\",\"proxy\":\"http://p/\"}",
		"{\"profile\":\"main\",\"method\":\"DELETE\"}",
		"{\"profile\":\"main\",\"content_type\":\"text/x\\r\\nX: y\"}",
		"{\"profile\":\"main\",\"conversation_id\":\"short\"}",
		"{\"profile\":\"main\",\"conversation_id\":\"0123456789abcdef0123456789ABCDEF\"}",
		"{\"profile\":\"other\"}",
		"{\"method\":\"POST\"}",
		"[1]",
		"not json",
	};
	unsigned int i;

	server_test_setup(&t);
	tmock_start(&m, TMOCK_SMALL);
	for (i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
		agent_open(&t, &a, m.port, false);
		send_raw_request(&a, bad[i], "{}");
		FYAI_TCHECK(agent_wait(&a, has_terminal));
		FYAI_TCHECK(agent_has(&a, FYAI_TK_RESP_ERROR));
		FYAI_TCHECK(!agent_has(&a, FYAI_TK_RESP_START));
		FYAI_TCHECK(error_code(agent_frame(&a, FYAI_TK_RESP_ERROR)) == -1);
		FYAI_TCHECK(!fyai_transport_server_active(a.srv));
		agent_close(&t, &a);
	}

	/* A model other than the granted one is refused. */
	agent_open(&t, &a, m.port, true);
	send_request(&a, "POST", "application/json", "{\"model\":\"m2\"}");
	FYAI_TCHECK(agent_wait(&a, has_terminal));
	FYAI_TCHECK(agent_has(&a, FYAI_TK_RESP_ERROR));
	agent_close(&t, &a);
	agent_open(&t, &a, m.port, true);
	send_request(&a, "POST", "application/json", "{\"nomodel\":1}");
	FYAI_TCHECK(agent_wait(&a, has_terminal));
	FYAI_TCHECK(agent_has(&a, FYAI_TK_RESP_ERROR));
	agent_close(&t, &a);

	/* The provider was never contacted. */
	FYAI_TCHECK(!tmock_report_nonblock(&m, seen, sizeof(seen)));
	tmock_stop(&m);
	server_test_teardown(&t);
	return 0;
}

/* A process with a copy of the descriptor cannot get a request served. */
int transport_server_ignores_copied_descriptor(void)
{
	struct server_test t;
	struct tmock m;
	struct agent a;
	struct fyai_transport_request rq = {
		.profile = "main", .content_type = "application/json",
		.body = (const uint8_t *)"{}", .body_len = 2,
	};
	struct fy_generic_builder_cfg cfg = { .flags = FYGBCF_SCOPE_LEADER };
	struct fy_generic_builder *gb;
	struct fyai_event_loop *el;
	fyai_event_ms_t end;
	uint8_t *p;
	size_t n;
	pid_t child;
	int st;

	server_test_setup(&t);
	tmock_start(&m, TMOCK_SMALL);
	agent_open(&t, &a, m.port, false);
	child = fork();
	FYAI_TCHECK(child >= 0);
	if (!child) {
		gb = fy_generic_builder_create(&cfg);

		if (!gb || fyai_transport_request_encode(gb, &rq, &p, &n))
			_exit(1);
		_exit(fyai_transport_send_message(a.fd, FYAI_TK_REQUEST, 7, 1,
						  p, n) ? 2 : 0);
	}
	FYAI_TCHECK(waitpid(child, &st, 0) == child && WIFEXITED(st) && !WEXITSTATUS(st));

	end = fyai_event_now_ms() + tmock_bound_ms();
	el = a.el;
	while (!a.rejected && fyai_event_now_ms() < end)
		FYAI_TCHECK(fyai_event_loop_step(el, 20) >= 0);
	FYAI_TCHECK(a.rejected == 1);
	agent_drain(&a);
	FYAI_TCHECK(!a.nframes);
	FYAI_TCHECK(!fyai_transport_server_active(a.srv));

	/* The registered agent is still served afterwards. */
	send_request(&a, "POST", "application/json", "{}");
	FYAI_TCHECK(agent_wait(&a, has_terminal));
	FYAI_TCHECK(agent_has(&a, FYAI_TK_RESP_END));
	agent_close(&t, &a);
	tmock_stop(&m);
	server_test_teardown(&t);
	return 0;
}

#define RL_ADD(rl, lit) fyai_transport_ratelimit_add((rl), (lit), strlen(lit))

int transport_server_ratelimit_codec(void)
{
	struct fyai_transport_ratelimit rl = { 0 };
	struct fyai_transport_response in = { .status = 200, .retry_after_s = -1 }, out;
	struct fy_generic_builder_cfg cfg = { .flags = FYGBCF_SCOPE_LEADER };
	struct fy_generic_builder *gb = fy_generic_builder_create(&cfg);
	const char *json;
	char line[512];
	unsigned int i;

	FYAI_TCHECK(gb);
	FYAI_TCHECK(fyai_transport_ratelimit_header("X-RateLimit-Limit", strlen("X-RateLimit-Limit")));
	FYAI_TCHECK(fyai_transport_ratelimit_header("anthropic-ratelimit-tokens-reset", strlen("anthropic-ratelimit-tokens-reset")));
	FYAI_TCHECK(fyai_transport_ratelimit_header("RateLimit-Policy", strlen("RateLimit-Policy")));
	FYAI_TCHECK(!fyai_transport_ratelimit_header("Retry-After", strlen("Retry-After")));
	FYAI_TCHECK(!fyai_transport_ratelimit_header("X-RateLimit-", strlen("X-RateLimit-")));
	FYAI_TCHECK(!fyai_transport_ratelimit_header("X-Other", strlen("X-Other")));

	/* Names go to lower case; values are trimmed and otherwise unchanged. */
	FYAI_TCHECK(RL_ADD(&rl, "X-RateLimit-Reset:  1s \r\n"));
	FYAI_TCHECK(!strcmp(rl.item[0].name, "x-ratelimit-reset"));
	FYAI_TCHECK(!strcmp(rl.item[0].value, "1s"));
	FYAI_TCHECK(!RL_ADD(&rl, "X-Other: 1\r\n"));
	FYAI_TCHECK(!RL_ADD(&rl, "no colon here"));

	/* An over-long value is dropped, not cut. */
	memset(line, 'v', sizeof(line));
	memcpy(line, "X-RateLimit-Big: ", 17);
	FYAI_TCHECK(!fyai_transport_ratelimit_add(&rl, line, sizeof(line)));
	FYAI_TCHECK(rl.count == 1);

	/* A full table drops the rest. */
	for (i = 1; i < FYAI_TRANSPORT_RL_MAX; i++)
		FYAI_TCHECK(RL_ADD(&rl, "X-RateLimit-N: 1"));
	FYAI_TCHECK(!RL_ADD(&rl, "X-RateLimit-N: 1"));
	FYAI_TCHECK(rl.count == FYAI_TRANSPORT_RL_MAX);

	in.rate_limit = rl;
	json = fyai_transport_response_encode(gb, &in);
	FYAI_TCHECK(json);
	FYAI_TCHECK(!fyai_transport_response_parse(gb, (const uint8_t *)json, strlen(json), &out));
	/* A repeated name is one key in the mapping. */
	FYAI_TCHECK(out.rate_limit.count == 2);
	FYAI_TCHECK(!strcmp(out.rate_limit.item[0].name, "x-ratelimit-reset"));
	fy_generic_builder_destroy(gb);
	return 0;
}

/* The transport records a limit and a 429, and does nothing else about them. */
int transport_server_records_ratelimit(void)
{
	struct server_test t;
	struct fyai_transport_ratelimit_record rec;
	struct fy_generic_builder_cfg cfg = { .flags = FYGBCF_SCOPE_LEADER };
	struct fy_generic_builder *gb;
	struct fyai_transport_response rs;
	char url[64], seen[8192];
	struct tmock m;
	struct agent a;

	server_test_setup(&t);
	tmock_start(&m, TMOCK_LIMITED);
	agent_open(&t, &a, m.port, false);
	snprintf(url, sizeof(url), "http://127.0.0.1:%d/v1/x", m.port);
	FYAI_TCHECK(!fyai_transport_server_ratelimit(a.srv, url, &rec));
	send_request(&a, "POST", "application/json", "{}");
	FYAI_TCHECK(agent_wait(&a, has_terminal));

	/* The 429 is the response: no retry, no error, and the body arrives. */
	FYAI_TCHECK(a.nframes == 3 && a.seq_ok);
	FYAI_TCHECK(a.frames[0].kind == FYAI_TK_RESP_START);
	FYAI_TCHECK(a.frames[1].kind == FYAI_TK_RESP_BODY);
	FYAI_TCHECK(a.frames[2].kind == FYAI_TK_RESP_END);
	gb = fy_generic_builder_create(&cfg);
	FYAI_TCHECK(gb);
	FYAI_TCHECK(!fyai_transport_response_parse(gb, a.frames[0].data,
						   a.frames[0].len, &rs));
	FYAI_TCHECK(rs.status == 429 && rs.retry_after_s == 3);
	FYAI_TCHECK(rs.rate_limit.count == 2);
	fy_generic_builder_destroy(gb);

	FYAI_TCHECK(fyai_transport_server_ratelimit(a.srv, url, &rec));
	FYAI_TCHECK(rec.status == 429 && rec.retry_after_s == 3);
	FYAI_TCHECK(rec.rl.count == 2);
	FYAI_TCHECK(!strcmp(rec.rl.item[0].name, "x-ratelimit-remaining-requests"));
	FYAI_TCHECK(!strcmp(rec.rl.item[1].name, "ratelimit-reset"));
	FYAI_TCHECK(rec.when_ms > 0);
	FYAI_TCHECK(!fyai_transport_server_ratelimit(a.srv, "http://other/", &rec));

	/* The provider saw one request only. */
	tmock_report(&m, seen, sizeof(seen));
	FYAI_TCHECK(strstr(seen, "POST /v1/x"));
	agent_close(&t, &a);
	tmock_stop(&m);
	server_test_teardown(&t);
	return 0;
}

/*
 * A configuration or catalogue change replaces the profiles. A request in
 * flight keeps its snapshot, a later request sees the new endpoint, and a
 * profile that the new set lacks is refused.
 */
int transport_server_reload_profiles(void)
{
	struct server_test t;
	struct fyai_transport_grant other = { 0 };
	struct fyai_transport_hdr cancel = {
		.kind = FYAI_TK_CANCEL, .exec_id = 7, .request_id = 1,
	};
	struct fy_generic_builder_cfg cfg = { .flags = FYGBCF_SCOPE_LEADER };
	struct fy_generic_builder *gb;
	struct fyai_transport_response rs;
	struct tmock m1, m2;
	struct agent a;
	char seen[8192];

	server_test_setup(&t);
	tmock_start(&m1, TMOCK_STALL);
	tmock_start(&m2, TMOCK_SMALL);
	agent_open(&t, &a, m1.port, false);
	send_request(&a, "POST", "application/json", "{}");
	FYAI_TCHECK(agent_wait(&a, has_body));
	FYAI_TCHECK(fyai_transport_server_active(a.srv) == 1);

	profiles_set(a.srv, m2.port, "second", false);
	FYAI_TCHECK(fyai_transport_server_active(a.srv) == 1);
	FYAI_TCHECK(!fyai_transport_send_frame(a.fd, &cancel, NULL));
	FYAI_TCHECK(agent_wait(&a, has_terminal));
	FYAI_TCHECK(error_code(agent_frame(&a, FYAI_TK_RESP_ERROR)) == -2);
	FYAI_TCHECK(!fyai_transport_server_active(a.srv));

	/* The next request goes to the new endpoint. */
	agent_reset(&a);
	send_request(&a, "POST", "application/json", "{}");
	FYAI_TCHECK(agent_wait(&a, has_terminal));
	FYAI_TCHECK(agent_has(&a, FYAI_TK_RESP_END));
	gb = fy_generic_builder_create(&cfg);
	FYAI_TCHECK(gb);
	FYAI_TCHECK(!fyai_transport_response_parse(gb, a.frames[0].data,
						   a.frames[0].len, &rs));
	FYAI_TCHECK(!strcmp(rs.tag, "second"));
	fy_generic_builder_destroy(gb);
	tmock_report(&m2, seen, sizeof(seen));
	FYAI_TCHECK(strstr(seen, "POST /v1/x"));

	/* A set without the profile refuses it. */
	FYAI_TCHECK(!fyai_transport_grant_add(&other, "elsewhere",
					      "https://a.example/", NULL, NULL,
					      FYAI_TA_NONE, NULL, NULL));
	FYAI_TCHECK(!fyai_transport_server_set_profiles(a.srv, &other));
	agent_reset(&a);
	send_request(&a, "POST", "application/json", "{}");
	FYAI_TCHECK(agent_wait(&a, has_terminal));
	FYAI_TCHECK(error_code(agent_frame(&a, FYAI_TK_RESP_ERROR)) == -1);
	agent_close(&t, &a);
	tmock_stop(&m1);
	tmock_stop(&m2);
	server_test_teardown(&t);
	return 0;
}

/*
 * The profile set has two profiles, and the execution is granted one. It can
 * name only that one, whatever the set holds; a grant change applies to the
 * next request; an empty grant reaches nothing.
 */
int transport_server_enforces_grant(void)
{
	struct server_test t;
	const struct fyai_transport_allow both[] = {
		{ "main", NULL }, { "side", NULL },
	};
	struct tmock m;
	struct agent a;

	server_test_setup(&t);
	tmock_start_many(&m, TMOCK_SMALL);
	agent_open(&t, &a, m.port, false);
	FYAI_TCHECK(served(&a, "main", "{}"));
	FYAI_TCHECK(!served(&a, "side", "{}"));
	FYAI_TCHECK(error_code(agent_frame(&a, FYAI_TK_RESP_ERROR)) == -1);

	FYAI_TCHECK(!fyai_transport_server_set_grant(a.srv, 7, both, 2));
	FYAI_TCHECK(served(&a, "side", "{}"));
	FYAI_TCHECK(served(&a, "main", "{}"));

	FYAI_TCHECK(!fyai_transport_server_set_grant(a.srv, 7, NULL, 0));
	FYAI_TCHECK(!served(&a, "main", "{}"));
	FYAI_TCHECK(!served(&a, "side", "{}"));
	agent_close(&t, &a);
	tmock_stop(&m);
	server_test_teardown(&t);
	return 0;
}

/* A grant can narrow the model of a profile; it cannot widen it. */
int transport_server_narrows_model(void)
{
	struct server_test t;
	const struct fyai_transport_allow narrow[] = { { "main", "m1" } };
	const struct fyai_transport_allow widen[] = { { "main", "m2" } };
	struct tmock m;
	struct agent a;

	server_test_setup(&t);
	/* The profile takes any model; the grant allows m1. */
	tmock_start_many(&m, TMOCK_SMALL);
	agent_open(&t, &a, m.port, false);
	FYAI_TCHECK(!fyai_transport_server_set_grant(a.srv, 7, narrow, 1));
	FYAI_TCHECK(!served(&a, "main", "{\"model\":\"m2\"}"));
	FYAI_TCHECK(!served(&a, "main", "{\"other\":1}"));
	FYAI_TCHECK(served(&a, "main", "{\"model\":\"m1\"}"));
	agent_close(&t, &a);
	tmock_stop(&m);

	/* The profile is pinned to m1; a grant for m2 does not widen it. */
	tmock_start_many(&m, TMOCK_SMALL);
	agent_open(&t, &a, m.port, true);
	FYAI_TCHECK(served(&a, "main", "{\"model\":\"m1\"}"));
	FYAI_TCHECK(!fyai_transport_server_set_grant(a.srv, 7, widen, 1));
	FYAI_TCHECK(!served(&a, "main", "{\"model\":\"m2\"}"));
	FYAI_TCHECK(!served(&a, "main", "{\"model\":\"m1\"}"));
	agent_close(&t, &a);
	tmock_stop(&m);
	server_test_teardown(&t);
	return 0;
}

/* The transport adds the credential; the request cannot carry one. */
int transport_server_injects_credential(void)
{
	struct server_test t;
	struct tmock m;
	struct agent a;
	char seen[8192];

	server_test_setup(&t);
	tmock_start_many(&m, TMOCK_SMALL);
	agent_open(&t, &a, m.port, false);
	profiles_set_auth(a.srv, m.port);
	agent_grant_both(&a);

	FYAI_TCHECK(served(&a, "main", "{}"));
	tmock_report_nonblock(&m, seen, sizeof(seen));
	FYAI_TCHECK(strcasestr(seen, "Authorization: Bearer sekret\r\n"));

	FYAI_TCHECK(served(&a, "side", "{}"));
	tmock_report_nonblock(&m, seen, sizeof(seen));
	FYAI_TCHECK(strcasestr(seen, "X-Api-Key: sekret\r\n"));
	FYAI_TCHECK(!strcasestr(seen, "Authorization:"));
	agent_close(&t, &a);
	tmock_stop(&m);
	server_test_teardown(&t);
	return 0;
}

static bool prepare_started(const struct agent *a)
{
	const struct server_test *t = a->userdata;

	return t->prep.started == 1;
}

/* A source derives header lines from its credential; they reach the wire. */
int transport_server_credential_adds_headers(void)
{
	struct server_test t;
	struct fyai_transport_grant grant = { 0 };
	struct tmock m;
	struct agent a;
	char seen[8192], url[64];

	server_test_setup(&t);
	tmock_start_many(&m, TMOCK_SMALL);
	agent_open(&t, &a, m.port, false);
	snprintf(url, sizeof(url), "http://127.0.0.1:%d/v1/x", m.port);
	FYAI_TCHECK(!fyai_transport_grant_add(&grant, "main", url, NULL, NULL,
					      FYAI_TA_BEARER, NULL, "mem:acct"));
	FYAI_TCHECK(!fyai_transport_server_set_profiles(a.srv, &grant));
	FYAI_TCHECK(served(&a, "main", "{}"));
	tmock_report_nonblock(&m, seen, sizeof(seen));
	FYAI_TCHECK(strcasestr(seen, "Authorization: Bearer sekret\r\n"));
	FYAI_TCHECK(strcasestr(seen, "X-Account: acct-1\r\n"));
	agent_close(&t, &a);
	tmock_stop(&m);
	server_test_teardown(&t);
	return 0;
}

/* A request waits for its credential, and runs when the work ends. */
int transport_server_parks_until_prepared(void)
{
	struct server_test t;
	struct tmock m;
	struct agent a;
	char seen[8192];

	server_test_setup(&t);
	t.prep.mode = 1;
	tmock_start_many(&m, TMOCK_SMALL);
	agent_open(&t, &a, m.port, false);
	profiles_set_auth(a.srv, m.port);
	fyai_transport_server_set_prepare(a.srv, prepare_cb);
	send_request(&a, "POST", "application/json", "{}");
	FYAI_TCHECK(agent_wait(&a, prepare_started));
	FYAI_TCHECK(!a.nframes);
	FYAI_TCHECK(fyai_transport_server_active(a.srv) == 1);
	FYAI_TCHECK(!tmock_report_nonblock(&m, seen, sizeof(seen)));

	fyai_transport_server_prepared(a.srv);
	FYAI_TCHECK(agent_wait(&a, has_terminal));
	FYAI_TCHECK(agent_frame(&a, FYAI_TK_RESP_END));
	tmock_report_nonblock(&m, seen, sizeof(seen));
	FYAI_TCHECK(strcasestr(seen, "Authorization: Bearer sekret\r\n"));
	agent_close(&t, &a);
	tmock_stop(&m);
	server_test_teardown(&t);
	return 0;
}

static unsigned int count_of(const char *text, const char *needle)
{
	unsigned int n = 0;

	for (; (text = strstr(text, needle)); text += strlen(needle))
		n++;
	return n;
}

static void rejection_begin(struct server_test *t, struct tmock *m,
			    struct agent *a, int mode)
{
	server_test_setup(t);
	t->cred_value = "stale";
	t->rej.mode = mode;
	tmock_start_many(m, TMOCK_AUTH);
	agent_open(t, a, m->port, false);
	profiles_set_auth(a->srv, m->port);
	fyai_transport_server_set_reject(a->srv, reject_cb);
	send_request(a, "POST", "application/json", "{}");
}

static void rejection_end(struct server_test *t, struct tmock *m,
			  struct agent *a)
{
	agent_close(t, a);
	server_test_teardown(t);
	tmock_stop(m);
}

static bool rejected_once(const struct agent *a)
{
	const struct server_test *t = a->userdata;

	return t->rej.calls == 1;
}

static long start_status(struct agent *a)
{
	struct fy_generic_builder_cfg cfg = { .flags = FYGBCF_SCOPE_LEADER };
	struct fy_generic_builder *gb = fy_generic_builder_create(&cfg);
	struct fyai_transport_response rs;
	long status;

	FYAI_TCHECK(gb);
	FYAI_TCHECK(a->frames[0].kind == FYAI_TK_RESP_START);
	FYAI_TCHECK(!fyai_transport_response_parse(gb, a->frames[0].data,
						   a->frames[0].len, &rs));
	status = rs.status;
	fy_generic_builder_destroy(gb);
	return status;
}

/* A 401 renews the credential and the request runs again; the agent sees 200 only. */
int transport_server_rejection_retries_once(void)
{
	struct server_test t;
	struct tmock m;
	struct agent a;
	char seen[16384];

	rejection_begin(&t, &m, &a, 0);
	FYAI_TCHECK(agent_wait(&a, has_terminal));
	FYAI_TCHECK(a.nframes == 3 && a.seq_ok);
	FYAI_TCHECK(start_status(&a) == 200);
	FYAI_TCHECK(a.frames[1].kind == FYAI_TK_RESP_BODY);
	FYAI_TCHECK(a.frames[2].kind == FYAI_TK_RESP_END);
	FYAI_TCHECK(t.rej.calls == 1);
	FYAI_TCHECK(t.rej.tag == fyai_transport_credential_tag("stale"));
	tmock_report_nonblock(&m, seen, sizeof(seen));
	FYAI_TCHECK(count_of(seen, "POST /v1/x") == 2);
	FYAI_TCHECK(strcasestr(seen, "Authorization: Bearer stale\r\n"));
	FYAI_TCHECK(strcasestr(seen, "Authorization: Bearer fresh\r\n"));
	rejection_end(&t, &m, &a);
	return 0;
}

/* A renewal that takes time holds the request, and nothing reaches the agent. */
int transport_server_rejection_waits_for_renewal(void)
{
	struct server_test t;
	struct tmock m;
	struct agent a;

	rejection_begin(&t, &m, &a, 1);
	FYAI_TCHECK(agent_wait(&a, rejected_once));
	FYAI_TCHECK(!a.nframes);
	FYAI_TCHECK(fyai_transport_server_active(a.srv) == 1);
	/* The request may or may not wait yet; the end of the renewal runs it. */
	t.cred_value = "fresh";
	t.rej.done = true;
	fyai_transport_server_prepared(a.srv);
	FYAI_TCHECK(agent_wait(&a, has_terminal));
	FYAI_TCHECK(start_status(&a) == 200);
	FYAI_TCHECK(t.rej.calls == 1);
	rejection_end(&t, &m, &a);
	return 0;
}

/* A credential that cannot be renewed leaves the 401 as the response. */
int transport_server_rejection_without_renewal_passes(void)
{
	struct server_test t;
	struct tmock m;
	struct agent a;
	char seen[16384];

	rejection_begin(&t, &m, &a, 2);
	FYAI_TCHECK(agent_wait(&a, has_terminal));
	FYAI_TCHECK(start_status(&a) == 401);
	FYAI_TCHECK(agent_frame(&a, FYAI_TK_RESP_BODY));
	FYAI_TCHECK(agent_frame(&a, FYAI_TK_RESP_END));
	tmock_report_nonblock(&m, seen, sizeof(seen));
	FYAI_TCHECK(count_of(seen, "POST /v1/x") == 1);
	rejection_end(&t, &m, &a);
	return 0;
}

/* A credential that is rejected again after a renewal is not renewed again. */
int transport_server_second_rejection_passes(void)
{
	struct server_test t;
	struct tmock m;
	struct agent a;
	char seen[16384];

	rejection_begin(&t, &m, &a, 3);
	FYAI_TCHECK(agent_wait(&a, has_terminal));
	FYAI_TCHECK(start_status(&a) == 401);
	FYAI_TCHECK(t.rej.calls == 1);
	tmock_report_nonblock(&m, seen, sizeof(seen));
	FYAI_TCHECK(count_of(seen, "POST /v1/x") == 2);
	rejection_end(&t, &m, &a);
	return 0;
}

/* A credential that cannot be prepared ends the request with an error. */
int transport_server_prepare_failure_ends_request(void)
{
	struct server_test t;
	struct tmock m;
	struct agent a;
	char seen[8192];

	server_test_setup(&t);
	t.prep.mode = 2;
	tmock_start_many(&m, TMOCK_SMALL);
	agent_open(&t, &a, m.port, false);
	profiles_set_auth(a.srv, m.port);
	fyai_transport_server_set_prepare(a.srv, prepare_cb);
	send_request(&a, "POST", "application/json", "{}");
	FYAI_TCHECK(agent_wait(&a, prepare_started));
	fyai_transport_server_prepared(a.srv);
	FYAI_TCHECK(agent_wait(&a, has_terminal));
	FYAI_TCHECK(agent_frame(&a, FYAI_TK_RESP_ERROR));
	FYAI_TCHECK(!agent_has(&a, FYAI_TK_RESP_END));
	FYAI_TCHECK(!fyai_transport_server_active(a.srv));
	FYAI_TCHECK(!tmock_report_nonblock(&m, seen, sizeof(seen)));
	agent_close(&t, &a);
	tmock_stop(&m);
	server_test_teardown(&t);
	return 0;
}

/* A cancel reaches a request that waits, and the end of the work skips it. */
int transport_server_cancel_while_parked(void)
{
	struct server_test t;
	struct fyai_transport_hdr h = {
		.kind = FYAI_TK_CANCEL, .exec_id = 7, .request_id = 1,
	};
	struct tmock m;
	struct agent a;

	server_test_setup(&t);
	t.prep.mode = 1;
	tmock_start_many(&m, TMOCK_SMALL);
	agent_open(&t, &a, m.port, false);
	profiles_set_auth(a.srv, m.port);
	fyai_transport_server_set_prepare(a.srv, prepare_cb);
	send_request(&a, "POST", "application/json", "{}");
	FYAI_TCHECK(agent_wait(&a, prepare_started));
	FYAI_TCHECK(!fyai_transport_send_frame(a.fd, &h, NULL));
	FYAI_TCHECK(agent_wait(&a, has_terminal));
	FYAI_TCHECK(error_code(agent_frame(&a, FYAI_TK_RESP_ERROR)) == -2);
	FYAI_TCHECK(!fyai_transport_server_active(a.srv));

	fyai_transport_server_prepared(a.srv);
	FYAI_TCHECK(a.nframes == 1);
	agent_close(&t, &a);
	tmock_stop(&m);
	server_test_teardown(&t);
	return 0;
}
