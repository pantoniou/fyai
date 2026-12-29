/*
 * fyai_curl.c - run a curl transfer on the event loop
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 *
 * curl's multi interface in its socket-driven form: curl tells us which
 * descriptors it cares about (CURLMOPT_SOCKETFUNCTION) and when it next wants
 * to be poked (CURLMOPT_TIMERFUNCTION), we turn both into event sources, and
 * every wakeup is handed back through curl_multi_socket_action().
 *
 * The multi handle and the loop are both per-invocation, not per-transfer.
 * That is not an optimisation, it is a correctness requirement:
 *
 *  - the multi handle owns curl's connection pool, so a fresh one per request
 *    drops every keep-alive connection;
 *  - curl keeps watching the socket of a pooled connection between transfers,
 *    so the sources describing those sockets have to outlive the transfer that
 *    registered them. A per-transfer loop recycles them underneath curl and
 *    hands the next transfer a source belonging to a destroyed loop.
 *
 * Transfers are submitted asynchronously and complete through a callback.
 */

#define FYAI_MODULE FYAIEM_STREAM

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include "libfydiag.h"
#include "fynet_diag.h"
#include "fyai_curl.h"
#include "fyai_event.h"
#include "fyai_loop.h"

struct fyai_curl_sock;
struct fyai_curl_state;

static void fyai_curl_notify(void *userdata);
static void fyai_curl_kick(void *userdata);
static void fyai_curl_timeout(void *userdata);

/* The phase of a submitted transfer. It only moves forward. */
enum fyai_curl_phase {
	FYAI_CURL_ACTIVE,	/* in the multi handle */
	FYAI_CURL_DONE,		/* it has a result; the owner is not told yet */
	FYAI_CURL_NOTIFIED,	/* the owner has been told */
};

struct fyai_curl_transfer {
	struct fyai_curl_transfer *next;
	struct fyai_curl_state *state;
	CURL *easy;
	fyai_curl_complete_fn complete;
	void *userdata;
	CURLcode result;
	enum fyai_curl_phase phase;
	bool cancel_pending;	/* a cancel that came while a callback ran */
	bool added;		/* the multi handle has it */
};

struct fyai_curl_pump {
	struct fyai_loop *loop;
	struct fyai_diag *diag;
	struct fyai_curl_state *state;	/* NULL until the first transfer */
};

/* Per-invocation curl plumbing. */
struct fyai_curl_state {
	struct fyai_curl_pump *pump;
	struct fyai_event_loop *el;
	struct fyai_event_source *timer;
	struct fyai_curl_sock *socks;
	struct fyai_curl_transfer *transfers;
	CURLM *multi;

	int running;
	bool failed;
	bool dispatching;
	bool action_pending;
};

static inline struct fyai_diag *fyai_curl_state_diag(const struct fyai_curl_state *o)
{
	return o->pump->diag;
}

/* One watched socket. curl_multi_assign() keeps this on the socket itself. */
struct fyai_curl_sock {
	struct fyai_curl_sock *next;
	struct fyai_curl_state *state;
	struct fyai_event_source *src;
	curl_socket_t fd;
};

static struct fyai_curl_transfer *
fyai_curl_transfer_find(struct fyai_curl_state *state, CURL *easy)
{
	struct fyai_curl_transfer *transfer;

	for (transfer = state->transfers; transfer; transfer = transfer->next)
		if (transfer->easy == easy)
			return transfer;
	return NULL;
}

static void
fyai_curl_transfer_unlink(struct fyai_curl_transfer *transfer)
{
	struct fyai_curl_state *state;
	struct fyai_curl_transfer **pp;

	state = transfer->state;
	if (!state)
		return;
	for (pp = &state->transfers; *pp; pp = &(*pp)->next) {
		if (*pp == transfer) {
			*pp = transfer->next;
			break;
		}
	}
	transfer->next = NULL;
	transfer->state = NULL;
}

static void fyai_curl_transfer_finish(struct fyai_curl_transfer *transfer,
				      CURLcode result)
{
	struct fyai_curl_state *state;

	if (!transfer || transfer->phase != FYAI_CURL_ACTIVE)
		return;
	state = transfer->state;
	if (state && transfer->added)
		(void)curl_multi_remove_handle(state->multi, transfer->easy);
	transfer->result = result;
	transfer->phase = FYAI_CURL_DONE;
	if (state)
		(void)fyai_event_defer(state->el, fyai_curl_notify, state);
}

