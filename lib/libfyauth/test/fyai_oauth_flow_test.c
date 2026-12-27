/* SPDX-License-Identifier: MIT */
/*
 * The states, the answers to the browser, the port choice and the argument
 * checks of the redirect receiver.
 */
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <arpa/inet.h>
#include <netinet/in.h>

#include "fyai_event.h"
#include "fyai_loop.h"
#include "fyai_oauth.h"
#include "fyai_test.h"
#include "fyai_test_registry.h"
#include "fyai_test_scratch.h"
#include "libfydiag.h"

FYAI_TEST_ENTRY(oauth_flow, state_names, oauth_flow_state_names)
FYAI_TEST_ENTRY(oauth_flow, pasted_redirects, oauth_flow_pasted)
FYAI_TEST_ENTRY(oauth_flow, browser_answers, oauth_flow_answers)
FYAI_TEST_ENTRY(oauth_flow, browser_gone, oauth_flow_browser_gone)
FYAI_TEST_ENTRY(oauth_flow, ports_and_arguments, oauth_flow_ports)
FYAI_TEST_ENTRY(oauth_flow, open_browser, oauth_flow_open_browser)

#define FLOW_STATE	"flow-state"
#define FLOW_PATH	"/cb"
#define FLOW_BOUND_MS	30000

struct flow_ctx {
	struct fyai_diag *diag;
	struct fyai_loop *loop;
	struct fyai_event_loop *el;
	unsigned short port0;
	struct fyai_oauth_params params;
};

static void flow_setup(struct flow_ctx *ctx)
{
	memset(ctx, 0, sizeof(*ctx));
	ctx->diag = fyai_diag_create();
	ctx->loop = fyai_loop_create(ctx->diag);
	FYAI_TCHECK(ctx->diag && ctx->loop);
	ctx->el = fyai_event_loop_create(ctx->loop);
	FYAI_TCHECK(ctx->el);
	ctx->params.path = FLOW_PATH;
	ctx->params.ports = &ctx->port0;
	ctx->params.nports = 1;
	ctx->params.state = FLOW_STATE;
}

static void flow_teardown(struct flow_ctx *ctx)
{
	fyai_event_loop_destroy(ctx->el);
	fyai_loop_destroy(ctx->loop);
	fyai_diag_destroy(ctx->diag);
}

static struct fyai_oauth_flow *flow_new(struct flow_ctx *ctx)
{
	struct fyai_oauth_flow *f = NULL;
	int rc;

	rc = fyai_oauth_flow_start(ctx->diag, ctx->el, &ctx->params, NULL,
				   NULL, &f);
	FYAI_TCHECK(!rc && f);
	return f;
}

static int browser_send(unsigned short port, const char *request)
{
	struct sockaddr_in sa = {
		.sin_family = AF_INET,
		.sin_port = htons(port),
	};
	int fd;
	ssize_t n;

	sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	fd = socket(AF_INET, SOCK_STREAM, 0);
	FYAI_TCHECK(fd >= 0);
	FYAI_TCHECK(!connect(fd, (struct sockaddr *)&sa, sizeof(sa)));
	n = write(fd, request, strlen(request));
	FYAI_TCHECK(n == (ssize_t)strlen(request));
	return fd;
}

/* Run the loop until the receiver closes @fd; return the whole answer. */
static void browser_read(struct flow_ctx *ctx, int fd, char *buf, size_t size)
{
	fyai_event_ms_t end = fyai_event_now_ms() + FLOW_BOUND_MS;
	size_t got = 0;
	ssize_t n;

	while (fyai_event_now_ms() < end) {
		n = recv(fd, buf + got, size - 1 - got, MSG_DONTWAIT);
		if (n > 0) {
			got += (size_t)n;
			continue;
		}
		if (!n)
			break;
		FYAI_TCHECK(errno == EAGAIN || errno == EWOULDBLOCK);
		fyai_event_loop_step(ctx->el, 10);
	}
	buf[got] = '\0';
	close(fd);
}

static void wait_settled(struct flow_ctx *ctx, struct fyai_oauth_flow *f)
{
	fyai_event_ms_t end = fyai_event_now_ms() + FLOW_BOUND_MS;

	while (fyai_oauth_flow_state(f) == FYAI_OAUTH_LISTENING &&
	       fyai_event_now_ms() < end)
		fyai_event_loop_step(ctx->el, 10);
	FYAI_TCHECK(fyai_oauth_flow_state(f) != FYAI_OAUTH_LISTENING);
}

