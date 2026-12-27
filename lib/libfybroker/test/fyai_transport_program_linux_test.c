/* SPDX-License-Identifier: MIT */
/*
 * The program profiles, the tap, the admission by pidfd and the additive
 * profiles of the server, with its client on the same event loop.
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "fyai_pidfd.h"
#include "fyai_test.h"
#include "fyai_test_registry.h"
#include "fyai_transport_env.h"
#include "fyai_transport_sock.h"
#include "fyai_transport_mock.h"
#include "fyai_transport_rig.h"

FYAI_TEST_ENTRY(transport_program, streams_reply, program_streams_reply)
FYAI_TEST_ENTRY(transport_program, failures, program_failures)
FYAI_TEST_ENTRY(transport_program, cancel_and_exchange_end, program_cancel)
FYAI_TEST_ENTRY(transport_program, reply_beyond_credit, program_beyond_credit)
FYAI_TEST_ENTRY(transport_program, tap_redacts, program_tap_redacts)
FYAI_TEST_ENTRY(transport_program, tap_raw_wire, program_tap_raw_wire)
FYAI_TEST_ENTRY(transport_program, tap_wire_with_nul, program_tap_nul)
FYAI_TEST_ENTRY(transport_program, profiles_add_up, program_profiles_add_up)
FYAI_TEST_ENTRY(transport_program, admits_by_pidfd, program_admits_by_pidfd)

#define SECRET "sk-verysecretvalue"

/* A growing text that records what a callback saw. */
struct record {
	char text[65536];
	size_t len;
};

struct prog_test {
	struct transport_env env;
	struct rig rig;

	/* the server keeps a pointer to these */
	struct fyai_transport_program_ops ops;
	struct fyai_transport_tap tap;

	/* the program backend */
	struct fyai_transport_program_cb cb;
	char request[256];
	size_t request_len;
	const char *refuse;		/* submit fails with this text */
	bool refuse_silently;
	bool session_seen;		/* submit got the session of before */
	int submits, cancels, destroys, exchange_ends, releases;

	/* the tap */
	unsigned int wants;
	struct record events, wire, traffic;

	/* the client */
	bool ended, started;
	struct fyai_tcall_result result;
	struct fyai_tcall_start start;
	char *body;
	size_t body_len, body_cap;
};

static void record_add(struct record *r, const char *head, const char *data,
		       size_t size)
{
	size_t n = strlen(head);

	if (r->len + n + size + 2 >= sizeof(r->text))
		return;
	memcpy(r->text + r->len, head, n);
	r->len += n;
	r->text[r->len++] = ' ';
	memcpy(r->text + r->len, data, size);
	r->len += size;
	r->text[r->len++] = '\n';
	r->text[r->len] = '\0';
}

static unsigned int tap_wants(void *ud)
{
	return ((struct prog_test *)ud)->wants;
}

static void tap_event(void *ud, uint64_t id, uint64_t req, const char *event,
		      const char *detail)
{
	struct prog_test *t = ud;

	(void)id;
	(void)req;
	record_add(&t->events, event, detail, strlen(detail));
}

static void tap_wire(void *ud, const char *type, const char *data, size_t size)
{
	record_add(&((struct prog_test *)ud)->wire, type, data, size);
}

static void tap_traffic(void *ud, uint64_t id, uint64_t req, const char *type,
			const char *data, size_t size)
{
	(void)id;
	(void)req;
	record_add(&((struct prog_test *)ud)->traffic, type, data, size);
}

static void *prog_submit(void *ud, void **session,
			 const struct fyai_transport_profile *pr,
			 const void *body, size_t len,
			 const struct fyai_transport_program_cb *cb, char **why)
{
	struct prog_test *t = ud;

	FYAI_TCHECK(!strcmp(pr->program, "claude"));
	if (t->refuse || t->refuse_silently) {
		*why = t->refuse ? strdup(t->refuse) : NULL;
		return NULL;
	}
	t->submits++;
	t->session_seen = *session == t;
	*session = t;
	t->cb = *cb;
	t->request_len = len < sizeof(t->request) - 1 ? len :
			 sizeof(t->request) - 1;
	memcpy(t->request, body, t->request_len);
	t->request[t->request_len] = '\0';
	return &t->cb;
}

