/*
 * fyai_curl_test.c - tests for event-driven curl transfers
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#define FYAI_MODULE FYAIEM_UNKNOWN

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <netinet/in.h>
#include <poll.h>
#include <unistd.h>

#include "fyai_curl.h"
#include "fyai_event.h"
#include "fyai_test.h"

#include "libfydiag.h"
#include "fyai_loop.h"
#include "fyai_test_registry.h"
#include "fynet_test.h"

FYAI_TEST_ENTRY(curl, completion_is_deferred, curl_completion_is_deferred)
FYAI_TEST_ENTRY(curl, cancel_is_deferred, curl_cancel_is_deferred)
FYAI_TEST_ENTRY(curl, cancel_from_write_callback, curl_cancel_from_write_callback)
FYAI_TEST_ENTRY(curl, simultaneous_transfers, curl_simultaneous_transfers)
FYAI_TEST_ENTRY(curl, transient_status, curl_transient_status)

#define TEST_BOUND_MS 5000

struct completion {
	volatile bool done;
	unsigned int count;
};

struct server_ready {
	volatile bool ready;
};

struct write_cancel {
	struct fyai_curl_transfer *transfer;
	unsigned int calls;
};

struct write_reenter {
	struct fyai_event_loop *el;
	bool pumped;
};

static size_t discard_data(void *ptr, size_t size, size_t nmemb,
			   void *userdata)
{
	(void)ptr;
	(void)userdata;
	return size * nmemb;
}

static size_t cancel_from_write(void *ptr, size_t size, size_t nmemb,
				void *userdata)
{
	struct write_cancel *cancel;

	(void)ptr;
	cancel = userdata;
	FYAI_TCHECK(cancel->transfer);
	cancel->calls++;
	fyai_curl_cancel(cancel->transfer);
	return size * nmemb;
}

static size_t reenter_from_write(void *ptr, size_t size, size_t nmemb,
				 void *userdata)
{
	struct write_reenter *reenter = userdata;

	(void)ptr;
	if (!reenter->pumped) {
		reenter->pumped = true;
		FYAI_TCHECK(fyai_event_loop_step(reenter->el, 0) >= 0);
	}
	return size * nmemb;
}

static void transfer_complete(struct fyai_curl_transfer *transfer,
			      void *userdata)
{
	struct completion *completion;

	FYAI_TCHECK(fyai_curl_done(transfer));
	completion = userdata;
	completion->count++;
	completion->done = true;
}

static CURL *easy_create(const char *url)
{
	CURL *easy;

	easy = curl_easy_init();
	FYAI_TCHECK(easy);
	FYAI_TCHECK(curl_easy_setopt(easy, CURLOPT_URL, url) == CURLE_OK);
	FYAI_TCHECK(curl_easy_setopt(easy, CURLOPT_WRITEFUNCTION,
				     discard_data) == CURLE_OK);
	return easy;
}

static enum fyai_event_action server_ready_cb(const struct fyai_event *ev)
{
	struct server_ready *ready;
	char byte;

	ready = ev->userdata;
	if (read(ev->fd, &byte, 1) == 1)
		ready->ready = true;
	return FYAIEA_CONTINUE;
}

static void server_child(int listener, int ready_fd, int release_fd)
{
	char request[1024];
	static const char response[] =
		"HTTP/1.1 200 OK\r\n"
		"Content-Length: 2\r\n"
		"Connection: close\r\n\r\n"
		"ok";
	int clients[2];
	char byte;
	int i;

	for (i = 0; i < 2; i++) {
		struct pollfd fds[2] = {
			{ .fd = listener, .events = POLLIN },
			{ .fd = release_fd, .events = POLLIN },
		};

		/*
		 * The test releases after both requests. An event on its pipe
		 * here means that it ended; do not outlive it.
		 */
		if (poll(fds, 2, -1) < 0 || fds[1].revents)
			_exit(1);
		clients[i] = accept(listener, NULL, NULL);
		if (clients[i] < 0)
			_exit(1);
		if (read(clients[i], request, sizeof(request)) <= 0)
			_exit(1);
	}
	if (write(ready_fd, "r", 1) != 1)
		_exit(1);
	if (read(release_fd, &byte, 1) != 1)
		_exit(1);
	for (i = 0; i < 2; i++) {
		if (write(clients[i], response, sizeof(response) - 1) !=
		    (ssize_t)(sizeof(response) - 1))
			_exit(1);
		close(clients[i]);
	}
	close(listener);
	_exit(0);
}

