/*
 * fyai_rpc_echo.c - example: a JSON-RPC echo server and its client
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 *
 * The program uses libfyrpc, libfynet, libfyev and libfydiag, and one
 * diagnostics sink:
 *
 *  1. stdio: a child process serves "echo" on one end of a socket pair.
 *  2. HTTP: a server of libfynet and the HTTP client of libfyrpc, on one loop.
 *  3. A call to a closed port fails. The HTTP client reports no diagnostic
 *     for a failed transfer: the program reads the curl code of the request
 *     and reports the cause. The sink demotes the errors behind it.
 *
 * It returns 0 when all three behave as described.
 */

#define FYAI_MODULE "echo"

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <curl/curl.h>

#include "libfydiag.h"
#include "fyai_loop.h"
#include "fyai_event.h"
#include "fyai_transient.h"
#include "fyai_json.h"
#include "fyai_net.h"
#include "fyai_curl.h"
#include "fyai_httpd.h"
#include "fyai_jsonrpc.h"

#define ECHO_TIMEOUT_S	10
#define ECHO_BOUND_MS	20000
#define ECHO_TEXT	"hello, echo"

/* All the state of one process of the program. */
struct echo {
	struct fyai_diag *diag;
	struct fyai_loop *loop;
	struct fy_allocator *allocator;
	struct fy_generic_builder *gb;	/* the working builder */
	struct fyai_transient transient;
	volatile bool done;		/* what the loop waits for */
	bool ok;			/* the last call echoed the text */
	CURLcode code;			/* of its transfer */
	long status;			/* its HTTP status, 0 for stdio */
	/* What the drain of the sink reported. */
	unsigned int errors;
	unsigned int demoted;
	bool cause_is_curl;
};

static struct jsonrpc_cfg echo_rpc_cfg(struct echo *e)
{
	struct jsonrpc_cfg cfg = {
		.diag = e->diag,
		.loop = e->loop,
		.transient = &e->transient,
	};

	return cfg;
}

static void echo_close(struct echo *e)
{
	fyai_loop_destroy(e->loop);
	e->loop = NULL;
	fyai_transient_cleanup(&e->transient);
	if (e->gb)
		fy_generic_builder_destroy(e->gb);
	e->gb = NULL;
	if (e->allocator)
		fy_allocator_destroy(e->allocator);
	e->allocator = NULL;
}

/* Make the loop and the builders. The sink is the caller's. */
static int echo_open(struct echo *e, struct fyai_diag *diag)
{
	struct fy_auto_allocator_cfg acfg;
	struct fy_generic_builder_cfg gbc;

	memset(e, 0, sizeof(*e));
	e->diag = diag;
	fyai_transient_init(&e->transient);
	e->transient.parent_gb = &e->gb;

	memset(&acfg, 0, sizeof(acfg));
	acfg.scenario = FYAST_PER_TAG_FREE_DEDUP;
	e->allocator = fy_allocator_create("auto", &acfg);
	fyai_diag_check(diag, e->allocator, err, "cannot make an allocator");

	memset(&gbc, 0, sizeof(gbc));
	gbc.flags = FYGBCF_SCOPE_LEADER | FYGBCF_DEDUP_ENABLED |
		    FYGBCF_CREATE_TAG;
	gbc.allocator = e->allocator;
	e->gb = fy_generic_builder_create(&gbc);
	fyai_diag_check(diag, e->gb, err, "cannot make a builder");
	fyai_diag_check(diag, !fyai_transient_setup(&e->transient), err,
			"cannot make the transient builder");

	e->loop = fyai_loop_create(diag);
	fyai_diag_check(diag, e->loop && fyai_loop_get(e->loop), err,
			"cannot make the event loop");
	return 0;
err:
	echo_close(e);
	return -1;
}

/* The method of both servers: the result is the parameters. */
static fy_generic echo_serve(struct jsonrpc_conn *conn, const char *method,
			     fy_generic params, fy_generic id, void *userdata,
			     fy_generic *errorp)
{
	struct echo *e = userdata;

	(void)conn;
	(void)id;
	if (strcmp(method, "echo")) {
		*errorp = fy_mapping(e->gb, "code", -32601LL,
				     "message", "method not found");
		return fy_invalid;
	}
	return params;
}

static void echo_complete(struct jsonrpc_request *req, void *userdata)
{
	struct echo *e = userdata;
	fy_generic result;

	e->ok = false;
	e->code = jsonrpc_request_curl_code(req);
	e->status = jsonrpc_request_http_status(req);
	if (jsonrpc_request_ok(req)) {
		result = jsonrpc_request_result(req);
		e->ok = !strcmp(fy_get(result, "text", ""), ECHO_TEXT);
	}
	e->done = true;
}