static void prog_cancel(void *ud, void *request)
{
	struct prog_test *t = ud;

	FYAI_TCHECK(request == &t->cb);
	t->cancels++;
}

static void prog_destroy(void *ud, void *request)
{
	struct prog_test *t = ud;

	FYAI_TCHECK(request == &t->cb);
	t->destroys++;
}

static void prog_exchange_end(void *ud, void **session)
{
	struct prog_test *t = ud;

	(void)session;
	t->exchange_ends++;
}

static void prog_release(void *ud, void **session)
{
	struct prog_test *t = ud;

	*session = NULL;
	t->releases++;
}

static int secret_cred(void *ud, const struct fyai_transport_profile *pr,
		       char **secret, struct curl_slist **extra)
{
	(void)ud;
	(void)pr;
	*extra = NULL;
	*secret = strdup(SECRET);
	return *secret ? 0 : -ENOMEM;
}

/* The server with the tap, and the program backend when @program is set. */
static void prog_server(struct prog_test *t, bool program)
{
	struct fyai_transport_server_cfg cfg = { 0 };

	transport_env_setup(&t->env);
	rig_prepare(&t->rig, fyai_loop_get(t->env.loop));
	t->ops = (struct fyai_transport_program_ops){
		.submit = prog_submit,
		.cancel = prog_cancel,
		.destroy = prog_destroy,
		.exchange_end = prog_exchange_end,
		.release = prog_release,
	};
	t->tap = (struct fyai_transport_tap){
		.wants = tap_wants, .event = tap_event, .wire = tap_wire,
		.traffic = tap_traffic,
	};
	cfg.el = t->rig.el;
	cfg.diag = t->env.diag;
	cfg.pump = t->env.pump;
	cfg.tap = &t->tap;
	cfg.tap_userdata = t;
	cfg.program = program ? &t->ops : NULL;
	cfg.program_userdata = t;
	t->rig.srv = fyai_transport_server_create(&cfg, t->rig.reg, secret_cred,
						  t, NULL, NULL);
	FYAI_TCHECK(t->rig.srv);
}

/* Admit this process with a grant of the profiles "cli" and "web". */
static void prog_admit(struct prog_test *t)
{
	struct fyai_transport_allow allow[] = { { "cli", NULL },
						{ "web", NULL } };
	int sv[2];

	FYAI_TCHECK(!fyai_transport_socketpair(sv));
	FYAI_TCHECK(!fyai_transport_server_admit(t->rig.srv, 7, 0, getpid(),
						 getuid(), sv[1], allow, 2,
						 NULL));
	t->rig.client = fyai_tclient_open(t->rig.el, t->env.diag, sv[0], 7);
	FYAI_TCHECK(t->rig.client);
}

static void prog_open(struct prog_test *t, bool program)
{
	struct fyai_transport_grant g = { 0 };
	struct fyai_transport_profile_spec cli = {
		.name = "cli", .program = "claude", .tag = "chat",
		.model = NULL,
	};

	prog_server(t, program);
	FYAI_TCHECK(!fyai_transport_grant_add_spec(&g, &cli));
	FYAI_TCHECK(!fyai_transport_server_set_profiles(t->rig.srv, &g));
	prog_admit(t);
}

static void prog_close(struct prog_test *t)
{
	rig_destroy(&t->rig, t->env.pump, t->env.loop);
	transport_env_teardown(&t->env);
	free(t->body);
	t->body = NULL;
}

static void on_start(struct fyai_tcall *call, const struct fyai_tcall_start *st,
		     void *ud)
{
	struct prog_test *t = ud;

	(void)call;
	t->started = true;
	t->start = *st;
}

