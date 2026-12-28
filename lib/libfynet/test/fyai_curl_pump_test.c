/*
 * fyai_curl_pump_test.c - the life of the curl pump and of its transfers
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#include "libfydiag.h"
#include "fyai_curl.h"
#include "fyai_loop.h"

#include "fyai_http_mock.h"
#include "fyai_test_registry.h"
#include "fynet_peer.h"
#include "fynet_test.h"

FYAI_TEST_ENTRY(curlpump, url_safety, curlpump_url_safety)
FYAI_TEST_ENTRY(curlpump, life, curlpump_life)
FYAI_TEST_ENTRY(curlpump, timeout, curlpump_timeout)
FYAI_TEST_ENTRY(curlpump, release_and_destroy, curlpump_release)
FYAI_TEST_ENTRY(curlpump, submit_in_callback, curlpump_nested)

static void on_done(struct fyai_curl_transfer *transfer, void *userdata)
{
	int *count = userdata;

	FYAI_TCHECK(fyai_curl_done(transfer));
	(*count)++;
}

static size_t discard(void *ptr, size_t size, size_t n, void *userdata)
{
	(void)ptr;
	(void)userdata;
	return size * n;
}

static CURL *easy_for(const char *url)
{
	CURL *easy = curl_easy_init();

	FYAI_TCHECK(easy);
	FYAI_TCHECK(!curl_easy_setopt(easy, CURLOPT_URL, url));
	FYAI_TCHECK(!curl_easy_setopt(easy, CURLOPT_WRITEFUNCTION, discard));
	FYAI_TCHECK(!curl_easy_setopt(easy, CURLOPT_PROXY, ""));
	return easy;
}

int curlpump_url_safety(void)
{
	const char *const safe[] = {
		"https://example.org", "https://example.org:8443/a?b",
		"http://localhost", "http://localhost:80/x",
		"http://127.0.0.1/", "http://[::1]", "http://[::1]:8080/",
	};
	const char *const unsafe[] = {
		"", "ftp://localhost/", "localhost", "https://", "https:///x",
		"http://example.org/", "http://127.0.0.2/",
		"http://localhost.example.org/", "http://[::2]/",
		"http://[::1/", "http://[::1]x/", "https://user@example.org/",
		"https://example.org/a b", "https://example.org/\n",
		"https://example.org/\x7f", "https://example.org/#f",
		"https://example.org\\x",
	};
	size_t i;

	FYAI_TCHECK(!fyai_http_url_safe(NULL));
	for (i = 0; i < sizeof(safe) / sizeof(*safe); i++)
		FYAI_TCHECK(fyai_http_url_safe(safe[i]));
	for (i = 0; i < sizeof(unsafe) / sizeof(*unsafe); i++)
		FYAI_TCHECK(!fyai_http_url_safe(unsafe[i]));
	return 0;
}

struct pump_test {
	struct fynet_test ft;
	struct fyai_event_loop *el;
	struct fyai_http_mock mock;
};

static void pump_setup(struct pump_test *t,
		       const struct fyai_http_answer *script, size_t n)
{
	memset(t, 0, sizeof(*t));
	curl_global_init(CURL_GLOBAL_DEFAULT);
	fynet_test_setup(&t->ft);
	t->el = fyai_loop_get(t->ft.loop);
	FYAI_TCHECK(t->el);
	fyai_http_mock_start(&t->mock, t->el, t->ft.diag, script, n);
	t->ft.pump = fyai_curl_pump_create(t->ft.loop, t->ft.diag);
	FYAI_TCHECK(t->ft.pump);
}

static void pump_teardown(struct pump_test *t)
{
	fyai_curl_pump_destroy(t->ft.pump);
	t->ft.pump = NULL;
	fyai_http_mock_stop(&t->mock);
	fynet_test_teardown(&t->ft);
	curl_global_cleanup();
}

static void pump_until(struct pump_test *t, const int *count, int want)
{
	struct fynet_got got = { 0 };

	FYNET_PUMP_UNTIL(t->el, -1, &got, *count >= want);
}

int curlpump_life(void)
{
	const struct fyai_http_answer script[] = {
		{ .status = 200, .body = "one" },
		{ .status = 503, .body = "busy" },
	};
	struct fyai_curl_transfer *tr;
	struct pump_test t;
	CURL *easy, *other;
	long status = 0;
	int done = 0;

	pump_setup(&t, script, 2);
	FYAI_TCHECK(!fyai_curl_pump_started(NULL));
	FYAI_TCHECK(!fyai_curl_pump_started(t.ft.pump));
	fyai_curl_pump_abandon(NULL);
	fyai_curl_pump_release(NULL);
	fyai_curl_pump_release(t.ft.pump);
	fyai_curl_pump_destroy(NULL);
	FYAI_TCHECK(!fyai_curl_done(NULL));
	FYAI_TCHECK(fyai_curl_collect(NULL) == CURLE_FAILED_INIT);
	fyai_curl_cancel(NULL);
	fyai_curl_transfer_destroy(NULL);

	FYAI_TCHECK(!fyai_curl_submit(t.ft.pump, NULL, on_done, &done));
	FYAI_TCHECK(fyai_curl_pump_started(t.ft.pump));

	easy = easy_for(t.mock.url);
	tr = fyai_curl_submit(t.ft.pump, easy, on_done, &done);
	FYAI_TCHECK(tr);
	/* One transfer to a handle at a time. */
	FYAI_TCHECK(!fyai_curl_submit(t.ft.pump, easy, on_done, &done));
	FYAI_TCHECK(!fyai_curl_done(tr));
	FYAI_TCHECK(fyai_curl_collect(tr) == CURLE_FAILED_INIT);
	pump_until(&t, &done, 1);
	FYAI_TCHECK(fyai_curl_collect(tr) == CURLE_OK);
	FYAI_TCHECK(!curl_easy_getinfo(easy, CURLINFO_RESPONSE_CODE, &status));
	FYAI_TCHECK(status == 200);
	/* A cancel after the end changes nothing. */
	fyai_curl_cancel(tr);
	FYAI_TCHECK(fyai_curl_collect(tr) == CURLE_OK);
	fyai_curl_transfer_destroy(tr);

	/* A status is not a failure of the transfer. */
	tr = fyai_curl_submit(t.ft.pump, easy, on_done, &done);
	FYAI_TCHECK(tr);
	pump_until(&t, &done, 2);
	FYAI_TCHECK(fyai_curl_collect(tr) == CURLE_OK);
	FYAI_TCHECK(!curl_easy_getinfo(easy, CURLINFO_RESPONSE_CODE, &status));
	FYAI_TCHECK(status == 503 && fyai_http_transient(CURLE_OK, status));
	fyai_curl_transfer_destroy(tr);

	/* A child forgets the multi handle of its parent, and makes its own. */
	other = easy_for(t.mock.url);
	fyai_curl_pump_abandon(t.ft.pump);
	FYAI_TCHECK(!fyai_curl_pump_started(t.ft.pump));
	tr = fyai_curl_submit(t.ft.pump, other, on_done, &done);
	FYAI_TCHECK(tr && fyai_curl_pump_started(t.ft.pump));
	fyai_curl_transfer_destroy(tr);
	fyai_curl_pump_release(t.ft.pump);
	FYAI_TCHECK(!fyai_curl_pump_started(t.ft.pump));
	curl_easy_cleanup(other);
	curl_easy_cleanup(easy);
	pump_teardown(&t);
	return 0;
}

