/*
 * fyai_codex_cli.c - read the ChatGPT plan limits through the Codex CLI
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#define FYAI_MODULE FYAIEM_AUTH

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "fyai.h"
#include "fyai_codex_cli.h"
#include "fyai_event.h"
#include "fyai_jsonrpc.h"
#include "fyai_shell_capture.h"
#include "utils.h"

#define CODEX_TIMEOUT_MS	30000
/* Time to leave at EOF before SIGTERM, and before SIGKILL after it. */
#define CODEX_GRACE_MS		2000
#define CODEX_TERM_MS		1000

enum codex_id {
	CODEX_INITIALIZE = 1,
	CODEX_ACCOUNT,
	CODEX_LIMITS,
};

struct fyai_codex_query {
	struct fyai_ctx *ctx;
	fyai_codex_done_fn done;
	void *userdata;
	pid_t pid;
	int in_fd;		/* the standard input of the program */
	int out_fd;		/* its standard output */
	struct jsonrpc_conn *conn;
	struct fyai_event_source *timer;
	char *limits;
	char *email;
	bool have_account;
	bool have_limits;
	bool ending;		/* the end is due from the loop */
};

/* The context that this object stands on. */
static inline struct fyai_ctx *
fyai_codex_query_ctx(const struct fyai_codex_query *o)
{
	return o->ctx;
}

static enum fyai_event_action codex_reaped(const struct fyai_event *ev)
{
	(void)ev;
	return FYAIEA_CONTINUE;
}

/* Close the channel and reap the program: now with @sync, else on the loop. */
static void codex_stop(struct fyai_codex_query *q, bool sync)
{
	struct fyai_event_loop *el = fyai_ctx_loop(fyai_codex_query_ctx(q));
	int status;

	if (q->timer)
		fyai_event_source_remove(q->timer);
	q->timer = NULL;
	if (q->conn) {
		jsonrpc_conn_expect_close(q->conn);
		jsonrpc_conn_destroy(q->conn);
	}
	q->conn = NULL;
	if (q->in_fd >= 0)
		close(q->in_fd);
	if (q->out_fd >= 0)
		close(q->out_fd);
	q->in_fd = q->out_fd = -1;
	if (q->pid > 0 && (!el || (sync ?
	    fyai_event_child_terminate_group(el, q->pid, CODEX_GRACE_MS,
					     CODEX_TERM_MS, NULL) :
	    fyai_event_add_child_terminate_group(el, q->pid, CODEX_GRACE_MS,
					CODEX_TERM_MS, codex_reaped, NULL,
					NULL)))) {
		fyai_kill_group(q->pid, SIGKILL);
		while (waitpid(q->pid, &status, 0) < 0 && errno == EINTR)
			;
	}
	q->pid = -1;
}

/* Outside every callback of the channel: stop it, then report. */
static void codex_end_cb(void *ud)
{
	struct fyai_codex_query *q = ud;

	q->ending = false;
	codex_stop(q, false);
	q->done(q->userdata);
}

static void codex_end(struct fyai_codex_query *q)
{
	struct fyai_event_loop *el = fyai_ctx_loop(fyai_codex_query_ctx(q));

	if (q->ending)
		return;
	q->ending = el && !fyai_event_defer(el, codex_end_cb, q);
}

static int codex_send(struct fyai_codex_query *q, const char *method,
		      int id, fy_generic params)
{
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(fyai_codex_query_ctx(q));
	fy_generic frame;

	frame = fy_mapping(gb, "method", method);
	if (id)
		frame = fy_assoc(gb, frame, "id", id);
	if (fy_is_valid(params))
		frame = fy_assoc(gb, frame, "params", params);
	return jsonrpc_conn_send_frame(q->conn, frame);
}

static void codex_frame(struct jsonrpc_conn *conn, fy_generic frame, void *data)
{
	struct fyai_codex_query *q = data;
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(fyai_codex_query_ctx(q));
	fy_generic result;
	const char *json;
	long long id;

	(void)conn;
	/* A request or a notification of the server has a method. */
	if (q->ending || fy_is_valid(fy_get(frame, "method", fy_invalid)))
		return;
	id = fy_get(frame, "id", 0LL);
	result = fy_get(frame, "result", fy_invalid);
	switch (id) {
	case CODEX_INITIALIZE:
		if (codex_send(q, "initialized", 0, fy_invalid) ||
		    codex_send(q, "account/read", CODEX_ACCOUNT, fy_map_empty) ||
		    codex_send(q, "account/rateLimits/read", CODEX_LIMITS,
			       fy_invalid))
			codex_end(q);
		return;
	case CODEX_ACCOUNT:
		free(q->email);
		q->email = strdup(fy_get(fy_get(result, "account",
						fy_invalid), "email", ""));
		q->have_account = true;
		break;
	case CODEX_LIMITS:
		json = fy_is_mapping(result) ? fyut_emit_json_string(gb, result) :
					       NULL;
		free(q->limits);
		q->limits = json ? strdup(json) : NULL;
		q->have_limits = true;
		break;
	default:
		return;
	}
	if (q->have_account && q->have_limits)
		codex_end(q);
}