int oauth_flow_state_names(void)
{
	const char *const names[] = {
		"listening", "got-code", "timed-out", "bad-state", "failed",
	};
	int i;

	for (i = FYAI_OAUTH_LISTENING; i <= FYAI_OAUTH_FAILED; i++) {
		FYAI_TCHECK(!strcmp(fyai_oauth_state_string(i), names[i]));
		FYAI_TCHECK(fyai_oauth_state_is_terminal(i) ==
			    (i != FYAI_OAUTH_LISTENING));
	}
	FYAI_TCHECK(!strcmp(fyai_oauth_state_string(99), "unknown"));

	/* No flow reads as a failed one with nothing in it. */
	FYAI_TCHECK(fyai_oauth_flow_state(NULL) == FYAI_OAUTH_FAILED);
	FYAI_TCHECK(!fyai_oauth_flow_port(NULL));
	FYAI_TCHECK(!fyai_oauth_flow_code(NULL));
	FYAI_TCHECK(!fyai_oauth_flow_iss(NULL));
	fyai_oauth_flow_finish(NULL, true);
	fyai_oauth_flow_destroy(NULL);
	fyai_oauth_pkce_cleanup(NULL);
	return 0;
}

int oauth_flow_pasted(void)
{
	const struct {
		const char *request;
		enum fyai_oauth_state state;
	} bad[] = {
		{ "GET /cb?code=c HTTP/1.1", FYAI_OAUTH_BAD_STATE },
		{ "GET /cb?code=c&state=flow-statex HTTP/1.1",
		  FYAI_OAUTH_BAD_STATE },
		{ "GET /cb?code=c&state=flow-stat HTTP/1.1",
		  FYAI_OAUTH_BAD_STATE },
		{ "GET /cb?state=" FLOW_STATE " HTTP/1.1", FYAI_OAUTH_FAILED },
		/* An empty code last in the query: see the report on "code=&". */
		{ "GET /cb?state=" FLOW_STATE "&xcode=c HTTP/1.1",
		  FYAI_OAUTH_FAILED },
	};
	struct flow_ctx ctx;
	struct fyai_oauth_flow *f;
	size_t i;

	flow_setup(&ctx);
	for (i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
		f = flow_new(&ctx);
		fyai_oauth_flow_redirect(f, bad[i].request);
		FYAI_TCHECK(fyai_oauth_flow_state(f) == bad[i].state);
		FYAI_TCHECK(!fyai_oauth_flow_error(f));
		fyai_oauth_flow_destroy(f);
	}

	f = flow_new(&ctx);
	fyai_oauth_flow_redirect(f, "GET /cb?iss=https%3A%2F%2Fas.example"
				 "&code=a%2Bb&state=" FLOW_STATE " HTTP/1.1");
	FYAI_TCHECK(fyai_oauth_flow_state(f) == FYAI_OAUTH_GOT_CODE);
	FYAI_TCHECK(!strcmp(fyai_oauth_flow_code(f), "a+b"));
	FYAI_TCHECK(!strcmp(fyai_oauth_flow_iss(f), "https://as.example"));
	FYAI_TCHECK(!fyai_oauth_flow_client_id(f));
	/* A second redirect changes nothing. */
	fyai_oauth_flow_redirect(f, "GET /cb?code=other&state=wrong HTTP/1.1");
	FYAI_TCHECK(fyai_oauth_flow_state(f) == FYAI_OAUTH_GOT_CODE);
	FYAI_TCHECK(!strcmp(fyai_oauth_flow_code(f), "a+b"));
	/* No connection waits, so there is nothing to answer. */
	fyai_oauth_flow_finish(f, true);
	fyai_oauth_flow_destroy(f);
	flow_teardown(&ctx);
	return 0;
}

int oauth_flow_answers(void)
{
	static const char redirect[] = "GET /cb?code=c&state=" FLOW_STATE
				       " HTTP/1.1\r\nHost: x\r\n\r\n";
	const char *const strays[] = {
		"POST /cb?code=c&state=" FLOW_STATE " HTTP/1.1\r\n"
		"Host: x\r\nContent-Length: 0\r\n\r\n",
		"GET /cbx?code=c&state=" FLOW_STATE " HTTP/1.1\r\n"
		"Host: x\r\n\r\n",
		"GET /cb HTTP/1.1\r\nHost: x\r\n\r\n",
		"GET /other?state=x HTTP/1.1\r\nHost: x\r\n\r\n",
	};
	struct flow_ctx ctx;
	struct fyai_oauth_flow *f;
	char answer[1024];
	size_t i;
	int ok, fd;

	flow_setup(&ctx);
	f = flow_new(&ctx);
	for (i = 0; i < sizeof(strays) / sizeof(strays[0]); i++) {
		fd = browser_send(fyai_oauth_flow_port(f), strays[i]);
		browser_read(&ctx, fd, answer, sizeof(answer));
		FYAI_TCHECK(!strncmp(answer, "HTTP/1.1 404 ", 13));
		FYAI_TCHECK(strstr(answer, "Not found.\n"));
		FYAI_TCHECK(fyai_oauth_flow_state(f) == FYAI_OAUTH_LISTENING);
	}
	fyai_oauth_flow_destroy(f);

	for (ok = 0; ok < 2; ok++) {
		f = flow_new(&ctx);
		fd = browser_send(fyai_oauth_flow_port(f), redirect);
		wait_settled(&ctx, f);
		fyai_oauth_flow_finish(f, ok);
		fyai_oauth_flow_finish(f, !ok);	/* answered already */
		browser_read(&ctx, fd, answer, sizeof(answer));
		FYAI_TCHECK(!strncmp(answer, ok ? "HTTP/1.1 200 " :
				     "HTTP/1.1 400 ", 13));
		FYAI_TCHECK(strstr(answer, ok ? "Login complete." :
				   "Login failed.\n"));
		fyai_oauth_flow_destroy(f);
	}
	flow_teardown(&ctx);
	return 0;
}