static void fyai_curl_fail_all(struct fyai_curl_state *state, CURLcode result)
{
	struct fyai_curl_transfer *transfer;
	struct fyai_curl_transfer *next;

	for (transfer = state->transfers; transfer; transfer = next) {
		next = transfer->next;
		fyai_curl_transfer_finish(transfer, result);
	}
}

static void fyai_curl_cancel_pending(struct fyai_curl_state *state)
{
	struct fyai_curl_transfer *transfer;
	struct fyai_curl_transfer *next;

	for (transfer = state->transfers; transfer; transfer = next) {
		next = transfer->next;
		if (!transfer->cancel_pending)
			continue;
		transfer->cancel_pending = false;
		fyai_curl_transfer_finish(transfer,
					  CURLE_ABORTED_BY_CALLBACK);
	}
}

/*
 * Give @transfer to curl. From a callback of curl this does nothing: curl takes
 * no new transfer there, and the next action gives it.
 */
static CURLMcode fyai_curl_add(struct fyai_curl_transfer *transfer)
{
	CURLMcode mc;

	mc = curl_multi_add_handle(transfer->state->multi, transfer->easy);
	if (mc == CURLM_RECURSIVE_API_CALL)
		return CURLM_OK;
	transfer->added = mc == CURLM_OK;
	return mc;
}

/* Give curl the transfers that were submitted from its callbacks, in order. */
static void fyai_curl_add_pending(struct fyai_curl_state *state)
{
	struct fyai_curl_transfer *transfer, *oldest;
	CURLMcode mc;

	for (;;) {
		/* The list holds the newest first. */
		oldest = NULL;
		for (transfer = state->transfers; transfer;
		     transfer = transfer->next)
			if (transfer->phase == FYAI_CURL_ACTIVE &&
			    !transfer->added)
				oldest = transfer;
		if (!oldest)
			return;
		mc = fyai_curl_add(oldest);
		if (mc != CURLM_OK) {
			fynet_error(fyai_curl_state_diag(state),
				    "curl multi failed: %s",
				    curl_multi_strerror(mc));
			fyai_curl_transfer_finish(oldest, CURLE_FAILED_INIT);
		} else if (!oldest->added) {
			return;
		}
	}
}

/* Collect finished transfers. */
static void fyai_curl_reap(struct fyai_curl_state *state)
{
	struct CURLMsg *msg;
	struct fyai_curl_transfer *transfer;
	int left;

	for (;;) {
		msg = curl_multi_info_read(state->multi, &left);
		if (!msg)
			break;
		if (msg->msg != CURLMSG_DONE)
			continue;
		transfer = fyai_curl_transfer_find(state, msg->easy_handle);
		if (transfer)
			fyai_curl_transfer_finish(transfer, msg->data.result);
	}
}

/* Hand a readiness (or timeout) back to curl and harvest what it finished. */
static void fyai_curl_action(struct fyai_curl_state *state, curl_socket_t fd,
			     int mask)
{
	CURLMcode mc;

	/* Defer readiness because libcurl rejects recursive multi calls. */
	if (state->dispatching) {
		if (!state->action_pending) {
			state->action_pending = true;
			(void)fyai_event_defer(state->el, fyai_curl_kick, state);
		}
		return;
	}
	fyai_curl_add_pending(state);
	state->dispatching = true;
	mc = curl_multi_socket_action(state->multi, fd, mask, &state->running);
	state->dispatching = false;
	fyai_curl_cancel_pending(state);
	if (mc != CURLM_OK) {
		state->failed = true;
		fynet_error(fyai_curl_state_diag(state),
			    "curl multi failed: %s", curl_multi_strerror(mc));
		fyai_curl_fail_all(state, CURLE_FAILED_INIT);
		return;
	}
	fyai_curl_add_pending(state);
	fyai_curl_reap(state);
}

static enum fyai_event_action fyai_curl_on_socket(const struct fyai_event *ev)
{
	struct fyai_curl_sock *sock = ev->userdata;
	int mask = 0;

	if (ev->events & FYAIEV_READ)
		mask |= CURL_CSELECT_IN;
	if (ev->events & FYAIEV_WRITE)
		mask |= CURL_CSELECT_OUT;
	/* Report an error as readiness in both directions rather than as
	 * CURL_CSELECT_ERR alone. */
	if (ev->events & (FYAIEV_ERROR | FYAIEV_EOF))
		mask |= CURL_CSELECT_IN | CURL_CSELECT_OUT;

	fyai_curl_action(sock->state, sock->fd, mask);
	return FYAIEA_CONTINUE;
}

static enum fyai_event_action fyai_curl_on_timeout(const struct fyai_event *ev)
{
	struct fyai_curl_state *state = ev->userdata;