static size_t on_body(const void *data, size_t len, void *ud)
{
	struct prog_test *t = ud;
	char *body;

	if (t->body_len + len + 1 > t->body_cap) {
		body = realloc(t->body, (t->body_len + len + 1) * 2);
		FYAI_TCHECK(body);
		t->body = body;
		t->body_cap = (t->body_len + len + 1) * 2;
	}
	memcpy(t->body + t->body_len, data, len);
	t->body_len += len;
	t->body[t->body_len] = '\0';
	return len;
}

static void on_end(struct fyai_tcall *call, const struct fyai_tcall_result *r,
		   void *ud)
{
	struct prog_test *t = ud;

	(void)call;
	t->ended = true;
	t->result = *r;
}

static struct fyai_tcall *prog_call(struct prog_test *t, const char *profile,
				    const void *body, size_t len)
{
	struct fyai_transport_request rq = {
		.profile = profile, .method = "POST",
		.content_type = "application/json",
		.body = body, .body_len = len,
	};
	struct fyai_tcall_callbacks cb = {
		.start = on_start, .body = on_body, .end = on_end,
		.userdata = t,
	};
	struct fyai_tcall *call;

	t->ended = t->started = false;
	t->body_len = 0;
	call = fyai_tclient_submit(t->rig.client, &rq, &cb);
	FYAI_TCHECK(call);
	return call;
}

static bool is_ended(void *ud)
{
	return ((struct prog_test *)ud)->ended;
}

static bool is_submitted(void *ud)
{
	return ((struct prog_test *)ud)->submits > 0;
}

static bool is_started(void *ud)
{
	return ((struct prog_test *)ud)->started;
}

static bool is_cancelled(void *ud)
{
	return ((struct prog_test *)ud)->cancels > 0;
}

static bool is_exchange_ended(void *ud)
{
	return ((struct prog_test *)ud)->exchange_ends > 0;
}

/* Submit and wait until the backend has the request. */
static struct fyai_tcall *prog_running(struct prog_test *t)
{
	struct fyai_tcall *call;

	t->submits = 0;
	call = prog_call(t, "cli", "{\"q\":1}", 7);
	FYAI_TCHECK(wait_for(&t->rig, is_submitted, t));
	return call;
}

int program_streams_reply(void)
{
	struct prog_test t = { .wants = FYAI_TAP_TRANSPORT };
	struct fyai_tcall *call;
	int i;

	prog_open(&t, true);
	for (i = 0; i < 2; i++) {
		call = prog_running(&t);
		FYAI_TCHECK(t.session_seen == (i == 1));
		FYAI_TCHECK(!strcmp(t.request, "{\"q\":1}"));
		FYAI_TCHECK(fyai_transport_server_active(t.rig.srv) == 1);
		FYAI_TCHECK(t.cb.body("one,", 4, t.cb.userdata) == 4);
		FYAI_TCHECK(t.cb.body("two", 3, t.cb.userdata) == 3);
		t.cb.end(FYAI_TPE_OK, 0, NULL, t.cb.userdata);
		FYAI_TCHECK(wait_for(&t.rig, is_ended, &t));
		FYAI_TCHECK(t.result.end == FYAI_TC_OK && t.started);
		FYAI_TCHECK(t.start.status == 200 &&
			    t.start.retry_after_s == -1);
		FYAI_TCHECK(t.body_len == 7 && !strcmp(t.body, "one,two"));
		FYAI_TCHECK(!fyai_transport_server_active(t.rig.srv));
		FYAI_TCHECK(t.destroys == i + 1);
		fyai_tcall_destroy(call);
	}
	/* A reply with no byte still starts, with the status of the program. */
	call = prog_running(&t);
	t.cb.end(FYAI_TPE_OK, 201, NULL, t.cb.userdata);
	FYAI_TCHECK(wait_for(&t.rig, is_ended, &t));
	FYAI_TCHECK(t.result.end == FYAI_TC_OK && t.start.status == 201 &&
		    !t.body_len);
	fyai_tcall_destroy(call);
	FYAI_TCHECK(strstr(t.events.text, "request profile cli method POST"));
	FYAI_TCHECK(strstr(t.events.text, "admitted pid "));
	FYAI_TCHECK(strstr(t.events.text, "\nend "));
	FYAI_TCHECK(!t.releases);
	prog_close(&t);
	FYAI_TCHECK(t.releases == 1);
	return 0;
}

