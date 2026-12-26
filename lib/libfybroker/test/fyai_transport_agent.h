/*
 * fyai_transport_agent.h - the agent end of a transport server under test
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis@konsulko.com>
 * SPDX-License-Identifier: MIT
 *
 * The server runs in the test process on the event loop. The agent is the
 * other end of a socketpair in the same process. Every wait steps the loop
 * with a deadline; nothing sleeps. The test makes the server, between
 * agent_prepare() and agent_admit().
 */

#ifndef FYAI_TRANSPORT_AGENT_H
#define FYAI_TRANSPORT_AGENT_H

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "fyai_curl.h"
#include "fyai_event.h"
#include "fyai_loop.h"
#include "fyai_test.h"
#include "fyai_transport_mock.h"
#include "fyai_transport_server.h"

struct frame {
	uint16_t kind;
	uint64_t seq;
	size_t len;
	uint8_t data[1024];	/* copy of the start of the payload */
};

struct agent {
	int fd;
	struct fyai_transport_server *srv;
	struct fyai_transport_registry *reg;
	struct fyai_event_loop *el;
	void *userdata;		/* of the test */
	struct frame frames[512];
	size_t nframes;
	size_t body_bytes;	/* bytes of body frames */
	unsigned int rejected;	/* messages the server logged as rejected */
	unsigned int retired;
	uint64_t next_seq;	/* the sequence the next frame must carry */
	bool seq_ok;
};

static inline void agent_log_cb(void *ud, uint64_t id, const char *event,
				const char *detail)
{
	struct agent *a = ud;

	(void)id;
	(void)detail;
	if (!strcmp(event, "rejected"))
		a->rejected++;
	else if (!strcmp(event, "retired"))
		a->retired++;
}

/* The answer of a credential source that holds @value. */
static inline int agent_cred(const char *value,
			     const struct fyai_transport_profile *pr,
			     char **secret, struct curl_slist **extra)
{
	*secret = strdup(value);
	if (!*secret)
		return -ENOMEM;
	/* A source can derive header lines from its credential. */
	if (pr->credential && !strcmp(pr->credential, "mem:acct")) {
		*extra = curl_slist_append(NULL, "X-Account: acct-1");
		if (!*extra)
			return -ENOMEM;
	}
	return 0;
}

/* Profiles for the mock provider at @port; @tag names the profile. */
static inline void profiles_set(struct fyai_transport_server *srv, int port,
				const char *tag, bool with_model)
{
	struct fyai_transport_grant grant = { 0 };
	char url[64];
	int rc;

	snprintf(url, sizeof(url), "http://127.0.0.1:%d/v1/x", port);
	rc = fyai_transport_grant_add(&grant, "main", url, tag,
				      with_model ? "m1" : NULL, FYAI_TA_NONE,
				      NULL, NULL);
	FYAI_TCHECK(!rc);
	rc = fyai_transport_grant_add_header(&grant, "main", "X-Version", "2");
	FYAI_TCHECK(!rc);
	rc = fyai_transport_grant_add(&grant, "side", url, "side", NULL,
				      FYAI_TA_NONE, NULL, NULL);
	FYAI_TCHECK(!rc);
	rc = fyai_transport_server_set_profiles(srv, &grant);
	FYAI_TCHECK(!rc);
}

/* The registry, before the test makes the server on it and on @el. */
static inline void agent_prepare(struct agent *a, struct fyai_event_loop *el)
{
	memset(a, 0, sizeof(*a));
	a->seq_ok = true;
	a->el = el;
	FYAI_TCHECK(el);
	FYAI_TCHECK(curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK);
	a->reg = fyai_transport_registry_create(FYAI_TL_B, NULL);
	FYAI_TCHECK(a->reg);
}

/* Give the server its profiles, and admit the agent with "main" granted. */
static inline void agent_admit(struct agent *a, int port, bool with_model)
{
	const struct fyai_transport_allow main_only[] = { { "main", NULL } };
	int sv[2], rc;

	FYAI_TCHECK(a->srv);
	profiles_set(a->srv, port, "chat", with_model);
	FYAI_TCHECK(!socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sv));
	a->fd = sv[0];
	rc = fyai_transport_server_admit(a->srv, 7, 0, getpid(), getuid(), sv[1],
					 main_only, 1, NULL);
	FYAI_TCHECK(!rc);
}

/* Destroy the server, and release the transfers and the loop under it. */
static inline void agent_destroy(struct agent *a, struct fyai_curl_pump *pump,
				 struct fyai_loop *loop)
{
	fyai_transport_server_destroy(a->srv);
	fyai_transport_registry_destroy(a->reg);
	if (a->fd >= 0)
		close(a->fd);
	fyai_curl_pump_release(pump);
	fyai_loop_release(loop);
	curl_global_cleanup();
}