/* Call "echo" on @conn and wait for the answer. */
static int echo_call(struct echo *e, struct jsonrpc_conn *conn)
{
	struct jsonrpc_request *req;
	int rc;

	e->done = false;
	e->ok = false;
	e->code = CURLE_OK;
	e->status = 0;
	req = jsonrpc_request_submit(conn, "echo",
				     fy_mapping(e->gb, "text", ECHO_TEXT),
				     jsonrpc_conn_next_id(conn), false,
				     echo_complete, e);
	fyai_diag_check(e->diag, req, err, "cannot submit the request");
	rc = fyai_event_loop_run_until(fyai_loop_get(e->loop), &e->done,
				       ECHO_BOUND_MS);
	jsonrpc_request_destroy(req);
	fyai_diag_check(e->diag, rc >= 0 && e->done, err,
			"the request did not complete");
	/* Only the caller knows that this failure matters, so it reports it. */
	fyai_diag_check(e->diag, e->code == CURLE_OK, err,
			"echo failed: %s", curl_easy_strerror(e->code));
	fyai_diag_check(e->diag, e->ok, err, "echo failed (HTTP %ld)",
			e->status);
	return 0;
err:
	return -1;
}

/* ---- stdio ---------------------------------------------------------------- */

static void echo_peer_closed(void *data)
{
	struct echo *e = data;

	e->done = true;
}

/* The child: serve @fd until the client closes it. */
static int echo_stdio_server(struct fyai_diag *diag, int fd)
{
	struct jsonrpc_conn *conn;
	struct echo e;
	int rc = -1;

	if (echo_open(&e, diag))
		return -1;
	conn = jsonrpc_conn_socket(echo_rpc_cfg(&e), fd, 0, "server", NULL);
	fyai_diag_check(diag, conn, out, "cannot serve the socket");
	jsonrpc_conn_expect_close(conn);
	jsonrpc_conn_on_close(conn, echo_peer_closed, &e);
	fyai_diag_check(diag, !jsonrpc_conn_serve(conn, echo_serve, &e), out,
			"cannot serve requests");
	fyai_diag_check(diag, fyai_event_loop_run_until(fyai_loop_get(e.loop),
				&e.done, ECHO_BOUND_MS) >= 0 && e.done, out,
			"the client did not close");
	rc = 0;
out:
	jsonrpc_conn_destroy(conn);
	echo_close(&e);
	return rc;
}

static int echo_stdio(struct fyai_diag *diag)
{
	struct jsonrpc_conn *conn = NULL;
	struct echo e;
	int fds[2], status, rc = -1;
	pid_t pid;

	fyai_diag_check(diag, !socketpair(AF_UNIX, SOCK_STREAM, 0, fds), err,
			"cannot make a socket pair");
	/* Fork before the client has a loop: the child makes its own. */
	pid = fork();
	if (!pid) {
		close(fds[0]);
		rc = echo_stdio_server(diag, fds[1]);
		fyai_diag_drain(diag);
		_exit(rc ? 1 : 0);
	}
	close(fds[1]);
	fyai_diag_check(diag, pid > 0, err_fd, "cannot fork");

	if (echo_open(&e, diag))
		goto err_child;
	conn = jsonrpc_conn_socket(echo_rpc_cfg(&e), fds[0], ECHO_TIMEOUT_S,
				   "stdio", NULL);
	fyai_diag_check(diag, conn, out, "cannot use the socket");
	rc = echo_call(&e, conn);
out:
	jsonrpc_conn_destroy(conn);
	echo_close(&e);
err_child:
	/* The connection has its own descriptor: this close ends the peer. */
	close(fds[0]);
	if (waitpid(pid, &status, 0) != pid || !WIFEXITED(status) ||
	    WEXITSTATUS(status))
		rc = -1;
	return rc;
err_fd:
	close(fds[0]);
err:
	return -1;
}

/* ---- HTTP ----------------------------------------------------------------- */

static void echo_http_request(void *data, struct fyai_httpd_conn *c,
			      const struct fyai_http_request *req)
{
	struct echo *e = data;
	fy_generic doc, reply;
	const char *body;

	doc = req->body ? fyut_parse_json_string(e->gb, req->body) : fy_invalid;
	if (!fy_is_mapping(doc) || strcmp(fy_get(doc, "method", ""), "echo")) {
		fyai_httpd_respond(c, 400, "not an echo request", NULL, NULL, 0);
		return;
	}
	reply = fy_mapping(e->gb, "jsonrpc", "2.0",
			   "id", fy_get(doc, "id", fy_null),
			   "result", fy_get(doc, "params", fy_null));
	body = fyut_emit_json_string(e->gb, reply);
	if (!body) {
		fyai_httpd_respond(c, 500, "no memory", NULL, NULL, 0);
		return;
	}
	fyai_httpd_respond(c, 200, NULL, "Content-Type: application/json\r\n",
			   body, strlen(body));
}