static void test_completion_is_deferred(struct fynet_test *ft)
{
	struct fyai_curl_transfer *transfer;
	struct fyai_event_loop *el;
	struct completion completion;
	CURL *easy;
	int rc;

	memset(&completion, 0, sizeof(completion));
	easy = easy_create("file:///etc/hosts");
	transfer = fyai_curl_submit(ft->pump, easy, transfer_complete,
				    &completion);
	FYAI_TCHECK(transfer);
	FYAI_TCHECK(!completion.done);

	el = fyai_loop_get(ft->loop);
	FYAI_TCHECK(el);
	rc = fyai_event_loop_run_until(el, &completion.done, TEST_BOUND_MS);
	FYAI_TCHECK(!rc);
	FYAI_TCHECK(completion.count == 1);
	FYAI_TCHECK(fyai_curl_collect(transfer) == CURLE_OK);

	fyai_curl_transfer_destroy(transfer);
	curl_easy_cleanup(easy);
	printf("ok - curl completion is deferred\n");
}

static void test_cancel_is_deferred(struct fynet_test *ft)
{
	struct fyai_curl_transfer *transfer;
	struct fyai_event_loop *el;
	struct completion completion;
	CURL *easy;
	int rc;

	memset(&completion, 0, sizeof(completion));
	easy = easy_create("http://127.0.0.1:1/");
	transfer = fyai_curl_submit(ft->pump, easy, transfer_complete,
				    &completion);
	FYAI_TCHECK(transfer);

	fyai_curl_cancel(transfer);
	FYAI_TCHECK(fyai_curl_done(transfer));
	FYAI_TCHECK(!completion.done);

	el = fyai_loop_get(ft->loop);
	FYAI_TCHECK(el);
	rc = fyai_event_loop_run_until(el, &completion.done, TEST_BOUND_MS);
	FYAI_TCHECK(!rc);
	FYAI_TCHECK(completion.count == 1);
	FYAI_TCHECK(fyai_curl_collect(transfer) ==
		    CURLE_ABORTED_BY_CALLBACK);

	fyai_curl_transfer_destroy(transfer);
	curl_easy_cleanup(easy);
	printf("ok - curl cancellation is deferred\n");
}

static void test_cancel_from_write_callback(struct fynet_test *ft)
{
	struct fyai_curl_transfer *transfer;
	struct fyai_event_loop *el;
	struct completion completion;
	struct write_cancel cancel;
	CURL *easy;
	int rc;

	memset(&completion, 0, sizeof(completion));
	memset(&cancel, 0, sizeof(cancel));
	easy = easy_create("file:///etc/hosts");
	FYAI_TCHECK(curl_easy_setopt(easy, CURLOPT_WRITEFUNCTION,
				     cancel_from_write) == CURLE_OK);
	FYAI_TCHECK(curl_easy_setopt(easy, CURLOPT_WRITEDATA, &cancel) ==
		    CURLE_OK);
	transfer = fyai_curl_submit(ft->pump, easy, transfer_complete,
				    &completion);
	FYAI_TCHECK(transfer);
	cancel.transfer = transfer;

	el = fyai_loop_get(ft->loop);
	FYAI_TCHECK(el);
	rc = fyai_event_loop_run_until(el, &completion.done, TEST_BOUND_MS);
	FYAI_TCHECK(!rc);
	FYAI_TCHECK(cancel.calls > 0);
	FYAI_TCHECK(completion.count == 1);
	FYAI_TCHECK(fyai_curl_collect(transfer) ==
		    CURLE_ABORTED_BY_CALLBACK);

	fyai_curl_transfer_destroy(transfer);
	curl_easy_cleanup(easy);
	printf("ok - curl cancellation from write callback\n");
}