int curlpump_timeout(void)
{
	const struct fyai_http_answer script[] = {
		{ .status = 200, .hold = true },
	};
	struct fyai_curl_transfer *tr;
	struct pump_test t;
	CURL *easy;
	int done = 0;

	pump_setup(&t, script, 1);
	easy = easy_for(t.mock.url);
	/* The answer never comes: only the timer of curl can end this. */
	FYAI_TCHECK(!curl_easy_setopt(easy, CURLOPT_TIMEOUT_MS, 100L));
	tr = fyai_curl_submit(t.ft.pump, easy, on_done, &done);
	FYAI_TCHECK(tr);
	pump_until(&t, &done, 1);
	FYAI_TCHECK(fyai_curl_collect(tr) == CURLE_OPERATION_TIMEDOUT);
	fyai_curl_transfer_destroy(tr);
	curl_easy_cleanup(easy);
	pump_teardown(&t);
	return 0;
}

int curlpump_release(void)
{
	const struct fyai_http_answer script[] = {
		{ .status = 200, .hold = true },
		{ .status = 200, .hold = true },
	};
	struct fyai_curl_transfer *tr;
	struct fynet_got got = { 0 };
	struct pump_test t;
	CURL *easy;
	int done = 0;

	pump_setup(&t, script, 2);
	easy = easy_for(t.mock.url);

	/* A destroyed transfer does not call its owner. */
	tr = fyai_curl_submit(t.ft.pump, easy, on_done, &done);
	FYAI_TCHECK(tr);
	FYNET_PUMP_UNTIL(t.el, -1, &got, t.mock.nheld == 1);
	fyai_curl_transfer_destroy(tr);
	FYNET_PUMP_UNTIL(t.el, -1, &got, t.mock.dropped == 1);
	FYAI_TCHECK(!done);

	/* A release with a transfer under way ends it, with no call. */
	tr = fyai_curl_submit(t.ft.pump, easy, on_done, &done);
	FYAI_TCHECK(tr);
	FYNET_PUMP_UNTIL(t.el, -1, &got, t.mock.nseen == 2);
	fyai_curl_pump_release(t.ft.pump);
	FYAI_TCHECK(fyai_curl_done(tr));
	FYAI_TCHECK(fyai_curl_collect(tr) == CURLE_ABORTED_BY_CALLBACK);
	FYNET_PUMP_UNTIL(t.el, -1, &got, t.mock.dropped == 2);
	FYAI_TCHECK(!done);
	fyai_curl_transfer_destroy(tr);
	curl_easy_cleanup(easy);
	pump_teardown(&t);
	return 0;
}

