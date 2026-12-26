/*
 * fyai_transport_log_test.c - tests for the logs of the transport server
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis@konsulko.com>
 * SPDX-License-Identifier: MIT
 *
 * The server is the one fyai makes, with the transport log as its tap. The
 * tests of the server alone are in lib/libfybroker/test/.
 */

#define FYAI_MODULE FYAIEM_UNKNOWN

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "fyai.h"
#include "fyai_curl.h"
#include "fyai_redact.h"
#include "fyai_test.h"
#include "fyai_test_scratch.h"
#include "fyai_transport_agent.h"
#include "fyai_transport_host.h"

#include "fyai_test_registry.h"
#include "fyai_test_diag.h"

FYAI_TEST_ENTRY(transport_server, logs_without_credentials, transport_server_logs_without_credentials)
FYAI_TEST_ENTRY(transport_server, redacts_resolved_credential, transport_server_redacts_resolved_credential)

static struct fyai_cfg test_cfg;
static struct fyai_loop test_loop = { .dump_fd = -1 };
static struct fyai_transient test_transient;
static struct fyai_ctx test_ctx = { .cfg = &test_cfg, .loop = &test_loop,
				    .transient = &test_transient };

/* The connection component is held by the context; set up before any test runs. */
static void __attribute__((constructor)) test_link_setup(void)
{
	fyai_test_attach(&test_ctx);
}

static int cred_cb(void *ud, const struct fyai_transport_profile *pr, char **secret,
		   struct curl_slist **extra)
{
	(void)ud;
	return agent_cred("sekret", pr, secret, extra);
}

static void agent_open(struct agent *a, int port, bool with_model)
{
	agent_prepare(a, fyai_ctx_loop(&test_ctx));
	a->srv = fyai_transport_host_server_create(&test_ctx, a->reg, cred_cb, NULL,
					      agent_log_cb, a);
	agent_admit(a, port, with_model);
}

static void agent_close(struct agent *a)
{
	agent_destroy(a, test_ctx.link->pump, fyai_test_loop_of(&test_ctx));
}

static char *slurp(const char *path)
{
	FILE *fp = fopen(path, "r");
	char *buf;
	long n;

	if (!fp)
		return NULL;
	FYAI_TCHECK(!fseek(fp, 0, SEEK_END));
	n = ftell(fp);
	FYAI_TCHECK(n >= 0 && !fseek(fp, 0, SEEK_SET));
	buf = malloc(n + 1);
	FYAI_TCHECK(buf);
	FYAI_TCHECK(fread(buf, 1, n, fp) == (size_t)n);
	buf[n] = '\0';
	fclose(fp);
	return buf;
}

/* The transport log records events and traffic, and never a credential. */
int transport_server_logs_without_credentials(void)
{
	struct fy_generic_builder_cfg gbcfg = {
		.flags = FYGBCF_SCOPE_LEADER | FYGBCF_DEDUP_ENABLED,
	};
	const char *dir = fyai_test_scratch_dir("transport-log");
	char arena[PATH_MAX], path[PATH_MAX], *log, seen[8192];
	struct tmock m;
	struct agent a;

	fyai_test_path(arena, sizeof(arena), "%s/arena", dir);
	fyai_test_path(path, sizeof(path), "%s/logs/transport.yaml", dir);
	test_cfg.gb = fy_generic_builder_create(&gbcfg);
	FYAI_TCHECK(test_cfg.gb);
	test_cfg.arena_dir = arena;

	/* Off by default: nothing is written. */
	tmock_start(&m, TMOCK_SMALL);
	agent_open(&a, m.port, false);
	send_request(&a, "POST", "application/json", "{}");
	FYAI_TCHECK(agent_wait(&a, has_terminal));
	agent_close(&a);
	tmock_stop(&m);
	FYAI_TCHECK(!(log = slurp(path)));

	test_cfg.transport_logging = true;
	tmock_start(&m, TMOCK_SMALL);
	agent_open(&a, m.port, false);
	send_request(&a, "POST", "application/json",
		     "{\"note\":\"Bearer sekrettoken123\"}");
	FYAI_TCHECK(agent_wait(&a, has_terminal));
	tmock_report(&m, seen, sizeof(seen));
	agent_close(&a);
	tmock_stop(&m);
	test_cfg.transport_logging = false;

	/* The provider got the body; the log has everything but the token. */
	FYAI_TCHECK(strstr(seen, "sekrettoken123"));
	log = slurp(path);
	FYAI_TCHECK(log);
	FYAI_TCHECK(strstr(log, "event: admitted"));
	FYAI_TCHECK(strstr(log, "event: request"));
	FYAI_TCHECK(strstr(log, "profile main method POST"));
	FYAI_TCHECK(strstr(log, "event: response"));
	FYAI_TCHECK(strstr(log, "status 200"));
	FYAI_TCHECK(strstr(log, "event: end"));
	FYAI_TCHECK(strstr(log, "kind: transport-wire"));
	FYAI_TCHECK(strstr(log, "type: header_out"));
	FYAI_TCHECK(strstr(log, "POST /v1/x"));
	FYAI_TCHECK(strstr(log, "type: data_in"));
	FYAI_TCHECK(strstr(log, FYAI_REDACTED));
	FYAI_TCHECK(!strstr(log, "sekrettoken123"));
	free(log);

	fy_generic_builder_destroy(test_cfg.gb);
	test_cfg.gb = NULL;
	test_cfg.arena_dir = NULL;
	return 0;
}

/* The log has the traffic, and nothing of the key that the provider received. */
int transport_server_redacts_resolved_credential(void)
{
	struct fy_generic_builder_cfg gbcfg = {
		.flags = FYGBCF_SCOPE_LEADER | FYGBCF_DEDUP_ENABLED,
	};
	const char *dir = fyai_test_scratch_dir("transport-cred-log");
	char arena[PATH_MAX], path[PATH_MAX], *log, seen[8192];
	struct tmock m;
	struct agent a;

	fyai_test_path(arena, sizeof(arena), "%s/arena", dir);
	fyai_test_path(path, sizeof(path), "%s/logs/transport.yaml", dir);
	test_cfg.gb = fy_generic_builder_create(&gbcfg);
	FYAI_TCHECK(test_cfg.gb);
	test_cfg.arena_dir = arena;
	test_cfg.transport_logging = true;

	tmock_start_many(&m, TMOCK_SMALL);
	agent_open(&a, m.port, false);
	profiles_set_auth(a.srv, m.port);
	agent_grant_both(&a);
	/* The provider echoes what it was sent; the mock echoes nothing, so the
	 * request body carries the key the way an error reply would. */
	FYAI_TCHECK(served(&a, "main", "{\"echo\":\"sekret\"}"));
	FYAI_TCHECK(served(&a, "side", "{}"));
	tmock_report_nonblock(&m, seen, sizeof(seen));
	FYAI_TCHECK(strcasestr(seen, "sekret"));
	agent_close(&a);
	tmock_stop(&m);
	test_cfg.transport_logging = false;

	log = slurp(path);
	FYAI_TCHECK(log);
	FYAI_TCHECK(strstr(log, "type: header_out"));
	FYAI_TCHECK(strstr(log, FYAI_REDACTED));
	FYAI_TCHECK(!strstr(log, "sekret"));
	free(log);
	fy_generic_builder_destroy(test_cfg.gb);
	test_cfg.gb = NULL;
	test_cfg.arena_dir = NULL;
	return 0;
}