static void expect_end(struct prog_test *t, enum fyai_tcall_end end, long code,
		       bool transient, const char *message)
{
	FYAI_TCHECK(wait_for(&t->rig, is_ended, t));
	FYAI_TCHECK(t->result.end == end);
	FYAI_TCHECK(t->result.code == code && t->result.transient == transient);
	FYAI_TCHECK(!strcmp(t->result.message, message));
	FYAI_TCHECK(!fyai_transport_server_active(t->rig.srv));
}

int program_failures(void)
{
	struct prog_test t = { 0 };
	struct fyai_tcall *call;

	prog_open(&t, true);
	call = prog_running(&t);
	t.cb.end(FYAI_TPE_FAILED, 0, "boom", t.cb.userdata);
	expect_end(&t, FYAI_TC_REFUSED, 0, false, "boom");
	FYAI_TCHECK(!t.started);
	fyai_tcall_destroy(call);

	call = prog_running(&t);
	t.cb.end(FYAI_TPE_LOST, 0, NULL, t.cb.userdata);
	expect_end(&t, FYAI_TC_FAILED, CURLE_RECV_ERROR, true,
		   "the program failed");
	fyai_tcall_destroy(call);

	call = prog_running(&t);
	t.cb.end(FYAI_TPE_CANCELLED, 0, "stopped", t.cb.userdata);
	expect_end(&t, FYAI_TC_CANCELLED, 0, false, "stopped");
	fyai_tcall_destroy(call);

	/* A failure after the reply began ends the reply with an error. */
	call = prog_running(&t);
	FYAI_TCHECK(t.cb.body("part", 4, t.cb.userdata) == 4);
	t.cb.end(FYAI_TPE_LOST, 0, "gone", t.cb.userdata);
	expect_end(&t, FYAI_TC_FAILED, CURLE_RECV_ERROR, true, "gone");
	FYAI_TCHECK(t.started && !strcmp(t.body, "part"));
	fyai_tcall_destroy(call);

	t.refuse = "no program today";
	call = prog_call(&t, "cli", "{}", 2);
	expect_end(&t, FYAI_TC_REFUSED, 0, false, "no program today");
	fyai_tcall_destroy(call);
	t.refuse = NULL;
	t.refuse_silently = true;
	call = prog_call(&t, "cli", "{}", 2);
	expect_end(&t, FYAI_TC_REFUSED, 0, false,
		   "the program could not start");
	fyai_tcall_destroy(call);
	prog_close(&t);

	/* A server with no program backend. */
	memset(&t, 0, sizeof(t));
	prog_open(&t, false);
	call = prog_call(&t, "cli", "{}", 2);
	expect_end(&t, FYAI_TC_REFUSED, 0, false,
		   "the program could not start");
	fyai_tcall_destroy(call);
	fyai_tclient_exchange_end(t.rig.client);
	call = prog_call(&t, "cli", "{}", 2);
	expect_end(&t, FYAI_TC_REFUSED, 0, false,
		   "the program could not start");
	fyai_tcall_destroy(call);
	prog_close(&t);
	return 0;
}