struct nested {
	struct fyai_curl_pump *pump;
	CURL *next, *dropped;
	struct fyai_curl_transfer *tr;
	int done;
	bool called;
};

/* Submit from the write callback, where curl takes no new transfer. */
static size_t submit_next(void *ptr, size_t size, size_t n, void *userdata)
{
	struct nested *x = userdata;
	struct fyai_curl_transfer *tr;

	(void)ptr;
	if (x->called)
		return size * n;
	x->called = true;
	x->tr = fyai_curl_submit(x->pump, x->next, on_done, &x->done);
	FYAI_TCHECK(x->tr && !fyai_curl_done(x->tr));
	/* One that the owner gives up before curl takes it. */
	tr = fyai_curl_submit(x->pump, x->dropped, on_done, &x->done);
	FYAI_TCHECK(tr);
	fyai_curl_transfer_destroy(tr);
	return size * n;
}

int curlpump_nested(void)
{
	const struct fyai_http_answer script[] = {
		{ .status = 200, .body = "one" },
		{ .status = 200, .body = "two" },
	};
	struct fyai_curl_transfer *tr;
	struct nested x = { 0 };
	struct pump_test t;
	CURL *easy;

	pump_setup(&t, script, 2);
	x.pump = t.ft.pump;
	x.next = easy_for(t.mock.url);
	x.dropped = easy_for(t.mock.url);
	easy = easy_for(t.mock.url);
	FYAI_TCHECK(!curl_easy_setopt(easy, CURLOPT_WRITEFUNCTION, submit_next));
	FYAI_TCHECK(!curl_easy_setopt(easy, CURLOPT_WRITEDATA, &x));
	tr = fyai_curl_submit(t.ft.pump, easy, on_done, &x.done);
	FYAI_TCHECK(tr);
	pump_until(&t, &x.done, 2);
	FYAI_TCHECK(x.called);
	FYAI_TCHECK(fyai_curl_collect(tr) == CURLE_OK);
	FYAI_TCHECK(fyai_curl_collect(x.tr) == CURLE_OK);
	fyai_curl_transfer_destroy(tr);
	fyai_curl_transfer_destroy(x.tr);
	curl_easy_cleanup(easy);
	curl_easy_cleanup(x.next);
	curl_easy_cleanup(x.dropped);
	pump_teardown(&t);
	return 0;
}
