/*
 * fyai_transport_rig.h - a transport server and its client under test
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis@konsulko.com>
 * SPDX-License-Identifier: MIT
 *
 * The transport server and the client run in the test process on one event
 * loop, joined by a socketpair. The test makes the server, between
 * rig_prepare() and rig_admit().
 */

#ifndef FYAI_TRANSPORT_RIG_H
#define FYAI_TRANSPORT_RIG_H

#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "fyai_curl.h"
#include "fyai_event.h"
#include "fyai_loop.h"
#include "fyai_test.h"
#include "fyai_transport_client.h"
#include "fyai_transport_mock.h"
#include "fyai_transport_server.h"

struct rig {
	char name[64];		/* the profile of the agent */
	struct fyai_transport_registry *reg;
	struct fyai_transport_server *srv;
	struct fyai_tclient *client;
	struct fyai_event_loop *el;
};

/* The registry, before the test makes the server on it and on @el. */
static inline void rig_prepare(struct rig *r, struct fyai_event_loop *el)
{
	r->el = el;
	FYAI_TCHECK(el);
	FYAI_TCHECK(curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK);
	r->reg = fyai_transport_registry_create(FYAI_TL_B, NULL);
	FYAI_TCHECK(r->reg);
}

/* Grant the profile r->name for @url, admit the agent and open its client. */
static inline void rig_admit(struct rig *r, const char *url,
			     struct fyai_diag *diag)
{
	struct fyai_transport_grant grant = { 0 };
	struct fyai_transport_allow allow[1];
	int sv[2], rc;

	FYAI_TCHECK(r->srv);
	FYAI_TCHECK(!fyai_transport_grant_add(&grant, r->name, url, "chat", NULL,
					      FYAI_TA_NONE, NULL, NULL));
	allow[0].profile = r->name;
	allow[0].model = NULL;
	FYAI_TCHECK(!fyai_transport_server_set_profiles(r->srv, &grant));
	FYAI_TCHECK(!socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sv));
	rc = fyai_transport_server_admit(r->srv, 7, 0, getpid(), getuid(), sv[1],
					 allow, 1, NULL);
	FYAI_TCHECK(!rc);
	r->client = fyai_tclient_open(r->el, diag, sv[0], 7);
	FYAI_TCHECK(r->client);
}

static inline void rig_destroy(struct rig *r, struct fyai_curl_pump *pump,
			       struct fyai_loop *loop)
{
	fyai_tclient_close(r->client);
	fyai_transport_server_destroy(r->srv);
	fyai_transport_registry_destroy(r->reg);
	fyai_curl_pump_release(pump);
	fyai_loop_release(loop);
	curl_global_cleanup();
}

/* Step the loop until @pred holds, or the deadline. */
static inline bool wait_for(struct rig *r, bool (*pred)(void *), void *ud)
{
	fyai_event_ms_t end = fyai_event_now_ms() + tmock_bound_ms();

	while (!pred(ud)) {
		if (fyai_event_now_ms() > end)
			return false;
		FYAI_TCHECK(fyai_event_loop_step(r->el, 20) >= 0);
	}
	return true;
}

#endif