static void codex_closed(void *data)
{
	codex_end(data);
}

static enum fyai_event_action codex_timeout(const struct fyai_event *ev)
{
	codex_end(ev->userdata);
	return FYAIEA_CONTINUE;
}

static const char *const codex_env_keep[] = {
	"CODEX_HOME", "XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_CACHE_HOME",
	"XDG_STATE_HOME", "XDG_RUNTIME_DIR", "DBUS_SESSION_BUS_ADDRESS",
	"HTTPS_PROXY", "HTTP_PROXY", "NO_PROXY",
	"https_proxy", "http_proxy", "no_proxy", "NODE_EXTRA_CA_CERTS",
	NULL,
};

/*
 * The program runs outside the confinement of tools, as the Claude Code CLI
 * does: it reads its own login. It starts in / so that no project
 * configures it, and its standard error is dropped.
 */
static int codex_spawn(struct fyai_codex_query *q)
{
	static const char *const argv[] = {
		"codex", "app-server", "--listen", "stdio://", NULL
	};
	int inpipe[2] = { -1, -1 }, outpipe[2] = { -1, -1 };
	struct fyai_child_spec spec = {};
	int i, null_fd, rc;
	pid_t pid;

	if (pipe(inpipe) || pipe(outpipe))
		goto err;
	for (i = 0; i < 2; i++)
		if (fcntl(inpipe[i], F_SETFD, FD_CLOEXEC) ||
		    fcntl(outpipe[i], F_SETFD, FD_CLOEXEC))
			goto err;
	pid = fork();
	if (pid < 0)
		goto err;
	if (!pid) {
		signal(SIGPIPE, SIG_DFL);
		null_fd = open("/dev/null", O_WRONLY | O_CLOEXEC);
		spec.in_fd = inpipe[0];
		spec.out_fd = outpipe[1];
		spec.err_fd = null_fd;
		spec.ctty_fd = -1;
		spec.status_fd = -1;
		spec.own_session = true;
		spec.workdir = "/";
		spec.env_keep = codex_env_keep;
		rc = fyai_child_exec_prepare(fyai_codex_query_ctx(q), &spec);
		if (rc)
			_exit(rc);
		execvp(argv[0], (char *const *)argv);
		_exit(127);
	}
	close(inpipe[0]);
	close(outpipe[1]);
	q->pid = pid;
	q->in_fd = inpipe[1];
	q->out_fd = outpipe[0];
	return 0;
err:
	for (i = 0; i < 2; i++) {
		if (inpipe[i] >= 0)
			close(inpipe[i]);
		if (outpipe[i] >= 0)
			close(outpipe[i]);
	}
	return -1;
}

struct fyai_codex_query *fyai_codex_query_start(struct fyai_ctx *ctx,
						fyai_codex_done_fn done,
						void *userdata)
{
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(ctx);
	struct fyai_event_loop *el = fyai_ctx_loop(ctx);
	struct fyai_codex_query *q;

	if (!el)
		return NULL;
	q = calloc(1, sizeof(*q));
	if (!q)
		return NULL;
	q->ctx = ctx;
	q->done = done;
	q->userdata = userdata;
	q->pid = -1;
	q->in_fd = q->out_fd = -1;
	if (codex_spawn(q))
		goto err;
	q->conn = jsonrpc_conn_stdio(fyai_jsonrpc_cfg(ctx), q->in_fd, q->out_fd, 0, "codex", NULL);
	if (!q->conn || jsonrpc_conn_frames(q->conn, codex_frame, q))
		goto err;
	jsonrpc_conn_on_close(q->conn, codex_closed, q);
	if (fyai_event_add_timer(el, CODEX_TIMEOUT_MS, 0, codex_timeout, q,
				 &q->timer))
		goto err;
	if (codex_send(q, "initialize", CODEX_INITIALIZE, fy_mapping(gb,
			"clientInfo", fy_mapping(gb, "name", "fyai",
						 "version", VERSION))))
		goto err;
	return q;
err:
	fyai_codex_query_destroy(q);
	return NULL;
}

const char *fyai_codex_query_limits(const struct fyai_codex_query *q)
{
	return q ? q->limits : NULL;
}

const char *fyai_codex_query_email(const struct fyai_codex_query *q)
{
	return q ? q->email : NULL;
}

void fyai_codex_query_cancel(struct fyai_codex_query *q)
{
	if (q)
		codex_end(q);
}

void fyai_codex_query_destroy(struct fyai_codex_query *q)
{
	struct fyai_event_loop *el;

	if (!q)
		return;
	el = fyai_ctx_loop(fyai_codex_query_ctx(q));
	if (q->ending && el)
		fyai_event_defer_cancel(el, codex_end_cb, q);
	codex_stop(q, true);
	free(q->limits);
	free(q->email);
	free(q);
}