static void test_simultaneous_transfers(struct fynet_test *ft)
{
	struct fyai_curl_transfer *first;
	struct fyai_curl_transfer *second;
	struct fyai_event_loop *el;
	struct fyai_event_source *ready_src;
	struct completion a;
	struct completion b;
	struct server_ready ready;
	struct write_reenter reenter;
	struct sockaddr_in addr;
	socklen_t addr_len;
	CURL *easy_a;
	CURL *easy_b;
	char url[128];
	int ready_pipe[2];
	int release_pipe[2];
	int listener;
	int status;
	int rc;
	pid_t pid;

	memset(&a, 0, sizeof(a));
	memset(&b, 0, sizeof(b));
	memset(&ready, 0, sizeof(ready));
	memset(&reenter, 0, sizeof(reenter));
	memset(&addr, 0, sizeof(addr));
	listener = socket(AF_INET, SOCK_STREAM, 0);
	FYAI_TCHECK(listener >= 0);
	addr.sin_family = AF_INET;
	addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	FYAI_TCHECK(!bind(listener, (struct sockaddr *)&addr, sizeof(addr)));
	FYAI_TCHECK(!listen(listener, 2));
	addr_len = sizeof(addr);
	FYAI_TCHECK(!getsockname(listener, (struct sockaddr *)&addr, &addr_len));
	FYAI_TCHECK(!pipe(ready_pipe));
	FYAI_TCHECK(!pipe(release_pipe));

	pid = fork();
	FYAI_TCHECK(pid >= 0);
	if (!pid) {
		close(ready_pipe[0]);
		close(release_pipe[1]);
		server_child(listener, ready_pipe[1], release_pipe[0]);
	}
	close(listener);
	close(ready_pipe[1]);
	close(release_pipe[0]);

	snprintf(url, sizeof(url), "http://127.0.0.1:%u/",
		 (unsigned int)ntohs(addr.sin_port));
	easy_a = easy_create(url);
	easy_b = easy_create(url);
	reenter.el = fyai_loop_get(ft->loop);
	FYAI_TCHECK(reenter.el);
	FYAI_TCHECK(curl_easy_setopt(easy_a, CURLOPT_WRITEFUNCTION,
				     reenter_from_write) == CURLE_OK);
	FYAI_TCHECK(curl_easy_setopt(easy_a, CURLOPT_WRITEDATA, &reenter) ==
		    CURLE_OK);
	FYAI_TCHECK(curl_easy_setopt(easy_a, CURLOPT_FRESH_CONNECT, 1L) ==
		    CURLE_OK);
	FYAI_TCHECK(curl_easy_setopt(easy_b, CURLOPT_FRESH_CONNECT, 1L) ==
		    CURLE_OK);
	first = fyai_curl_submit(ft->pump, easy_a, transfer_complete, &a);
	second = fyai_curl_submit(ft->pump, easy_b, transfer_complete, &b);
	FYAI_TCHECK(first);
	FYAI_TCHECK(second);
	FYAI_TCHECK(!a.done && !b.done);

	el = reenter.el;
	FYAI_TCHECK(el);
	rc = fyai_event_add_fd(el, ready_pipe[0], FYAIEV_READ,
			       server_ready_cb, &ready, &ready_src);
	FYAI_TCHECK(!rc);
	rc = fyai_event_loop_run_until(el, &ready.ready, TEST_BOUND_MS);
	FYAI_TCHECK(!rc);
	fyai_event_source_remove(ready_src);
	close(ready_pipe[0]);
	FYAI_TCHECK(!fyai_curl_done(first));
	FYAI_TCHECK(!fyai_curl_done(second));
	FYAI_TCHECK(write(release_pipe[1], "g", 1) == 1);
	close(release_pipe[1]);

	while (!a.done || !b.done) {
		rc = fyai_event_loop_step(el, TEST_BOUND_MS);
		FYAI_TCHECK(rc >= 0);
	}
	FYAI_TCHECK(a.count == 1);
	FYAI_TCHECK(b.count == 1);
	FYAI_TCHECK(reenter.pumped);
	FYAI_TCHECK(fyai_curl_collect(first) == CURLE_OK);
	FYAI_TCHECK(fyai_curl_collect(second) == CURLE_OK);

	fyai_curl_transfer_destroy(first);
	fyai_curl_transfer_destroy(second);
	curl_easy_cleanup(easy_a);
	curl_easy_cleanup(easy_b);
	FYAI_TCHECK(waitpid(pid, &status, 0) == pid);
	FYAI_TCHECK(WIFEXITED(status) && !WEXITSTATUS(status));
	printf("ok - simultaneous curl transfers\n");
}

/* Run one test with an isolated curl context. */
static int curl_run(void (*testfn)(struct fynet_test *ft))
{
	struct fynet_test ft;

	FYAI_TCHECK(curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK);
	fynet_test_setup(&ft);
	ft.pump = fyai_curl_pump_create(ft.loop, ft.diag);
	FYAI_TCHECK(ft.pump);

	testfn(&ft);

	fynet_test_teardown(&ft);
	curl_global_cleanup();
	return 0;
}

int curl_completion_is_deferred(void)
{
	return curl_run(test_completion_is_deferred);
}

int curl_cancel_is_deferred(void)
{
	return curl_run(test_cancel_is_deferred);
}

int curl_cancel_from_write_callback(void)
{
	return curl_run(test_cancel_from_write_callback);
}

int curl_simultaneous_transfers(void)
{
	return curl_run(test_simultaneous_transfers);
}

/* What a retry can cure, and what is the answer of the server. */
/* Only a condition that can pass on its own is worth repeating. */
int curl_transient_status(void)
{
	FYAI_TCHECK(fyai_http_transient(CURLE_OK, 429));
	FYAI_TCHECK(fyai_http_transient(CURLE_OK, 503));
	FYAI_TCHECK(fyai_http_transient(CURLE_OK, 408));
	FYAI_TCHECK(fyai_http_transient(CURLE_OPERATION_TIMEDOUT, 0));
	FYAI_TCHECK(fyai_http_transient(CURLE_COULDNT_CONNECT, 0));
	/* The provider's own answer: repeating it asks the same question. */
	FYAI_TCHECK(!fyai_http_transient(CURLE_OK, 400));
	FYAI_TCHECK(!fyai_http_transient(CURLE_OK, 401));
	FYAI_TCHECK(!fyai_http_transient(CURLE_OK, 404));
	FYAI_TCHECK(!fyai_http_transient(CURLE_OK, 200));
	return 0;
}