/* A browser that leaves before the verdict is not answered. */
int oauth_flow_browser_gone(void)
{
	struct flow_ctx ctx;
	struct fyai_oauth_flow *f;
	struct linger lg = { .l_onoff = 1 };
	int fd, i;

	flow_setup(&ctx);
	f = flow_new(&ctx);
	fd = browser_send(fyai_oauth_flow_port(f), "GET /cb?code=c&state="
			  FLOW_STATE " HTTP/1.1\r\nHost: x\r\n\r\n");
	wait_settled(&ctx, f);
	/* Reset the connection, so that the receiver sees it end. */
	FYAI_TCHECK(!setsockopt(fd, SOL_SOCKET, SO_LINGER, &lg, sizeof(lg)));
	close(fd);
	for (i = 0; i < 20; i++)
		fyai_event_loop_step(ctx.el, 5);
	fyai_oauth_flow_finish(f, true);
	FYAI_TCHECK(fyai_oauth_flow_state(f) == FYAI_OAUTH_GOT_CODE);
	FYAI_TCHECK(!strcmp(fyai_oauth_flow_code(f), "c"));
	fyai_oauth_flow_destroy(f);
	flow_teardown(&ctx);
	return 0;
}

int oauth_flow_ports(void)
{
	struct flow_ctx ctx;
	struct fyai_oauth_flow *busy, *f = NULL;
	unsigned short ports[2];
	int rc;

	flow_setup(&ctx);
	rc = fyai_oauth_flow_start(ctx.diag, NULL, &ctx.params, NULL, NULL, &f);
	FYAI_TCHECK(rc == -1 && !f);
	rc = fyai_oauth_flow_start(ctx.diag, ctx.el, NULL, NULL, NULL, &f);
	FYAI_TCHECK(rc == -1 && !f);
	rc = fyai_oauth_flow_start(ctx.diag, ctx.el, &ctx.params, NULL, NULL,
				   NULL);
	FYAI_TCHECK(rc == -1);

	busy = flow_new(&ctx);
	ports[0] = fyai_oauth_flow_port(busy);
	ports[1] = 0;
	ctx.params.ports = ports;

	/* Every port taken, or none given: the flow does not start. */
	rc = fyai_oauth_flow_start(ctx.diag, ctx.el, &ctx.params, NULL, NULL,
				   &f);
	FYAI_TCHECK(rc == -1 && !f);
	ctx.params.nports = 0;
	rc = fyai_oauth_flow_start(ctx.diag, ctx.el, &ctx.params, NULL, NULL,
				   &f);
	FYAI_TCHECK(rc == -1 && !f);

	/* The first free port of the list is taken. */
	ctx.params.nports = 2;
	f = flow_new(&ctx);
	FYAI_TCHECK(fyai_oauth_flow_port(f) &&
		    fyai_oauth_flow_port(f) != ports[0]);
	fyai_oauth_flow_destroy(f);
	fyai_oauth_flow_destroy(busy);
	flow_teardown(&ctx);
	return 0;
}

/* The program gets the URL as its one argument: touch makes that file. */
int oauth_flow_open_browser(void)
{
	const char *dir = fyai_test_scratch_dir("browser");
	char path[512];
	struct stat st;
	pid_t pid;
	int status = -1;

	FYAI_TCHECK(dir);
	fyai_test_path(path, sizeof(path), "%s/opened?a=1&b=2", dir);
	fyai_oauth_open_browser("touch", path);
	pid = waitpid(-1, &status, 0);
	FYAI_TCHECK(pid > 0 && WIFEXITED(status) && !WEXITSTATUS(status));
	FYAI_TCHECK(!stat(path, &st));
	FYAI_TCHECK(!fyai_test_scratch_add(path));

	/* A program that does not exist is not fatal and leaves no child. */
	fyai_oauth_open_browser("/nonexistent/fyai-browser", path);
	pid = waitpid(-1, &status, 0);
	FYAI_TCHECK((pid < 0 && errno == ECHILD) ||
		    (WIFEXITED(status) && WEXITSTATUS(status) == 127));
	return 0;
}