/* Move every queued frame from the socket into @a. */
static inline void agent_drain(struct agent *a)
{
	uint8_t buf[FYAI_TRANSPORT_MAX_FRAME];
	struct fyai_transport_hdr h;
	struct frame *f;
	ssize_t n;

	while ((n = recv(a->fd, buf, sizeof(buf), MSG_DONTWAIT)) > 0) {
		FYAI_TCHECK(!fyai_transport_hdr_decode(buf, n, &h));
		FYAI_TCHECK(h.exec_id == 7 && h.request_id == 1);
		FYAI_TCHECK(a->nframes < sizeof(a->frames) / sizeof(a->frames[0]));
		if (h.seq != a->next_seq)
			a->seq_ok = false;
		a->next_seq = h.seq + 1;
		f = &a->frames[a->nframes++];
		f->kind = h.kind;
		f->seq = h.seq;
		f->len = h.len;
		/* Keep the start of the payload as a string. */
		memcpy(f->data, buf + FYAI_TRANSPORT_HDR_SIZE,
		       h.len < sizeof(f->data) - 1 ? h.len : sizeof(f->data) - 1);
		f->data[h.len < sizeof(f->data) - 1 ? h.len : sizeof(f->data) - 1] = '\0';
		if (h.kind == FYAI_TK_RESP_BODY)
			a->body_bytes += h.len;
	}
}

static inline bool agent_has(const struct agent *a, uint16_t kind)
{
	size_t i;

	for (i = 0; i < a->nframes; i++)
		if (a->frames[i].kind == kind)
			return true;
	return false;
}

static inline const struct frame *agent_frame(const struct agent *a,
					      uint16_t kind)
{
	size_t i;

	for (i = 0; i < a->nframes; i++)
		if (a->frames[i].kind == kind)
			return &a->frames[i];
	return NULL;
}

static inline bool agent_terminal(const struct agent *a)
{
	return agent_has(a, FYAI_TK_RESP_END) || agent_has(a, FYAI_TK_RESP_ERROR);
}

/* Step the loop until @pred holds or the deadline passes. */
static inline bool agent_wait(struct agent *a,
			      bool (*pred)(const struct agent *))
{
	fyai_event_ms_t end = fyai_event_now_ms() + tmock_bound_ms();

	agent_drain(a);
	while (!pred(a)) {
		if (fyai_event_now_ms() > end)
			return false;
		FYAI_TCHECK(fyai_event_loop_step(a->el, 20) >= 0);
		agent_drain(a);
	}
	return true;
}

static inline void send_request_to(struct agent *a, const char *profile,
				   const char *method, const char *content_type,
				   const char *body)
{
	struct fyai_transport_request rq = {
		.profile = profile, .method = method,
		.content_type = content_type, .accept = "text/event-stream",
		.body = (const uint8_t *)body, .body_len = strlen(body),
	};
	struct fy_generic_builder_cfg cfg = { .flags = FYGBCF_SCOPE_LEADER };
	struct fy_generic_builder *gb = fy_generic_builder_create(&cfg);
	uint8_t *payload;
	size_t len;
	int rc;

	FYAI_TCHECK(gb);
	rc = fyai_transport_request_encode(gb, &rq, &payload, &len);
	FYAI_TCHECK(!rc);
	rc = fyai_transport_send_message(a->fd, FYAI_TK_REQUEST, 7, 1, payload, len);
	FYAI_TCHECK(!rc);
	free(payload);
	fy_generic_builder_destroy(gb);
}

static inline void send_request(struct agent *a, const char *method,
				const char *content_type, const char *body)
{
	send_request_to(a, "main", method, content_type, body);
}

static inline bool has_terminal(const struct agent *a)
{
	return agent_terminal(a);
}

static inline void agent_reset(struct agent *a)
{
	a->nframes = 0;
	a->body_bytes = 0;
	a->next_seq = 0;
	a->seq_ok = true;
}

/* One request; return true when it was served, false when it was refused. */
static inline bool served(struct agent *a, const char *profile,
			  const char *body)
{
	bool ok;

	agent_reset(a);
	send_request_to(a, profile, "POST", "application/json", body);
	FYAI_TCHECK(agent_wait(a, has_terminal));
	ok = agent_has(a, FYAI_TK_RESP_END);
	FYAI_TCHECK(ok || agent_has(a, FYAI_TK_RESP_ERROR));
	return ok;
}

/* Authenticated profiles for the mock at @port: a bearer one and a header one. */
static inline void profiles_set_auth(struct fyai_transport_server *srv, int port)
{
	struct fyai_transport_grant grant = { 0 };
	char url[64];

	snprintf(url, sizeof(url), "http://127.0.0.1:%d/v1/x", port);
	FYAI_TCHECK(!fyai_transport_grant_add(&grant, "main", url, NULL, NULL,
					      FYAI_TA_BEARER, NULL, "mem:key"));
	FYAI_TCHECK(!fyai_transport_grant_add(&grant, "side", url, NULL, NULL,
					      FYAI_TA_HEADER, "X-Api-Key", "mem:key"));
	FYAI_TCHECK(!fyai_transport_server_set_profiles(srv, &grant));
}

/* Grant the agent both profiles. */
static inline void agent_grant_both(struct agent *a)
{
	const struct fyai_transport_allow both[] = {
		{ "main", NULL }, { "side", NULL },
	};

	FYAI_TCHECK(!fyai_transport_server_set_grant(a->srv, 7, both, 2));
}

#endif