	fyai_curl_action(state, CURL_SOCKET_TIMEOUT, 0);
	return FYAIEA_CONTINUE;
}

/* Kick curl on the next iteration; submit() must not enter curl itself. */
static void fyai_curl_kick(void *userdata)
{
	struct fyai_curl_state *state = userdata;

	state->action_pending = false;
	fyai_curl_action(state, CURL_SOCKET_TIMEOUT, 0);
}

/* Run a zero curl timeout on the next event-loop iteration. */
static void fyai_curl_timeout(void *userdata)
{
	struct fyai_curl_state *state = userdata;

	fyai_curl_action(state, CURL_SOCKET_TIMEOUT, 0);
}

/* Fire the completion callback of every finished, not-yet-notified transfer. */
static void fyai_curl_notify(void *userdata)
{
	struct fyai_curl_state *state = userdata;
	struct fyai_curl_transfer *transfer;
	fyai_curl_complete_fn complete;
	void *cb_userdata;

	for (;;) {
		for (transfer = state->transfers; transfer;
		     transfer = transfer->next)
			if (transfer->phase == FYAI_CURL_DONE)
				break;
		if (!transfer)
			break;
		transfer->phase = FYAI_CURL_NOTIFIED;
		complete = transfer->complete;
		cb_userdata = transfer->userdata;
		if (complete)
			complete(transfer, cb_userdata);
	}
}

/* Stop watching a socket and drop curl's pointer to its bookkeeping. */
static void fyai_curl_sock_release(struct fyai_curl_sock *sock)
{
	struct fyai_curl_state *state = sock->state;
	struct fyai_curl_sock **pp;

	for (pp = &state->socks; *pp; pp = &(*pp)->next) {
		if (*pp == sock) {
			*pp = sock->next;
			break;
		}
	}
	/* Unregister before curl closes it: the loop holds a kernel-side reference to
	 * the descriptor. */
	fyai_event_source_remove(sock->src);
	curl_multi_assign(state->multi, sock->fd, NULL);
	free(sock);
}

/* curl's socket callback: start, change or stop watching @fd. */
static int fyai_curl_socket_cb(CURL *easy, curl_socket_t fd, int what,
			       void *userp, void *socketp)
{
	struct fyai_curl_state *state = userp;
	struct fyai_curl_sock *sock = socketp;
	unsigned int events = 0;
	int rc;

	(void)easy;

	if (what == CURL_POLL_REMOVE) {
		if (sock)
			fyai_curl_sock_release(sock);
		return 0;
	}

	if (what == CURL_POLL_IN || what == CURL_POLL_INOUT)
		events |= FYAIEV_READ;
	if (what == CURL_POLL_OUT || what == CURL_POLL_INOUT)
		events |= FYAIEV_WRITE;
	if (!events)
		return 0;

	if (sock) {
		rc = fyai_event_fd_modify(sock->src, events);
		if (rc)
			fynet_error(fyai_curl_state_diag(state),
				    "could not change the events of "
				    "transfer socket %d",
				    (int)fd);
		return rc;
	}

	sock = calloc(1, sizeof(*sock));
	fynet_error_check(fyai_curl_state_diag(state), sock, err_out,
			  "out of memory");

	sock->state = state;
	sock->fd = fd;
	rc = fyai_event_add_fd(state->el, fd, events, fyai_curl_on_socket, sock,
			       &sock->src);
	if (rc) {
		/* The transfer cannot continue without this event source. */
		fynet_error(fyai_curl_state_diag(state),
			    "could not watch transfer socket %d; "
			    "the request cannot make progress",
			    (int)fd);
		free(sock);
		goto err_out;
	}
	sock->next = state->socks;
	state->socks = sock;
	curl_multi_assign(state->multi, fd, sock);
	return 0;

err_out:
	return -1;
}

/* curl's timer callback: it wants curl_multi_socket_action(TIMEOUT) in
 * @timeout_ms, or never again when negative. */