int program_cancel(void)
{
	struct prog_test t = { .wants = FYAI_TAP_TRANSPORT };
	struct fyai_tcall *call;

	prog_open(&t, true);
	call = prog_running(&t);
	fyai_tcall_cancel(call);
	FYAI_TCHECK(wait_for(&t.rig, is_cancelled, &t));
	/* The call ends when the program says that it stopped. */
	FYAI_TCHECK(!t.ended && fyai_transport_server_active(t.rig.srv) == 1);
	FYAI_TCHECK(!t.cb.body("late", 4, t.cb.userdata));
	t.cb.end(FYAI_TPE_CANCELLED, 0, "cancelled", t.cb.userdata);
	expect_end(&t, FYAI_TC_CANCELLED, 0, false, "cancelled");
	FYAI_TCHECK(t.cancels == 1);
	FYAI_TCHECK(strstr(t.events.text, "\ncancel "));
	fyai_tcall_destroy(call);

	fyai_tclient_exchange_end(t.rig.client);
	FYAI_TCHECK(wait_for(&t.rig, is_exchange_ended, &t));
	FYAI_TCHECK(strstr(t.events.text, "exchange-end"));

	/* A retired execution takes its running request with it. */
	call = prog_running(&t);
	t.destroys = 0;
	FYAI_TCHECK(!fyai_transport_server_retire(t.rig.srv, 7));
	FYAI_TCHECK(t.destroys == 1 && t.releases == 1);
	FYAI_TCHECK(!fyai_transport_server_active(t.rig.srv));
	FYAI_TCHECK(wait_for(&t.rig, is_ended, &t));
	FYAI_TCHECK(t.result.end == FYAI_TC_LOST);
	FYAI_TCHECK(fyai_transport_server_retire(t.rig.srv, 7) == -ENOENT);
	fyai_tcall_destroy(call);
	prog_close(&t);
	return 0;
}

/* A reply larger than the window arrives whole; one past the bound is refused. */
int program_beyond_credit(void)
{
	struct prog_test t = { 0 };
	struct fyai_tcall *call;
	size_t n = 3 * FYAI_TRANSPORT_INITIAL_CREDIT + 17, i;
	char *reply = malloc(n);

	FYAI_TCHECK(reply);
	for (i = 0; i < n; i++)
		reply[i] = 'a' + i % 23;
	prog_open(&t, true);
	call = prog_running(&t);
	FYAI_TCHECK(t.cb.body(reply, n, t.cb.userdata) == n);
	/* What would pass the bound of the waiting bytes is not taken. */
	FYAI_TCHECK(!t.cb.body(reply, (size_t)9 << 20, t.cb.userdata));
	t.cb.end(FYAI_TPE_OK, 0, NULL, t.cb.userdata);
	FYAI_TCHECK(wait_for(&t.rig, is_ended, &t));
	FYAI_TCHECK(t.result.end == FYAI_TC_OK);
	FYAI_TCHECK(t.body_len == n && !memcmp(t.body, reply, n));
	fyai_tcall_destroy(call);
	prog_close(&t);
	free(reply);
	return 0;
}

/* One request to a mock provider through a bearer profile, under the tap. */
static void tap_request(struct prog_test *t, unsigned int wants,
			const char *data, size_t len)
{
	struct fyai_transport_grant g = { 0 };
	struct fyai_tcall *call;
	struct tmock m;
	char url[64], body[128];

	tmock_start(&m, TMOCK_SMALL);
	t->wants = wants;
	prog_server(t, false);
	snprintf(url, sizeof(url), "http://127.0.0.1:%d/v1/x", m.port);
	FYAI_TCHECK(!fyai_transport_grant_add(&g, "web", url, NULL, NULL,
					      FYAI_TA_BEARER, NULL, "env:K"));
	FYAI_TCHECK(!fyai_transport_server_set_profiles(t->rig.srv, &g));
	prog_admit(t);
	/* The body echoes the key, as a careless provider would. */
	snprintf(body, sizeof(body), "{\"echo\":\"%s\"}", SECRET);
	call = prog_call(t, "web", data ? data : body,
			 data ? len : strlen(body));
	FYAI_TCHECK(wait_for(&t->rig, is_ended, t));
	FYAI_TCHECK(t->result.end == FYAI_TC_OK && !strcmp(t->body, "hello"));
	fyai_tcall_destroy(call);
	prog_close(t);
	tmock_stop(&m);
}

