/*
 * fyai_transport_xfer_test.c - tests for how fyai uses the transport client
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis@konsulko.com>
 * SPDX-License-Identifier: MIT
 *
 * The transport server and the client run in this process on one event loop,
 * joined by a socketpair, and the provider is a forked loopback server. The
 * client is used through fyai: its configuration, its transfer interface and
 * its attach. The tests of the client alone are in lib/libfybroker/test/.
 */

#define FYAI_MODULE FYAIEM_UNKNOWN

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "fyai.h"
#include "fyai_curl.h"
#include "fyai_event.h"
#include "fyai_test.h"
#include "fyai_transport_boot.h"
#include "fyai_transport_cfg.h"
#include "fyai_transport_host.h"
#include "fyai_transport_rig.h"
#include "fyai_xfer.h"

#include "fyai_test_registry.h"
#include "fyai_test_diag.h"

FYAI_TEST_ENTRY(transport_client, xfer_backend, transport_client_xfer_backend)
FYAI_TEST_ENTRY(transport_client, xfer_maps_failures, transport_client_xfer_maps_failures)
FYAI_TEST_ENTRY(transport_client, role_follows_attach, transport_client_role_follows_attach)

static struct fyai_cfg test_cfg;
static struct fyai_loop test_loop = { .dump_fd = -1 };
static struct fyai_ctx test_ctx = { .cfg = &test_cfg, .loop = &test_loop };

/* The connection component is held by the context; set up before any test runs. */
static void __attribute__((constructor)) test_link_setup(void)
{
	fyai_test_attach(&test_ctx);
}

static void rig_open(struct rig *r, int port)
{
	char url[64];

	rig_prepare(r, fyai_ctx_loop(&test_ctx));
	r->srv = fyai_transport_host_server_create(&test_ctx, r->reg, NULL, NULL,
					      NULL, NULL);
	snprintf(url, sizeof(url), "http://127.0.0.1:%d/v1/x", port);
	/* The agent names its profile from its configuration. */
	test_cfg.api_url = strdup(url);
	test_cfg.api_mode = FYAI_API_CHAT_COMPLETIONS;
	test_cfg.no_auth = true;
	FYAI_TCHECK(fyai_transport_profile_name(&test_cfg, FYAI_TPC_MODEL, r->name,
						sizeof(r->name)));
	rig_admit(r, url, fyai_ctx_diag(&test_ctx));
}

static void rig_close(struct rig *r)
{
	test_ctx.transport->client = NULL;
	free((char *)test_cfg.api_url);
	test_cfg.api_url = NULL;
	rig_destroy(r, test_ctx.link->pump, fyai_test_loop_of(&test_ctx));
}

/* The transfer interface over the transport, as the stream code uses it. */

struct xf {
	struct fyai_xfer *x;
	bool done;
	size_t bytes;
	size_t refuse_after;
	char head[8];
	CURLcode result;
	long status, retry_after;
	char error[64];
};

static size_t xf_write(void *ptr, size_t size, size_t nmemb, void *ud)
{
	struct xf *f = ud;
	size_t n = size * nmemb;

	if (f->bytes < sizeof(f->head))
		memcpy(f->head + f->bytes, ptr,
		       n < sizeof(f->head) - f->bytes ? n : sizeof(f->head) - f->bytes);
	f->bytes += n;
	return f->refuse_after && f->bytes >= f->refuse_after ? 0 : n;
}

static void xf_done(struct fyai_xfer *x, void *ud)
{
	struct xf *f = ud;

	f->result = fyai_xfer_result(x);
	f->status = fyai_xfer_last_status(&test_ctx);
	f->retry_after = fyai_xfer_last_retry_after(&test_ctx);
	snprintf(f->error, sizeof(f->error), "%s", fyai_xfer_last_error(&test_ctx));
	fyai_xfer_destroy(x);
	f->x = NULL;
	f->done = true;
}

static bool xf_finished(void *ud)
{
	return ((struct xf *)ud)->done;
}

static void xf_run(struct rig *r, struct xf *f, const char *profile)
{
	test_ctx.transport->client = r->client;
	fyai_xfer_set_endpoint(&test_ctx, NULL, profile);
	fyai_xfer_set_body(&test_ctx, "{}");
	f->x = fyai_xfer_submit(&test_ctx, xf_write, f, xf_done, f);
	FYAI_TCHECK(f->x);
	/* The completion comes from the loop, not from the submit. */
	FYAI_TCHECK(!f->done);
}

int transport_client_xfer_backend(void)
{
	struct tmock m;
	struct rig r;
	struct xf f = { 0 };

	tmock_start(&m, TMOCK_SMALL);
	rig_open(&r, m.port);
	xf_run(&r, &f, "model");
	FYAI_TCHECK(wait_for(&r, xf_finished, &f));
	FYAI_TCHECK(f.result == CURLE_OK && f.status == 200 && f.retry_after == 7);
	FYAI_TCHECK(f.bytes == 5 && !memcmp(f.head, "hello", 5));
	rig_close(&r);
	tmock_stop(&m);
	return 0;
}