static int fyai_curl_timer_cb(CURLM *multi, long timeout_ms, void *userp)
{
	struct fyai_curl_state *state = userp;
	int rc;

	(void)multi;

	/* A new timer request replaces a deferred immediate request. */
	if (timeout_ms)
		fyai_event_defer_cancel(state->el, fyai_curl_timeout, state);
	if (timeout_ms < 0) {
		rc = fyai_event_timer_disarm(state->timer);
		fynet_error_check(fyai_curl_state_diag(state), !rc, err_out,
				  "could not disarm the curl timer");
		return 0;
	}
	if (!timeout_ms) {
		rc = fyai_event_timer_disarm(state->timer);
		fynet_error_check(fyai_curl_state_diag(state), !rc, err_out,
				  "could not disarm the curl timer");
		rc = fyai_event_defer(state->el, fyai_curl_timeout, state);
		fynet_error_check(fyai_curl_state_diag(state), !rc, err_out,
				  "could not defer the curl timeout");
		return 0;
	}

	rc = fyai_event_timer_rearm(state->timer, timeout_ms, 0);
	fynet_error_check(fyai_curl_state_diag(state), !rc, err_out,
			  "could not arm the curl timer");
	return 0;

err_out:
	return -1;
}

/* Build the per-invocation plumbing on first use. */
static struct fyai_curl_state *
fyai_curl_state_get(struct fyai_curl_pump *pump)
{
	struct fyai_curl_state *state;
	int rc;

	state = pump->state;
	if (state)
		return state;

	state = calloc(1, sizeof(*state));
	fynet_error_check(pump->diag, state, err_out, "out of memory");
	state->pump = pump;

	state->el = fyai_loop_get(pump->loop);
	fynet_error_check(pump->diag, state->el, err_free,
			  "could not create an event loop");

	state->multi = curl_multi_init();
	fynet_error_check(pump->diag, state->multi, err_loop,
			  "could not create a curl multi");

	/* The timer stays registered for the whole invocation, armed only when curl
	 * asks. */
	rc = fyai_event_add_timer(state->el, 0, 0, fyai_curl_on_timeout, state,
				  &state->timer);
	fynet_error_check(pump->diag, !rc, err_multi,
			  "could not create the curl timer");
	fyai_event_timer_disarm(state->timer);

	curl_multi_setopt(state->multi, CURLMOPT_SOCKETFUNCTION,
			  fyai_curl_socket_cb);
	curl_multi_setopt(state->multi, CURLMOPT_SOCKETDATA, state);
	curl_multi_setopt(state->multi, CURLMOPT_TIMERFUNCTION,
			  fyai_curl_timer_cb);
	curl_multi_setopt(state->multi, CURLMOPT_TIMERDATA, state);

	pump->state = state;
	return state;

err_multi:
	curl_multi_cleanup(state->multi);
err_loop:
err_free:
	free(state);
err_out:
	return NULL;
}

struct fyai_curl_pump *fyai_curl_pump_create(struct fyai_loop *loop,
					     struct fyai_diag *diag)
{
	struct fyai_curl_pump *pump;

	pump = calloc(1, sizeof(*pump));
	if (!pump)
		return NULL;
	pump->loop = loop;
	pump->diag = diag;
	return pump;
}

void fyai_curl_pump_abandon(struct fyai_curl_pump *pump)
{
	if (pump)
		pump->state = NULL;
}

void fyai_curl_pump_destroy(struct fyai_curl_pump *pump)
{
	fyai_curl_pump_release(pump);
	free(pump);
}

bool fyai_curl_pump_started(const struct fyai_curl_pump *pump)
{
	return pump && pump->state;
}

void fyai_curl_pump_release(struct fyai_curl_pump *pump)
{
	struct fyai_curl_state *state;
	struct fyai_curl_transfer *transfer;

	if (!pump || !pump->state)
		return;
	state = pump->state;
	pump->state = NULL;

	while (state->transfers) {
		transfer = state->transfers;
		fyai_curl_transfer_finish(transfer, CURLE_ABORTED_BY_CALLBACK);
		fyai_curl_transfer_unlink(transfer);
	}
	/* Drop deferred kick/notify still pointing at the state we are freeing. */
	fyai_event_defer_cancel(state->el, fyai_curl_kick, state);
	fyai_event_defer_cancel(state->el, fyai_curl_timeout, state);
	fyai_event_defer_cancel(state->el, fyai_curl_notify, state);
	/* Tear the multi down first: it releases the sockets it still holds for
	 * pooled connections. */
	if (state->multi)
		curl_multi_cleanup(state->multi);
	while (state->socks)
		fyai_curl_sock_release(state->socks);
	free(state);
}