/* A NUL in a body does not cut the wire record or the redaction after it. */
int program_tap_nul(void)
{
	const char body[] = "a\0 after the NUL: " SECRET " tail";
	const char *after = "after the NUL: ";
	struct prog_test *t = calloc(1, sizeof(*t));

	FYAI_TCHECK(t);
	tap_request(t, FYAI_TAP_WIRE, body, sizeof(body) - 1);
	FYAI_TCHECK(memmem(t->wire.text, t->wire.len, after, strlen(after)));
	FYAI_TCHECK(memmem(t->wire.text, t->wire.len, " tail", 5));
	FYAI_TCHECK(!memmem(t->wire.text, t->wire.len, SECRET,
			    strlen(SECRET)));
	free(t);
	return 0;
}

int program_tap_redacts(void)
{
	struct prog_test *t = calloc(1, sizeof(*t));

	FYAI_TCHECK(t);
	tap_request(t, FYAI_TAP_TRANSPORT | FYAI_TAP_WIRE, NULL, 0);
	FYAI_TCHECK(strstr(t->traffic.text, "header_out POST /v1/x HTTP/1.1"));
	FYAI_TCHECK(strstr(t->traffic.text, "Authorization: [redacted]"));
	FYAI_TCHECK(strstr(t->traffic.text, "data_out {\"echo\":\""));
	FYAI_TCHECK(strstr(t->traffic.text, "header_in HTTP/1.1 200 OK"));
	FYAI_TCHECK(strstr(t->traffic.text, "data_in hello"));
	FYAI_TCHECK(strstr(t->wire.text, "data_in hello"));
	FYAI_TCHECK(strstr(t->wire.text, "Authorization: [redacted]"));
	FYAI_TCHECK(strstr(t->events.text, "response status 200"));
	FYAI_TCHECK(!strstr(t->traffic.text, SECRET));
	FYAI_TCHECK(!strstr(t->wire.text, SECRET));
	FYAI_TCHECK(!strstr(t->events.text, SECRET));
	free(t);
	return 0;
}

/* The raw setting opens the wire records only. */
int program_tap_raw_wire(void)
{
	struct prog_test *t = calloc(1, sizeof(*t));

	FYAI_TCHECK(t);
	tap_request(t, FYAI_TAP_TRANSPORT | FYAI_TAP_WIRE | FYAI_TAP_WIRE_RAW, NULL, 0);
	FYAI_TCHECK(strstr(t->wire.text, "Authorization: Bearer " SECRET));
	FYAI_TCHECK(!strstr(t->traffic.text, SECRET));
	FYAI_TCHECK(!strstr(t->events.text, SECRET));
	free(t);

	/* A tap that wants nothing gets nothing. */
	t = calloc(1, sizeof(*t));
	FYAI_TCHECK(t);
	tap_request(t, 0, NULL, 0);
	FYAI_TCHECK(!t->wire.len && !t->traffic.len && !t->events.len);
	free(t);
	return 0;
}