/* The failures come back as the curl results that the stream code tests. */
int transport_client_xfer_maps_failures(void)
{
	struct tmock m;
	struct rig r;
	struct xf f = { 0 };
	struct fyai_event_loop *el;
	fyai_event_ms_t end;

	/* A refusal is not transient and carries the transport's reason. */
	tmock_start(&m, TMOCK_SMALL);
	rig_open(&r, m.port);
	FYAI_TCHECK(!fyai_transport_server_set_grant(r.srv, 7, NULL, 0));
	xf_run(&r, &f, "model");
	FYAI_TCHECK(wait_for(&r, xf_finished, &f));
	FYAI_TCHECK(f.result == CURLE_BAD_FUNCTION_ARGUMENT && !f.status);
	FYAI_TCHECK(strstr(f.error, "not granted"));
	FYAI_TCHECK(!fyai_http_transient(f.result, f.status));
	rig_close(&r);
	tmock_stop(&m);

	/* A body callback that stops the transfer is a write error, with the
	 * status that arrived. */
	memset(&f, 0, sizeof(f));
	f.refuse_after = 1;
	tmock_start(&m, TMOCK_BIG);
	rig_open(&r, m.port);
	xf_run(&r, &f, "model");
	FYAI_TCHECK(wait_for(&r, xf_finished, &f));
	FYAI_TCHECK(f.result == CURLE_WRITE_ERROR && f.status == 200);
	rig_close(&r);
	tmock_stop(&m);

	/* A cancel is an abort by callback. */
	memset(&f, 0, sizeof(f));
	tmock_start(&m, TMOCK_STALL);
	rig_open(&r, m.port);
	xf_run(&r, &f, "model");
	end = fyai_event_now_ms() + tmock_bound_ms();
	el = r.el;
	while (!f.bytes && fyai_event_now_ms() < end)
		FYAI_TCHECK(fyai_event_loop_step(el, 20) >= 0);
	FYAI_TCHECK(f.bytes);
	fyai_xfer_cancel(f.x);
	FYAI_TCHECK(wait_for(&r, xf_finished, &f));
	FYAI_TCHECK(f.result == CURLE_ABORTED_BY_CALLBACK);
	rig_close(&r);
	tmock_stop(&m);

	/* A lost transport is not transient either: nothing retries it. */
	memset(&f, 0, sizeof(f));
	tmock_start(&m, TMOCK_STALL);
	rig_open(&r, m.port);
	xf_run(&r, &f, "model");
	end = fyai_event_now_ms() + tmock_bound_ms();
	el = r.el;
	while (!f.bytes && fyai_event_now_ms() < end)
		FYAI_TCHECK(fyai_event_loop_step(el, 20) >= 0);
	FYAI_TCHECK(!fyai_transport_server_retire(r.srv, 7));
	FYAI_TCHECK(wait_for(&r, xf_finished, &f));
	FYAI_TCHECK(f.result == CURLE_FAILED_INIT);
	FYAI_TCHECK(!fyai_http_transient(f.result, f.status));
	rig_close(&r);
	tmock_stop(&m);
	return 0;
}

/* Attach to a transport that the environment names, and read the role. */
static enum fyai_transport_role attach_role(const char *owner)
{
	enum fyai_transport_role role;
	char fd[16];
	int sv[2];

	FYAI_TCHECK(!socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sv));
	snprintf(fd, sizeof(fd), "%d", sv[0]);
	setenv(FYAI_TRANSPORT_FD_ENV, fd, 1);
	setenv(FYAI_TRANSPORT_EXEC_ENV, "7", 1);
	if (owner)
		setenv(FYAI_TRANSPORT_OWNER_ENV, owner, 1);
	else
		unsetenv(FYAI_TRANSPORT_OWNER_ENV);
	FYAI_TCHECK(!fyai_transport_attach(&test_ctx));
	FYAI_TCHECK(test_ctx.transport->client);
	role = test_ctx.transport->role;
	fyai_transport_detach(test_ctx.transport);
	/* A detached transport has no client and no role. */
	FYAI_TCHECK(!test_ctx.transport->client);
	FYAI_TCHECK(test_ctx.transport->role == FYAI_TRANSPORT_NONE);
	close(sv[0]);
	close(sv[1]);
	return role;
}

int transport_client_role_follows_attach(void)
{
	char self[16];

	test_cfg.no_auth = true;
	snprintf(self, sizeof(self), "%ld", (long)getpid());
	FYAI_TCHECK(test_ctx.transport->role == FYAI_TRANSPORT_NONE);
	FYAI_TCHECK(attach_role(self) == FYAI_TRANSPORT_OWNER);
	FYAI_TCHECK(attach_role("0") == FYAI_TRANSPORT_SUPERVISOR);
	/* The owner names another process, or none. */
	FYAI_TCHECK(attach_role("1") == FYAI_TRANSPORT_SECONDARY);
	FYAI_TCHECK(attach_role(NULL) == FYAI_TRANSPORT_SECONDARY);
	unsetenv(FYAI_TRANSPORT_FD_ENV);
	unsetenv(FYAI_TRANSPORT_EXEC_ENV);
	unsetenv(FYAI_TRANSPORT_OWNER_ENV);
	fyai_curl_pump_release(test_ctx.link->pump);
	fyai_loop_release(fyai_test_loop_of(&test_ctx));
	return 0;
}