struct fyai_curl_transfer *
fyai_curl_submit(struct fyai_curl_pump *pump, CURL *easy,
		 fyai_curl_complete_fn complete, void *userdata)
{
	struct fyai_curl_state *state;
	struct fyai_curl_transfer *transfer;
	CURLMcode mc;

	state = fyai_curl_state_get(pump);
	fynet_error_check(pump->diag, state, err_out, "curl is not usable");
	fynet_error_check(pump->diag, !state->failed, err_out,
			  "curl multi is in a failed state");
	fynet_error_check(pump->diag, easy, err_out,
			  "curl transfer needs an easy handle");
	transfer = fyai_curl_transfer_find(state, easy);
	fynet_error_check(pump->diag, !transfer, err_out,
			  "curl easy handle is already active");

	transfer = calloc(1, sizeof(*transfer));
	fynet_error_check(pump->diag, transfer, err_out, "out of memory");
	transfer->state = state;
	transfer->easy = easy;
	transfer->complete = complete;
	transfer->userdata = userdata;
	transfer->result = CURLE_FAILED_INIT;
	transfer->next = state->transfers;
	state->transfers = transfer;

	transfer->phase = FYAI_CURL_ACTIVE;
	mc = fyai_curl_add(transfer);
	fynet_error_check(pump->diag, mc == CURLM_OK, err_unlink,
			  "curl multi failed: %s", curl_multi_strerror(mc));

	/*
	 * Never enter curl from submit(). Apart from making submission truly
	 * asynchronous, this guarantees that a write callback can refer to the
	 * transfer pointer returned to its owner. Defer the kick to the next
	 * loop iteration, which also adds a transfer that curl could not take
	 * yet; curl_multi_add_handle() arms its own timer.
	 */
	(void)fyai_event_defer(state->el, fyai_curl_kick, state);
	return transfer;

err_unlink:
	fyai_curl_transfer_unlink(transfer);
	free(transfer);
err_out:
	return NULL;
}

void fyai_curl_cancel(struct fyai_curl_transfer *transfer)
{
	if (transfer && transfer->state && transfer->state->dispatching) {
		transfer->cancel_pending = true;
		return;
	}
	fyai_curl_transfer_finish(transfer, CURLE_ABORTED_BY_CALLBACK);
}

bool fyai_curl_done(const struct fyai_curl_transfer *transfer)
{
	return transfer && transfer->phase != FYAI_CURL_ACTIVE;
}

CURLcode fyai_curl_collect(const struct fyai_curl_transfer *transfer)
{
	if (!transfer || transfer->phase == FYAI_CURL_ACTIVE)
		return CURLE_FAILED_INIT;
	return transfer->result;
}

void fyai_curl_transfer_destroy(struct fyai_curl_transfer *transfer)
{
	if (!transfer)
		return;
	if (transfer->phase == FYAI_CURL_ACTIVE)
		fyai_curl_cancel(transfer);
	/*
	 * Explicit destruction withdraws the owner's interest in completion.
	 * In the normal lifecycle the owner destroys from, or after, its
	 * completion callback.
	 */
	transfer->complete = NULL;
	fyai_curl_transfer_unlink(transfer);
	free(transfer);
}

bool fyai_http_transient(CURLcode rc, long status)
{
	return rc == CURLE_COULDNT_CONNECT ||
		rc == CURLE_COULDNT_RESOLVE_HOST ||
		rc == CURLE_RECV_ERROR || rc == CURLE_SEND_ERROR ||
		rc == CURLE_OPERATION_TIMEDOUT ||
		status == 408 || status == 429 || status == 500 ||
		status == 502 || status == 503 || status == 504;
}

static bool curl_url_authority_loopback(const char *a, size_t len)
{
	size_t hlen;
	const char *e;

	if (len && a[0] == '[') {
		e = memchr(a, ']', len);
		if (!e)
			return false;
		hlen = (size_t)(e - a) + 1;
		if (hlen != sizeof("[::1]") - 1 || memcmp(a, "[::1]", hlen))
			return false;
		return hlen == len || a[hlen] == ':';
	}
	hlen = 0;
	while (hlen < len && a[hlen] != ':')
		hlen++;
	return (hlen == 9 && !strncmp(a, "localhost", 9)) ||
	       (hlen == 9 && !strncmp(a, "127.0.0.1", 9));
}

bool fyai_http_url_safe(const char *url)
{
	const char *authority;
	size_t len;
	bool https;

	if (!url || !*url)
		return false;
	if (!strncmp(url, "https://", 8)) {
		authority = url + 8;
		https = true;
	} else if (!strncmp(url, "http://", 7)) {
		authority = url + 7;
		https = false;
	} else {
		return false;
	}
	for (len = 0; url[len]; len++)
		if ((unsigned char)url[len] <= ' ' || url[len] == 0x7f ||
		    url[len] == '#' || url[len] == '\\')
			return false;
	len = strcspn(authority, "/?");
	if (!len || memchr(authority, '@', len))
		return false;
	return https || curl_url_authority_loopback(authority, len);
}