int program_profiles_add_up(void)
{
	struct prog_test t = { 0 };
	struct fyai_transport_grant g = { 0 };
	const struct fyai_transport_grant *now;

	prog_server(&t, false);
	FYAI_TCHECK(!fyai_transport_server_profiles(t.rig.srv));
	FYAI_TCHECK(!fyai_transport_server_profile_count(t.rig.srv));
	FYAI_TCHECK(!fyai_transport_server_profile_name(t.rig.srv, 0));

	FYAI_TCHECK(!fyai_transport_grant_add(&g, "a", "https://a.example/",
					      NULL, NULL, FYAI_TA_NONE, NULL,
					      NULL));
	FYAI_TCHECK(!fyai_transport_server_add_profiles(t.rig.srv, &g));
	FYAI_TCHECK(!g.count && !g.profiles);
	FYAI_TCHECK(!fyai_transport_grant_add(&g, "b", "https://b.example/",
					      NULL, NULL, FYAI_TA_NONE, NULL,
					      NULL));
	FYAI_TCHECK(!fyai_transport_server_add_profiles(t.rig.srv, &g));
	FYAI_TCHECK(!fyai_transport_grant_add(&g, "a", "https://new.example/",
					      NULL, NULL, FYAI_TA_NONE, NULL,
					      NULL));
	FYAI_TCHECK(!fyai_transport_server_add_profiles(t.rig.srv, &g));

	now = fyai_transport_server_profiles(t.rig.srv);
	FYAI_TCHECK(now && fyai_transport_server_profile_count(t.rig.srv) == 2);
	FYAI_TCHECK(!strcmp(fyai_transport_server_profile_name(t.rig.srv, 0),
			    "b"));
	FYAI_TCHECK(!strcmp(fyai_transport_server_profile_name(t.rig.srv, 1),
			    "a"));
	FYAI_TCHECK(!fyai_transport_server_profile_name(t.rig.srv, 2));
	FYAI_TCHECK(!strcmp(fyai_transport_grant_find(now, "a")->url,
			    "https://new.example/"));
	rig_destroy(&t.rig, t.env.pump, t.env.loop);
	transport_env_teardown(&t.env);
	return 0;
}

int program_admits_by_pidfd(void)
{
	struct prog_test t = { .wants = FYAI_TAP_TRANSPORT };
	struct fyai_transport_grant g = { 0 };
	struct fyai_transport_allow allow[] = { { "cli", NULL } };
	struct fyai_transport_profile_spec cli = {
		.name = "cli", .program = "claude",
	};
	struct fyai_tcall *call;
	char note[32];
	int sv[2], pidfd;

	prog_server(&t, true);
	FYAI_TCHECK(!fyai_transport_grant_add_spec(&g, &cli));
	FYAI_TCHECK(!fyai_transport_server_set_profiles(t.rig.srv, &g));
	pidfd = fyai_pidfd_open(getpid());
	if (pidfd < 0)
		return FYAI_TEST_SKIP;
	FYAI_TCHECK(!fyai_transport_socketpair(sv));
	/* A refusal leaves both descriptors with the caller. */
	FYAI_TCHECK(fyai_transport_server_admit_pidfd(t.rig.srv, 0, 0, pidfd,
			getuid(), sv[1], allow, 1, NULL) == -EINVAL);
	FYAI_TCHECK(!fyai_transport_server_admit_pidfd(t.rig.srv, 7, 0, pidfd,
			getuid(), sv[1], NULL, 0, NULL));
	snprintf(note, sizeof(note), "pid %d", (int)getpid());
	FYAI_TCHECK(strstr(t.events.text, note));
	t.rig.client = fyai_tclient_open(t.rig.el, t.env.diag, sv[0], 7);
	FYAI_TCHECK(t.rig.client);

	/* Nothing is granted until the grant says so. */
	call = prog_call(&t, "cli", "{}", 2);
	expect_end(&t, FYAI_TC_REFUSED, 0, false, "profile is not granted");
	fyai_tcall_destroy(call);
	FYAI_TCHECK(fyai_transport_server_set_grant(t.rig.srv, 8, allow,
						    1) == -ENOENT);
	FYAI_TCHECK(!fyai_transport_server_set_grant(t.rig.srv, 7, allow, 1));
	FYAI_TCHECK(strstr(t.events.text, "\ngrant "));
	call = prog_running(&t);
	t.cb.end(FYAI_TPE_OK, 0, NULL, t.cb.userdata);
	FYAI_TCHECK(wait_for(&t.rig, is_started, &t));
	FYAI_TCHECK(wait_for(&t.rig, is_ended, &t));
	FYAI_TCHECK(t.result.end == FYAI_TC_OK);
	fyai_tcall_destroy(call);
	prog_close(&t);
	return 0;
}