/* Call "echo" at @url. */
static int echo_http_call(struct echo *e, struct fyai_curl_pump *pump,
			  const char *url)
{
	struct jsonrpc_conn *conn;
	int rc;

	conn = jsonrpc_conn_http(echo_rpc_cfg(e), pump, url, ECHO_TIMEOUT_S,
				 "http", NULL, NULL);
	fyai_diag_check(e->diag, conn, err, "cannot make a client for %s", url);
	rc = echo_call(e, conn);
	jsonrpc_conn_destroy(conn);
	return rc;
err:
	return -1;
}

static int echo_http(struct echo *e, struct fyai_curl_pump *pump)
{
	const struct fyai_httpd_ops ops = {
		.request = echo_http_request,
		.data = e,
	};
	const struct fyai_httpd_opts opts = {
		.loop = fyai_loop_get(e->loop),
		.max_conns = 4,
		.max_output = 65536,
		.max_body = 65536,
		.head_ms = ECHO_TIMEOUT_S * 1000,
	};
	struct fyai_httpd *httpd;
	char bound[64], url[96];
	int rc = -1;

	httpd = fyai_httpd_new(e->diag, &opts, &ops);
	fyai_diag_check(e->diag, httpd, err, "cannot make the server");
	if (fyai_httpd_listen(httpd, "127.0.0.1:0", NULL, bound, sizeof(bound)))
		goto err;
	snprintf(url, sizeof(url), "http://%s/", bound);
	rc = echo_http_call(e, pump, url);
err:
	if (httpd)
		fyai_httpd_close(httpd);
	return rc;
}

/* ---- the failure ---------------------------------------------------------- */

static void echo_tap(void *user, fy_generic item)
{
	struct echo *e = user;

	switch ((enum fyai_error_type)fy_get(item, "type", 0LL)) {
	case FYAIET_ERROR:
		e->errors++;
		e->cause_is_curl = strstr(fy_get(item, "msg", ""),
				curl_easy_strerror(CURLE_COULDNT_CONNECT));
		break;
	case FYAIET_DEBUG:
		if (!strcmp(fy_get(item, "module", ""), FYAI_MODULE))
			e->demoted++;
		break;
	default:
		break;
	}
}

/*
 * Call a port that nothing listens on. The call reports why its transfer
 * failed, and what the program says after that is behind the cause.
 */
static int echo_failure(struct echo *e, struct fyai_curl_pump *pump)
{
	char bound[64], url[96];
	int fd, rc;

	/* Take a free port and give it up: it is closed now. */
	fd = fyai_net_listen(e->diag, "127.0.0.1:0", bound, sizeof(bound));
	if (fd < 0)
		return -1;
	close(fd);
	snprintf(url, sizeof(url), "http://%s/", bound);

	fyai_diag_drain(e->diag);
	fyai_diag_enable(e->diag, FYAIET_DEBUG, true);
	fyai_diag_drain_tap(e->diag, echo_tap, e);

	rc = echo_http_call(e, pump, url);
	if (rc)
		fyai_diag_type(e->diag, FYAIET_ERROR, "cannot echo through %s",
			       url);
	fyai_diag_drain(e->diag);

	fyai_diag_drain_tap(e->diag, NULL, NULL);
	fyai_diag_enable(e->diag, FYAIET_DEBUG, false);

	if (!rc || e->errors != 1 || !e->cause_is_curl || !e->demoted) {
		fyai_diag_type(e->diag, FYAIET_ERROR,
			       "expected one cause from curl: %u errors, %u demoted",
			       e->errors, e->demoted);
		return -1;
	}
	return 0;
}

int main(void)
{
	struct fyai_curl_pump *pump = NULL;
	struct fyai_diag *diag;
	struct echo e = {0};
	int rc = -1;

	/* A peer that leaves makes a write fail; it must not end us. */
	signal(SIGPIPE, SIG_IGN);

	diag = fyai_diag_create();
	if (!diag)
		return EXIT_FAILURE;
	if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK)
		goto out_diag;

	if (echo_stdio(diag))
		goto out_curl;
	printf("stdio: echoed\n");
	fflush(stdout);

	if (echo_open(&e, diag))
		goto out_curl;
	pump = fyai_curl_pump_create(e.loop, diag);
	fyai_diag_check(diag, pump, out_echo, "cannot make the curl pump");
	if (echo_http(&e, pump))
		goto out_echo;
	printf("http: echoed\n");
	fflush(stdout);

	if (echo_failure(&e, pump))
		goto out_echo;
	printf("failure: one cause reported\n");
	rc = 0;
out_echo:
	fyai_curl_pump_destroy(pump);
	echo_close(&e);
out_curl:
	curl_global_cleanup();
out_diag:
	fyai_diag_destroy(diag);
	return rc ? EXIT_FAILURE : EXIT_SUCCESS;
}
